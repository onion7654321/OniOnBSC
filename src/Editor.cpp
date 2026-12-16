#include "DistrhoUI.hpp"
#include "DistrhoPlugin.hpp"
#include "Inspector.hpp"
#include "GlassArtwork.hpp"
#include "LexendFont.hpp"
#include "LexendThin.hpp"
#include "Logo.hpp"
#include "WindowsFileDrop.hpp"
#include <cstdio>
#include <cstring>

START_NAMESPACE_DISTRHO
onion::Inspector* onionInspector(Plugin*);
namespace {
using namespace onion;
using Clock = std::chrono::steady_clock;
constexpr float width = DISTRHO_UI_DEFAULT_WIDTH, height = DISTRHO_UI_DEFAULT_HEIGHT;
constexpr int background = 0xE7F3E7, header = 0x218640, accent = 0x177B36, ink = 0x203529,
              muted = 0x536759, card = 0xFCFEFC, tile = 0xDFEFDD, white = 0xFFFFFF;
struct Rect {
    float x, y, w, h;
    bool has(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    float cx() const { return x + w * .5f; }
    float cy() const { return y + h * .5f; }
};
struct Layout { float scale, x, y; };
enum class Glyph { Gear, Reset, Close, Folder };
enum class Setting { Notes, Bpm, Theme, Tooltips };
constexpr Rect modeButton(unsigned i) { return {258.f + 85.f * i, 13, 81, 27}; }
constexpr Rect gear{434, 12, 31, 30}, fileBar{14, 62, 452, 35};
constexpr Rect reload{397, 65, 31, 29}, clearFile{431, 65, 31, 29};
constexpr Rect tempoPanel{14, 107, 221, 112}, scalePanel{245, 107, 221, 112};
constexpr Rect tempoButton(unsigned i) { return {32.f + 67.f * i, 183, 51, 24}; }
constexpr const char* tempoChoices[]{"÷2", "Detected", "×2"};
constexpr double tempoFactors[]{.5, 1., 2.};
constexpr std::array settingLabels{"Note spelling", "BPM display", "UI", "Tooltips"};
struct SettingRow { Rect button; float labelX, labelBaseline, valueBaseline; };
constexpr Rect saveButton{185.79f, 173.0f, 108.36f, 24.2f};
constexpr std::array<SettingRow, 4> settingRows{{
    {{109.68f, 75.41f, 111.99f, 24}, 23, 92.4f, 90.72f},
    {{109.63f, 122.9f, 112.04f, 24}, 24.01f, 137.72f, 138.56f},
    {{339, 74.23f, 112.04f, 24}, 295.03f, 90.18f, 89.59f},
    {{339, 121.5f, 112.04f, 24}, 282.11f, 136.37f, 136.86f},
}};
#ifdef _WIN32
struct InstalledFont {
    std::vector<unsigned char> data;
    float nanoScale = 1;
    explicit InstalledFont(const wchar_t* name) {
        if (const auto dc = CreateCompatibleDC(nullptr)) {
            const auto font = CreateFontW(-24, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, name);
            if (font) {
                const auto old = SelectObject(dc, font);
                wchar_t face[LF_FACESIZE]{};
                if (old && old != HGDI_ERROR && GetTextFaceW(dc, LF_FACESIZE, face) &&
                    CompareStringOrdinal(name, -1, face, -1, TRUE) == CSTR_EQUAL) {
                    const auto size = GetFontData(dc, 0, 0, nullptr, 0);
                    if (size > 0 && size != GDI_ERROR && size < 16u * 1024u * 1024u) {
                        data.resize(size);
                        if (GetFontData(dc, 0, 0, data.data(), size) != size) data.clear();
                    }
                    BYTE head[2]{}, hhea[4]{};
                    const auto tag = [](char a, char b, char c, char d) {
                        return DWORD(a) | (DWORD(b) << 8) | (DWORD(c) << 16) | (DWORD(d) << 24);
                    };
                    if (GetFontData(dc, tag('h','e','a','d'), 18, head, sizeof(head)) == sizeof(head) &&
                        GetFontData(dc, tag('h','h','e','a'), 4, hhea, sizeof(hhea)) == sizeof(hhea)) {
                        const int em = (head[0] << 8) | head[1];
                        const auto ascent = int16_t((hhea[0] << 8) | hhea[1]);
                        const auto descent = int16_t((hhea[2] << 8) | hhea[3]);
                        if (em > 0 && ascent > descent) nanoScale = float(ascent - descent) / em;
                    }
                }
                if (old && old != HGDI_ERROR) SelectObject(dc, old);
                DeleteObject(font);
            }
            DeleteDC(dc);
        }
    }
};
#endif
}

class Editor final : public UI {
    Inspector* inspector = nullptr;
    Options options = loadDefaults();
    Snapshot data;
    uint64_t seen = 0;
    int regular = -1, semibold = -1;
    int glassTitle = -1, glassWordmark = -1;
    float glassWordmarkScale = 1.25f;
    DGL_NAMESPACE::NanoImage logo;
    DGL_NAMESPACE::NanoImage glassResults, glassPreferences, modeShadow;
    bool settings = false, themeMenu = false, dialog = false, overFileDrop = false;
    unsigned tempoChoice = 1;
    float mouseX = -1, mouseY = -1;
    double dpi = 1, requestedScale = 0;
    Clock::time_point nextCheck{}, messageEnd{};
    std::string message;
#ifdef _WIN32
    WindowsFileDrop fileDrop;
#endif

