#pragma once
#include <array>
#include <cstdint>
#include <sstream>
#include <string>

namespace onion {
enum class Engine : unsigned { Balanced, Fast, Detailed };
enum class Mode : unsigned { Modern, Classic };
enum class NoteNames : unsigned { Auto, Sharps, Flats };
enum class Theme : unsigned { Glass, Flat };
inline constexpr int tempoMin[]{50, 40, 95, 40}, tempoMax[]{200, 130, 240, 240};
inline constexpr unsigned standardTempoRange = 0, fullTempoRange = 3;
inline constexpr const char* noteSpellings[]{"Auto", "Sharps", "Flats"};
inline constexpr double silenceSeconds[]{1.5, .75, 3., 5., 0.};
inline constexpr const char* bpmDisplays[]{"Decimal", "Whole BPM"};
inline constexpr const char* tooltipModes[]{"Off", "On"};

struct Options {
    Mode mode = Mode::Modern;
    NoteNames notes = NoteNames::Auto;
    bool resetOnPlay = false;
    unsigned silence = 0;
    bool roundBpm = false, tooltips = true;
    Theme theme = Theme::Glass;

    static constexpr uint32_t modeBit = 1u << 10;
    static constexpr uint32_t analysisMask = modeBit | (1u << 6) | (7u << 7);
    uint32_t analysisWord() const {
        return (mode == Mode::Classic ? modeBit : 0) | (unsigned(resetOnPlay) << 6) | (silence << 7);
    }
    static Options fromAnalysis(uint32_t word) {
        Options result;
        result.mode = (word & modeBit) ? Mode::Classic : Mode::Modern;
        result.resetOnPlay = ((word >> 6) & 1) != 0;
        result.silence = (word >> 7) & 7;
        return result;
    }
    std::string encode() const {
        return "10 " + std::to_string(unsigned(mode)) + " " + std::to_string(unsigned(notes)) + " " +
               std::to_string(resetOnPlay) + " " + std::to_string(silence) + " " +
               std::to_string(roundBpm) + " " + std::to_string(tooltips) + " " + std::to_string(unsigned(theme));
    }
    static Options decode(const char* value) {
        if (!value)
            return {};
        std::istringstream in(value);
        unsigned version = 0, mode = 0, notes = 0, reset = 0, silence = 0, round = 0, tips = 1, ui = 0;
        if (!(in >> version) || version < 1 || version > 10)
            return {};
        if (version >= 9) {
            if (!(in >> mode >> notes >> reset >> silence >> round >> tips))
                return {};
            if (version == 10 && (!(in >> ui) || ui > unsigned(Theme::Flat)))
                ui = unsigned(Theme::Glass);
        } else {
            int ignored;
            if (!(in >> ignored >> ignored >> ignored >> notes))
                return {};
            if (version <= 2) {
                if (!(in >> ignored >> reset))
                    return {};
            } else {
                if (!(in >> reset >> ignored >> ignored >> ignored))
                    return {};
                if (version >= 4 && !(in >> silence))
                    return {};
                if (version >= 6 && !(in >> ignored >> ignored >> ignored >> ignored >> round >> tips))
                    return {};
            }
        }
        if (mode > 1 || notes >= std::size(noteSpellings) || reset > 1 ||
            silence >= std::size(silenceSeconds) || round > 1 || tips > 1)
            return {};
        // Preserve the state format while retiring the playback controls.
        return {Mode(mode), NoteNames(notes), false, 0, round != 0, tips != 0, Theme(ui)};
    }
};
inline constexpr const char* settingsKey = "analysisOptions";
Options loadDefaults();
bool saveDefaults(const Options& options);
} // namespace onion