    Layout layout() const {
        const float zoom = std::max(.01f, std::min(getWidth() / width, getHeight() / height));
        return {zoom, (getWidth() - width * zoom) * .5f, (getHeight() - height * zoom) * .5f};
    }
    bool glass() const { return options.theme == Theme::Glass; }
    Rect themeChoice(unsigned i) const {
        const auto anchor = settingRows[unsigned(Setting::Theme)].button;
        return {anchor.x, anchor.y + anchor.h + 4 + i * 24.f, anchor.w, 24};
    }
    void fill(Rect r, int color, float radius = 0) {
        beginPath();
        if (radius > 0) roundedRect(r.x, r.y, r.w, r.h, radius);
        else rect(r.x, r.y, r.w, r.h);
        setColor(color);
        UI::fill();
    }
    void setColor(int color) { fillColor(color >> 16, (color >> 8) & 255, color & 255); }
    void surface(Rect r, int color, float radius) {
        if (glass()) {
            using DGL_NAMESPACE::Color;
            beginPath();
            roundedRect(r.x - 4, r.y - 3, r.w + 8, r.h + 8, radius + 4);
            fillPaint(boxGradient(r.x, r.y + .5f, r.w, r.h, radius, 4.f,
                                  Color(31, 66, 41, 104), Color(31, 66, 41, 0)));
            UI::fill();
        }
        fill(r, color, radius);
    }
    void drawGlassArtwork() {
        auto& image = settings ? glassPreferences : glassResults;
        if (!image.isValid()) {
            if (settings) image = createImageFromMemory(glassSettingsArtwork, sizeof(glassSettingsArtwork), 0);
            else image = createImageFromMemory(glassResultsArtwork, sizeof(glassResultsArtwork), 0);
        }
        drawImage(image, {0, 0, width, height});
    }
    void drawImage(const DGL_NAMESPACE::NanoImage& image, Rect bounds) {
        if (!image.isValid()) return;
        beginPath();
        rect(bounds.x, bounds.y, bounds.w, bounds.h);
        fillPaint(imagePattern(bounds.x, bounds.y, bounds.w, bounds.h, 0, image, 1));
        UI::fill();
    }
    void designText(float x, float y, const std::string& value, float px, int color,
                    int align = ALIGN_LEFT, int font = -1, float fontScale = 1.25f) {
        if (value.empty()) return;
        if (font < 0) font = regular;
        if (font >= 0) fontFaceId(font);
        else fontFace(NANOVG_DEJAVU_SANS_TTF);
        fontSize(px * fontScale);
        textAlign(align | ALIGN_BASELINE);
        setColor(color);
        text(x, y, value.c_str(), nullptr);
    }
    void pen(int color, float weight) {
        strokeColor(color >> 16, (color >> 8) & 255, color & 255);
        strokeWidth(weight);
        stroke();
    }
    void label(float x, float y, const std::string& value, float size, int color,
               int align = ALIGN_LEFT, bool bold = false) {
        if (value.empty()) return;
        const auto font = bold ? semibold : regular;
        if (font >= 0) fontFaceId(font);
        else fontFace(NANOVG_DEJAVU_SANS_TTF);
        fontSize(size);
        textAlign(align | ALIGN_MIDDLE);
        setColor(color);
        const auto fit = layout();
        text((std::round(fit.x + x * fit.scale) - fit.x) / fit.scale,
             (std::round(fit.y + y * fit.scale) - fit.y) / fit.scale, value.c_str(), nullptr);
    }
    void center(Rect r, const std::string& value, float size, int color, bool bold = false) {
        label(r.cx(), r.cy(), value, size, color, ALIGN_CENTER, bold);
    }
    bool hovered(Rect r) const { return r.has(mouseX, mouseY); }
    void button(Rect r, const std::string& value, bool selected = false) {
        fill(r, selected ? accent : hovered(r) ? tile : card, 5);
        center(r, value, 12, selected ? white : ink, selected);
    }
    void icon(Rect r, Glyph shape, int color) {
        save();
        translate(r.cx(), r.cy());
        lineCap(ROUND);
        lineJoin(ROUND);
        beginPath();
        switch (shape) {
        case Glyph::Gear:
            for (int i = 0; i < 32; ++i) {
                const float a = float(i * 2 * pi / 32);
                const float depth = i % 4 == 0 || i % 4 == 3 ? 6.6f : 8.5f;
                if (i == 0)
                    moveTo(depth * std::cos(a), depth * std::sin(a));
                else
                    lineTo(depth * std::cos(a), depth * std::sin(a));
            }
            closePath();
            pen(color, 1.45f);
            beginPath();
            circle(0, 0, 2.9f);
            pen(color, 1.45f);
            break;
        case Glyph::Reset:
            // Filled outline from assets/refresh-reload-update-repeat-rotate.svg.
            moveTo(0.0021f, 7.2353f);
            bezierTo(-3.6254f, 7.2402f, -6.6958f, 4.5582f, -7.1786f, 0.9629f);
            bezierTo(-7.6613f, -2.6323f, -5.4072f, -6.0293f, -1.9069f, -6.9816f);
            bezierTo(1.5933f, -7.9338f, 5.2577f, -6.1470f, 6.6629f, -2.8027f);
            bezierTo(6.7558f, -2.5405f, 6.6282f, -2.2514f, 6.3719f, -2.1434f);
            bezierTo(6.1156f, -2.0354f, 5.8195f, -2.1461f, 5.6969f, -2.3957f);
            bezierTo(4.3737f, -5.5450f, 0.7479f, -7.0254f, -2.4015f, -5.7022f);
            bezierTo(-5.5508f, -4.3790f, -7.0312f, -0.7533f, -5.7081f, 2.3961f);
            bezierTo(-4.3849f, 5.5455f, -0.7592f, 7.0259f, 2.3902f, 5.7028f);
            bezierTo(2.6576f, 5.5904f, 2.9654f, 5.7160f, 3.0778f, 5.9833f);
            bezierTo(3.1901f, 6.2507f, 3.0645f, 6.5585f, 2.7972f, 6.6709f);
            bezierTo(1.9125f, 7.0437f, 0.9621f, 7.2356f, 0.0021f, 7.2353f);
            closePath();
            moveTo(6.6889f, -1.7989f);
            lineTo(6.6847f, -1.7989f);
            lineTo(2.5738f, -1.8304f);
            bezierTo(2.2838f, -1.8314f, 2.0496f, -2.0673f, 2.0507f, -2.3572f);
            bezierTo(2.0517f, -2.6472f, 2.2876f, -2.8814f, 2.5775f, -2.8804f);
            lineTo(2.5813f, -2.8804f);
            lineTo(6.1677f, -2.8531f);
            lineTo(6.1950f, -6.4390f);
            bezierTo(6.1973f, -6.7273f, 6.4317f, -6.9598f, 6.7200f, -6.9598f);
            lineTo(6.7238f, -6.9598f);
            bezierTo(6.8631f, -6.9589f, 6.9963f, -6.9027f, 7.0940f, -6.8035f);
            bezierTo(7.1918f, -6.7043f, 7.2461f, -6.5703f, 7.2450f, -6.4310f);
            lineTo(7.2139f, -2.3201f);
            bezierTo(7.2116f, -2.0317f, 6.9773f, -1.7991f, 6.6889f, -1.7989f);
            closePath();
            fillColor(color >> 16, (color >> 8) & 255, color & 255);
            UI::fill();
            break;
        case Glyph::Close:
            moveTo(-4.4f, -4.4f);
            lineTo(4.4f, 4.4f);
            moveTo(4.4f, -4.4f);
            lineTo(-4.4f, 4.4f);
            pen(color, 1.65f);
            break;
        case Glyph::Folder:
            moveTo(-7, 4.5f);
            lineTo(-7, -4.4f);
            lineTo(-2, -4.4f);
            lineTo(0, -2.5f);
            lineTo(7, -2.5f);
            lineTo(7, 4.5f);
            closePath();
            pen(color, 1.35f);
            break;
        }
        restore();
    }
    void showModeResult() {
        tempoChoice = 1;
        if (inspector && inspector->readCachedFile(options.mode, inspector->generation(), data))
            return;
        auto file = std::move(data.file);
        data = {};
        if (file.stage != FileStage::Live) {
            file.stage = FileStage::Reading;
            file.progress = -1;
            data.file = std::move(file);
        }
    }
    void writeOptions(Options next) {
        const bool modeChanged = options.mode != next.mode;
        options = next;
        const auto state = options.encode();
        setState(settingsKey, state.c_str());
        if (inspector) inspector->setOptions(options);
        if (modeChanged) showModeResult();
        repaint();
    }
    void notify(std::string text) {
        message = std::move(text);
        messageEnd = Clock::now() + std::chrono::seconds(3);
        repaint();
    }
    std::string status() const {
        if (options.tooltips) {
            if (hovered(modeButton(0))) return "Classic · analyzes onsets and pitch with DSP.";
            if (hovered(modeButton(1))) return "Modern · uses local models for BPM and pitch evidence.";
            if (hovered(reload)) return "Analyze the file again or clear the DAW capture.";
            if (hovered(gear)) return settings ? "Close Settings." : "Open Settings.";
            if (!settings && hovered(scalePanel) && data.scale.root >= 0)
                return (data.scale.approximate ? "Estimated key · " : "") + scaleNotes(data.scale, options.notes);
        }
        if (data.status == AnalysisStatus::Unavailable)
            return "Analysis unavailable. Check the installed plugin bundle.";
        if (data.file.stage == FileStage::Reading || data.status == AnalysisStatus::Running)
            return "Analyzing…";
        if (data.file.stage == FileStage::Error)
            return "Unable to open or analyze this file.";
        if (data.file.stage == FileStage::Ready)
            return "Analysis complete";
        if (data.stage == Stage::Listening)
            return "Listening · stop playback to analyze";
        if (data.stage == Stage::Held || data.stage == Stage::Silent)
            return "DAW result held";
        return "Play audio in the DAW to analyze";
    }
    void drawHeader() {
        if (glass()) {
            if (glassTitle < 0) glassTitle = createFontFromMemory("Onion thin", lexendThin, sizeof(lexendThin), false);
            designText(12.746842f, 34.531603f, "OniOn", 22.78468f, 0, ALIGN_LEFT, glassTitle);
            designText(78.2280f, 34.531603f, "BSC", 22.78468f, 0, ALIGN_LEFT, glassWordmark, glassWordmarkScale);
        } else {
            fill({0, 0, width, 53}, header);
            if (!logo.isValid()) logo = createImageFromMemory(onionLogo, sizeof(onionLogo), 0);
            if (logo.isValid()) {
                beginPath();
                rect(0, 0, 53, 53);
                fillPaint(imagePattern(0, 0, 53, 53, 0, logo, 1));
                UI::fill();
            }
            label(65, 27, "OniOnBSC", 25, white, ALIGN_LEFT, true);
        }
        for (unsigned i = 0; i < 2; ++i) {
            const auto mode = i == 0 ? Mode::Classic : Mode::Modern;
            const bool chosen = options.mode == mode;
            const auto r = modeButton(i);
            if (glass()) {
                if (chosen) {
                    if (settings) {
                        if (!modeShadow.isValid())
                            modeShadow = createImageFromMemory(glassModeShadow, sizeof(glassModeShadow), 0);
                        drawImage(modeShadow, {r.x - 2.1055f, 10.8943f, 85.2f, 31.2f});
                    }
                    fill(r, 0x176F33, 5);
                }
                else if (hovered(r)) fill(r, tile, 5);
                designText(r.cx() + .5f, 30.6f, i == 0 ? "Classic" : "Modern", 9.6f,
                           chosen ? white : accent, ALIGN_CENTER);
            } else {
                fill(r, chosen ? card : hovered(r) ? 0x12652D : 0x176F33, 5);
                center(r, i == 0 ? "Classic" : "Modern", 12, chosen ? accent : white, chosen);
            }
        }
        fill(gear, hovered(gear) || settings ? 0x12652D : 0x176F33, 5);
        icon(gear, settings ? Glyph::Close : Glyph::Gear, white);
    }
    void drawResults() {
        const bool attached = data.file.stage != FileStage::Live;
        const bool fileHover = overFileDrop || hovered(fileBar);
        if (!glass() || fileHover) fill(fileBar, fileHover ? tile : card, 6);
        icon({18, 63, 34, 32}, Glyph::Folder, accent);
        save();
        intersectScissor(55, 63, 338, 31);
        const auto filename = attached ? data.file.name : "Open or drop an audio or MIDI file";
        if (glass()) designText(55, 82.6f, filename, 9.6f, ink);
        else label(55, 79, filename, 12, ink);
        restore();
        if (data.file.stage == FileStage::Reading && data.file.progress > 0)
            fill({20, 94, 440 * float(data.file.progress), 2}, accent, 1);
        if (hovered(reload)) fill(reload, tile, 4);
        icon(reload, Glyph::Reset, accent);
        if (attached) {
            if (hovered(clearFile)) fill(clearFile, tile, 4);
            icon(clearFile, Glyph::Close, accent);
        }

        if (glass()) {
            designText(125, 128.6f, "BPM", 9.6f, accent, ALIGN_CENTER);
            designText(356, 128.6f, "KEY / SCALE", 9.6f, accent, ALIGN_CENTER);
        } else {
            fill(tempoPanel, card, 8);
            fill(scalePanel, card, 8);
            label(tempoPanel.cx(), 125, "BPM", 12, accent, ALIGN_CENTER, true);
            label(scalePanel.cx(), 125, "KEY / SCALE", 12, accent, ALIGN_CENTER, true);
        }
        const bool held = data.file.stage == FileStage::Ready || data.stage == Stage::Held || data.stage == Stage::Silent;
        const std::string missing = data.status == AnalysisStatus::Running ? "Analyzing…" : held ? "Undetermined" : "—";
        const bool tempo = data.session.bpm > 0;
        std::string value = missing;
        if (tempo) {
            const auto measurement = data.session.bpm * tempoFactors[tempoChoice];
            char text[32]{};
            std::snprintf(text, sizeof(text), "%s%.*f", data.session.inferred ? "~" : "",
                          options.roundBpm ? 0 : 1, measurement);
            value = text;
        }
        if (glass()) designText(125, tempo ? 167.1f : 161.f, value, tempo ? 29.6f : 11.2f,
                               tempo ? ink : muted, ALIGN_CENTER);
        else label(tempoPanel.cx(), 156, value, tempo ? 37 : 14, tempo ? ink : muted, ALIGN_CENTER, tempo);
        for (unsigned i = 0; i < 3; ++i) {
            const auto r = tempoButton(i);
            if (glass()) {
                const bool selected = tempo && i == tempoChoice;
                if (tempo) fill(r, selected ? accent : hovered(r) ? tile : card, 5);
                designText(r.cx() + .5f, 198.6f, tempoChoices[i], 9.6f,
                           selected ? white : tempo ? ink : muted, ALIGN_CENTER);
            } else if (tempo) button(r, tempoChoices[i], i == tempoChoice);
            else center(r, tempoChoices[i], 11, muted);
        }
        const bool keyed = data.scale.root >= 0;
        const auto keyName = keyed ? (data.scale.approximate ? "~ " : "") + data.scale.name(options.notes) : missing;
        const auto relative = keyed ? "Relative  " + relativeKey(data.scale).name(options.notes) : std::string{};
        if (glass()) {
            designText(356, keyed ? 162.9f : 161.f, keyName, keyed ? 18.4f : 11.2f,
                       keyed ? ink : muted, ALIGN_CENTER);
            designText(356, 197.6f, relative, 9.6f, muted, ALIGN_CENTER);
        } else {
            label(scalePanel.cx(), 156, keyName, keyed ? 23 : 14, keyed ? ink : muted, ALIGN_CENTER, keyed);
            label(scalePanel.cx(), 194, relative, 12, muted, ALIGN_CENTER);
        }
    }
    void drawSettings() {
        const std::array<const char*, 4> values{noteSpellings[unsigned(options.notes)],
            bpmDisplays[options.roundBpm], glass() ? "Glass" : "Flat", tooltipModes[options.tooltips]};
        for (unsigned i = 0; i < values.size(); ++i) {
            const auto [r, labelX, baseline, valueBaseline] = settingRows[i];
            if (glass()) {
                designText(labelX, baseline, settingLabels[i], 10.4f, ink);
                if (hovered(r) && !themeMenu) fill(r, tile, 5);
                designText(r.cx(), valueBaseline, values[i], 9.6f, ink, ALIGN_CENTER);
            } else {
                label(labelX, r.cy(), settingLabels[i], 13, ink);
                button(r, values[i]);
            }
        }
        if (!glass()) button(saveButton, "Save defaults", true);
        if (!message.empty()) label(saveButton.cx(), 233, message, 11, muted, ALIGN_CENTER);
        if (themeMenu) {
            const auto first = themeChoice(0);
            surface({first.x, first.y, first.w, 48}, card, 5);
            button(first, "Glass", glass());
            button(themeChoice(1), "Flat", !glass());
        }
    }
    void openDialog() {
        if (!inspector || dialog) return;
        FileBrowserOptions args;
        args.title = "Open audio or MIDI (WAV, MP3, OGG, FLAC, MID)";
        dialog = openFileBrowser(args);
        if (!dialog) notify("Could not open the file dialog.");
    }
    bool importAudio(const std::filesystem::path& path) {
        if (!inspector) return false;
        if (!AudioFile::supports(path) && !MidiFile::supports(path)) {
            notify("Choose WAV, MP3, OGG, FLAC or MIDI.");
            return false;
        }
        data = {};
        data.file = {FileStage::Reading, path.filename().u8string(), -1, MidiFile::supports(path)};
        tempoChoice = 1;
        settings = themeMenu = false;
        message.clear();
        inspector->loadFile(path);
        repaint();
        return true;
    }
    void changeSetting(unsigned index) {
        auto next = options;
        switch (Setting(index)) {
        case Setting::Notes: next.notes = NoteNames((unsigned(next.notes) + 1) % std::size(noteSpellings)); break;
        case Setting::Bpm: next.roundBpm = !next.roundBpm; break;
        case Setting::Tooltips: next.tooltips = !next.tooltips; break;
        case Setting::Theme:
            next.theme = glass() ? Theme::Flat : Theme::Glass;
            break;
        }
        writeOptions(next);
    }

public:
    Editor() : UI(unsigned(width), unsigned(height)) {
        loadSharedResources();
        regular = createFontFromMemory("Onion regular", lexendRegular, sizeof(lexendRegular), false);
        semibold = createFontFromMemory("Onion semibold", lexendSemiBold, sizeof(lexendSemiBold), false);
#ifdef _WIN32
        static const InstalledFont wordmark{L"iCiel Humble Hearts"};
        if (!wordmark.data.empty()) {
            glassWordmark = createFontFromMemory("Onion wordmark", wordmark.data.data(), wordmark.data.size(), false);
            if (glassWordmark >= 0) glassWordmarkScale = wordmark.nanoScale;
        }
#endif
        if (auto* plugin = getPluginInstancePointer()) inspector = onionInspector(static_cast<Plugin*>(plugin));
        dpi = std::max(.5, getScaleFactor());
        requestedScale = dpi;
    }
    ~Editor() override {
#ifdef _WIN32
        fileDrop.detach();
#endif
    }
    void uiScaleFactorChanged(double factor) override {
        if (!std::isfinite(factor) || factor <= 0 || std::abs(factor - dpi) < .001) return;
        requestedScale = layout().scale * factor / dpi;
        dpi = factor;
    }
    void stateChanged(const char* key, const char* state) override {
        if (key && std::strcmp(key, settingsKey) == 0) {
            const auto next = Options::decode(state);
            const bool modeChanged = next.mode != options.mode;
            options = next;
            if (modeChanged) showModeResult();
            repaint();
        }
    }
    void uiFileBrowserSelected(const char* selected) override {
        dialog = false;
        if (selected && *selected) importAudio(std::filesystem::u8path(selected));
    }
    void uiIdle() override {
        const auto now = Clock::now();
        if (now < nextCheck) return;
        nextCheck = now + std::chrono::milliseconds(32);
#ifdef _WIN32
        if (inspector && !fileDrop.attached())
            fileDrop.attach(reinterpret_cast<HWND>(getWindow().getNativeWindowHandle()),
                            [this](const auto& path) { return importAudio(path); },
                            [this](bool active) {
                                if (active == overFileDrop) return;
                                overFileDrop = active;
                                repaint();
                            });
#endif
        if (requestedScale > 0) {
            const auto minimum = .75 * dpi;
            setGeometryConstraints(unsigned(std::lround(width * minimum)), unsigned(std::lround(height * minimum)), true, false);
            const auto zoom = std::max(requestedScale, minimum);
            requestedScale = 0;
            setSize(unsigned(std::lround(width * zoom)), unsigned(std::lround(height * zoom)));
        }
        if (!message.empty() && now >= messageEnd) {
            message.clear();
            repaint();
        }
        Snapshot next;
        if (inspector && inspector->read(next, seen) && next.generation == inspector->generation()) {
            if (next.generation != data.generation) tempoChoice = 1;
            data = std::move(next);
            repaint();
        }
    }
    void onNanoDisplay() override {
        fill({0, 0, float(getWidth()), float(getHeight())}, background);
        const auto t = layout();
        save();
        translate(t.x, t.y);
        scale(t.scale, t.scale);
        if (glass()) drawGlassArtwork();
        drawHeader();
        if (settings) drawSettings();
        else {
            drawResults();
            const auto caption = message.empty() ? status() : message;
            if (glass()) designText(13.78f, 239.34f, caption, 8.8f, 0x17552A);
            else label(15, 233, caption, 11, muted);
        }
        restore();
    }
    bool onMouse(const MouseEvent& event) override {
        if (event.button != kMouseButtonLeft || !event.press)
            return false;
        const auto t = layout();
        mouseX = (event.pos.getX() - t.x) / t.scale;
        mouseY = (event.pos.getY() - t.y) / t.scale;
        if (hovered(gear)) {
            settings = !settings;
            themeMenu = false;
            repaint();
            return true;
        }
        if (themeMenu) {
            themeMenu = false;
            for (unsigned i = 0; i < 2; ++i)
                if (hovered(themeChoice(i))) {
                    auto next = options;
                    next.theme = Theme(i);
                    writeOptions(next);
                    return true;
                }
            repaint();
            return true;
        }
        for (unsigned i = 0; i < 2; ++i) {
            if (hovered(modeButton(i))) {
                auto next = options;
                next.mode = i == 0 ? Mode::Classic : Mode::Modern;
                if (next.mode != options.mode) writeOptions(next);
                return true;
            }
        }
        if (settings) {
            for (unsigned i = 0; i < std::size(settingLabels); ++i)
                if (hovered(settingRows[i].button)) {
                    changeSetting(i);
                    return true;
                }
            if (hovered(saveButton)) {
                notify(saveDefaults(options) ? "Defaults saved." : "Unable to save defaults.");
                return true;
            }
            return false;
        }
        if (inspector && hovered(reload)) {
            inspector->restart();
            if (data.file.stage == FileStage::Live) data = {};
            else {
                data.file.stage = FileStage::Reading;
                data.file.progress = -1;
                data.session = {};
                data.scale = {};
            }
            tempoChoice = 1;
            repaint();
            return true;
        }
        if (inspector && hovered(clearFile) && data.file.stage != FileStage::Live) {
            inspector->useLiveInput();
            data = {};
            tempoChoice = 1;
            repaint();
            return true;
        }
        if (hovered(fileBar)) {
            openDialog();
            return true;
        }
        if (data.session.bpm > 0)
            for (unsigned i = 0; i < 3; ++i)
                if (hovered(tempoButton(i))) {
                    tempoChoice = i;
                    repaint();
                    return true;
                }
        return false;
    }
    bool onMotion(const MotionEvent& event) override {
        const auto t = layout();
        mouseX = (event.pos.getX() - t.x) / t.scale;
        mouseY = (event.pos.getY() - t.y) / t.scale;
        repaint();
        return false;
    }
    bool onKeyboard(const KeyboardEvent& event) override {
        if (!event.press) return false;
        if ((event.mod & kModifierControl) && (event.key == 'o' || event.key == 'O')) {
            openDialog();
            return true;
        }
        if (event.key == kKeyEscape && settings) {
            if (themeMenu) themeMenu = false;
            else settings = false;
            repaint();
            return true;
        }
        return false;
    }
};
UI* createUI() { return new Editor; }
END_NAMESPACE_DISTRHO
