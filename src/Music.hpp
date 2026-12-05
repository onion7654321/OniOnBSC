#pragma once
#include "SignalAnalysis.hpp"
#include "Settings.hpp"
#include <numeric>
#include <string>

namespace onion {
inline const char* noteName(int pc, NoteNames spelling, int tonic = -1, bool minor = false) {
    constexpr const char* sharps[]{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    constexpr const char* flats[]{"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    constexpr const char* mixed[]{"C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    if (spelling == NoteNames::Sharps)
        return sharps[pc];
    if (spelling == NoteNames::Flats)
        return flats[pc];
    if (tonic < 0)
        return mixed[pc];
    const int major = (tonic + (minor ? 3 : 0)) % 12;
    return (major == 1 || major == 3 || major == 5 || major == 8 || major == 10 ? flats : sharps)[pc];
}
struct Estimate {
    int root = -1;
    bool minor = false;
    float confidence = 0;
    bool approximate = false;
    std::string name(NoteNames spelling = NoteNames::Auto) const {
        return root < 0 ? std::string{} : std::string(noteName(root, spelling, root, minor)) +
                                          (minor ? " minor" : " major");
    }
    std::string shortName(NoteNames spelling = NoteNames::Auto) const {
        return root < 0 ? std::string{} : std::string(noteName(root, spelling, root, minor)) + (minor ? "m" : " maj");
    }
    std::string compactName(NoteNames spelling = NoteNames::Auto) const {
        return root < 0 ? std::string{} : std::string(noteName(root, spelling, root, minor)) + (minor ? "m" : "");
    }
};
inline Estimate relativeKey(Estimate key) {
    if (key.root < 0)
        return {};
    return {(key.root + (key.minor ? 3 : 9)) % 12, !key.minor, 0};
}
struct PitchEvidence {
    std::array<float, 12> chroma{};
    int bass = -1, notes = 0;
    float quality = 0;
    std::array<float, 12> melody{};
    float level = 0;
    int anchor = -1;
};

// Sparse non-negative note fitting on a log-frequency axis with three bins per semitone.
// Two templates per note allow a strong fundamental or a more harmonic instrument.
class PitchModel {
    static constexpr int lowest = 26, noteCount = 76, gridSize = 330;
    struct Partial { int bin = 0; float weight = 0; };
    struct Template {
        std::array<Partial, 16> partials{};
        unsigned count = 0;
        float norm = 0;
        void add(int bin, float weight) {
            if (bin < 0 || bin >= gridSize || weight <= 0)
                return;
            partials[count++] = {bin, weight};
            norm += weight * weight;
        }
    };
    std::array<Template, noteCount * 2> dictionary{};
    double tuneX = 0, tuneY = 0;
  public:
    PitchModel() {
        for (int note = 0; note < noteCount; ++note) {
            dictionary[note * 2].add(note * 3, 1);
            auto& harmonic = dictionary[note * 2 + 1];
            constexpr float amplitudes[]{1, .49f, .34f, .23f, .17f, .12f, .095f, .07f};
            for (int h = 1; h <= 8; ++h) {
                const double position = 3 * (note + 12 * std::log2(h));
                const int bin = int(position);
                const float fraction = float(position - bin), weight = amplitudes[h - 1];
                harmonic.add(bin, weight * (1 - fraction));
                harmonic.add(bin + 1, weight * fraction);
            }
        }
    }
    void reset() { tuneX = tuneY = 0; }
    PitchEvidence measure(const FFT& transform, double rate, Engine engine, double reference) {
        const auto& spectrum = transform.magnitude;
        const double binHz = rate / (2 * (spectrum.size() - 1));
        const unsigned start = std::max(2u, unsigned(std::ceil(38 / binHz)));
        const unsigned end = std::min<unsigned>(spectrum.size() - 1, unsigned(4800 / binHz));
        if (start >= end)
            return {};
        const float largest = *std::max_element(spectrum.begin() + start, spectrum.begin() + end);
        if (largest < .00006f)
            return {};
        struct Peak { float note, amplitude; };
        std::array<Peak, 192> peaks{};
        unsigned count = 0;
        double sum = 0, harmonic = 0, frameX = 0, frameY = 0;
        for (unsigned i = start; i < end; ++i) {
            const float amplitude = spectrum[i];
            sum += amplitude * amplitude;
            if (amplitude <= spectrum[i - 1] || amplitude < spectrum[i + 1] || amplitude < largest * .024f)
                continue;
            const double l = std::log(std::max(1e-12f, spectrum[i - 1]));
            const double m = std::log(amplitude);
            const double r = std::log(std::max(1e-12f, spectrum[i + 1]));
            const double delta = std::clamp(.5 * (l - r) / std::min(-1e-12, l + r - 2 * m), -.5, .5);
            const float note = float(69 + 12 * std::log2((i + delta) * binHz / (reference > 0 ? reference : 440)));
            const float interpolated = float(std::exp(m - .25 * (l - r) * delta));
            if (count < peaks.size())
                peaks[count++] = {note, interpolated};
            harmonic += amplitude * amplitude;
            if (note >= 43 && note <= 88) {
                const double phase = 2 * pi * (note - std::round(note));
                frameX += std::cos(phase) * interpolated;
                frameY += std::sin(phase) * interpolated;
            }
        }
        if (harmonic < .20 * sum || count == 0)
            return {};
        tuneX = .96 * tuneX + frameX;
        tuneY = .96 * tuneY + frameY;
        const double tuning = reference > 0 ? 0 : std::atan2(tuneY, tuneX) / (2 * pi);
        int anchor = -1;
        float anchorLevel = largest * .15f;
        for (unsigned i = 0; i < count; ++i) {
            const float value = peaks[i].note - float(tuning);
            const int note = int(std::round(value));
            if (note >= 30 && note <= 60 && std::abs(value - note) < .40f && peaks[i].amplitude > anchorLevel) {
                anchor = note % 12;
                anchorLevel = peaks[i].amplitude;
            }
        }
        if (engine == Engine::Fast) {
            PitchEvidence result;
            result.quality = float(harmonic / sum);
            result.level = largest;
            result.anchor = anchor;
            int lowTone = -1;
            for (unsigned i = 0; i < count; ++i) {
                const auto& peak = peaks[i];
                if (peak.amplitude < largest * .17f)
                    continue;
                const float value = peak.note - float(tuning);
                const int note = int(std::round(value));
                if (note < lowest || note >= lowest + noteCount)
                    continue;
                float partial = 0;
                for (unsigned j = 0; j < i; ++j) {
                    if (peaks[j].amplitude < peak.amplitude * .8f)
                        continue;
                    const double ratio = std::exp2((peak.note - peaks[j].note) / 12.);
                    const double number = std::round(ratio);
                    if (number >= 2 && number <= 6 && std::abs(ratio - number) < .024 * number)
                        partial = std::max(partial, number == 2 ? .68f : .86f);
                }
                // Low percussion can create a strong, short-lived spectral peak.
                // Keep its contribution small unless the pitch is also present above it.
                const float weight = note < 43 ? .24f : note < 47 ? .68f : 1.f;
                const float strength = peak.amplitude * (1 - partial);
                result.chroma[note % 12] += weight * strength;
                result.melody[note % 12] += melodyWeight(note) * strength;
                if (peak.amplitude >= largest * .31f && note < 73) {
                    if (lowTone < 0)
                        lowTone = note % 12;
                    if (result.bass < 0 && note >= 43)
                        result.bass = note % 12;
                }
            }
            normalize(result);
            if (lowTone >= 0 && result.chroma[lowTone] >= .095f)
                result.bass = lowTone;
            return result;
        }
        std::array<float, gridSize> residual{};
        for (unsigned i = 0; i < count; ++i) {
            const auto& peak = peaks[i];
            const double position = 3 * (peak.note - tuning - lowest);
            if (position < 0 || position >= gridSize - 1)
                continue;
            const int floor = int(position);
            const float fraction = float(position - floor);
            // Mild compression helps quieter pitches without flattening quiet overtones.
            const float amplitude = std::pow(peak.amplitude / largest, .88f);
            residual[floor] += amplitude * (1 - fraction);
            residual[floor + 1] += amplitude * fraction;
        }
        std::array<float, noteCount * 2> gains{};
        for (int pass = 0; pass < (engine == Engine::Detailed ? 12 : 7); ++pass)
            for (int index = 0; index < int(dictionary.size()); ++index) {
                // Update the harmonic template first so it can account for its own partials.
                const int i = index ^ 1;
                const auto& note = dictionary[i];
                float dot = 0;
                for (unsigned p = 0; p < note.count; ++p)
                    dot += residual[note.partials[p].bin] * note.partials[p].weight;
                const float change = std::max(-gains[i], (dot - .043f) / note.norm);
                if (std::abs(change) < .0005f)
                    continue;
                gains[i] += change;
                for (unsigned p = 0; p < note.count; ++p)
                    residual[note.partials[p].bin] -= change * note.partials[p].weight;
            }
        std::array<float, noteCount> notes{};
        float maximum = 0;
        for (int i = 0; i < noteCount; ++i) {
            notes[i] = gains[2 * i] + gains[2 * i + 1];
            maximum = std::max(maximum, notes[i]);
        }
        PitchEvidence result;
        result.quality = float(harmonic / sum);
        result.level = largest;
        result.anchor = anchor;
        for (int i = 0; i < noteCount; ++i) {
            if (result.bass < 0 && lowest + i < 73 && notes[i] > maximum * .34f)
                result.bass = (lowest + i) % 12;
            if (notes[i] > maximum * .10f) {
                result.chroma[(lowest + i) % 12] += notes[i];
                result.melody[(lowest + i) % 12] += melodyWeight(lowest + i) * notes[i];
            }
        }
        normalize(result);
        return result;
    }

  private:
    static float melodyWeight(int note) {
        return std::clamp((note - 46.f) / 13.f, .06f, 1.f) * std::clamp((98.f - note) / 19.f, .35f, 1.f);
    }
    static void normalize(PitchEvidence& result) {
        const float total = std::accumulate(result.chroma.begin(), result.chroma.end(), 0.f);
        const float melodic = std::accumulate(result.melody.begin(), result.melody.end(), 0.f);
        if (melodic > 0)
            for (float& tone : result.melody)
                tone /= melodic;
        if (total > 0)
            for (float& tone : result.chroma) {
                tone /= total;
                if (tone > .09f)
                    ++result.notes;
            }
    }
};

inline constexpr char noteLetters[] = "CDEFGAB";
inline constexpr int naturalNotes[]{0, 2, 4, 5, 7, 9, 11};
inline std::string accidentals(int delta) {
    return std::string(size_t(std::abs(delta)), delta < 0 ? 'b' : '#');
}
inline std::string scaleNotes(Estimate key, NoteNames spelling) {
    if (key.root < 0)
        return {};
    constexpr int major[]{0, 2, 4, 5, 7, 9, 11};
    constexpr int minor[]{0, 2, 3, 5, 7, 8, 10};
    const auto& intervals = key.minor ? minor : major;
    const auto name = key.compactName(spelling);
    const auto root = std::find(noteLetters, noteLetters + 7, name.front()) - noteLetters;
    std::string result;
    for (int i = 0; i < 7; ++i) {
        const auto step = (root + i) % 7;
        const int delta = (key.root + intervals[i] - naturalNotes[step] + 18) % 12 - 6;
        if (i)
            result += "  ";
        result += noteLetters[step] + accidentals(delta);
    }
    return result;
}
class KeyTracker {
    std::array<double, 12> pitch{}, melody{}, low{}, previous{};
    std::array<std::array<unsigned, 12>, 12> bassMotion{};
    int bassCandidate = -1, lastAnchor = -1;
    unsigned stableFrames = 0, absentFrames = 0;
    double frames = 0;
  public:
    void reset() { *this = {}; }
    void breakStream() {
        previous = {};
        bassCandidate = lastAnchor = -1;
        stableFrames = absentFrames = 0;
    }
    void add(const PitchEvidence& frame) {
        const int anchor = frame.notes >= 2 && frame.quality >= .36f ? frame.anchor : -1;
        if (anchor != bassCandidate) {
            bassCandidate = anchor;
            stableFrames = 0;
        }
        if (anchor < 0) {
            if (++absentFrames > 6)
                lastAnchor = -1;
        } else {
            absentFrames = 0;
            if (++stableFrames == 4 && anchor != lastAnchor) {
                if (lastAnchor >= 0)
                    ++bassMotion[lastAnchor][anchor];
                lastAnchor = anchor;
            }
        }
        if (frame.notes < 1 || frame.quality < .22f)
            return;
        const double weight = std::min(1., 2. * frame.quality) *
                              std::clamp(std::sqrt(frame.level / .018), .16, 1.25);
        for (int i = 0; i < 12; ++i) {
            pitch[i] += weight * frame.chroma[i];
            // A pitch present in consecutive windows carries more weight than
            // a single broadband transient or a strong low-register partial.
            melody[i] += weight * (.76 * frame.melody[i] + .24 * std::min(previous[i], double(frame.melody[i])));
            previous[i] = frame.melody[i];
        }
        if (frame.bass >= 0)
            low[frame.bass] += weight;
        frames += weight;
    }
    Estimate result(double minimumFrames = 8) const {
        if (frames < minimumFrames)
            return {};
        double variance = 0, melodyVariance = 0;
        const double melodyTotal = std::accumulate(melody.begin(), melody.end(), 0.);
        unsigned degrees = 0;
        for (unsigned i = 0; i < pitch.size(); ++i) {
            const double norm = pitch[i] / frames;
            variance += (norm - 1. / 12) * (norm - 1. / 12);
            const double higher = melodyTotal > 0 ? melody[i] / melodyTotal : norm;
            melodyVariance += (higher - 1. / 12) * (higher - 1. / 12);
            degrees += std::max(norm, higher) > .047;
        }
        if (degrees < 3 || variance < .003)
            return {};
        constexpr float profile[2][12] = {
            {6.35f, 2.23f, 3.48f, 2.33f, 4.38f, 4.09f, 2.52f, 5.19f, 2.39f, 3.66f, 2.29f, 2.88f},
            {6.33f, 2.68f, 3.52f, 5.38f, 2.60f, 3.53f, 2.54f, 4.75f, 3.98f, 2.69f, 3.34f, 3.17f}
        };
        constexpr std::array<int, 12> majorTypes{0, -1, 1, -1, 1, 0, -1, 0, -1, 1, -1, 2};
        constexpr std::array<int, 12> minorTypes{1, -1, 2, 0, -1, 1, -1, 1, 0, -1, 0, -1};
        struct RatedKey { double score, outside; int root; bool minor; };
        std::array<RatedKey, 24> ranked{};
        size_t index = 0;
        for (int m = 0; m < 2; ++m) {
            const double mean = std::accumulate(profile[m], profile[m] + 12, 0.) / 12;
            double norm = 0;
            for (float p : profile[m])
                norm += (p - mean) * (p - mean);
            for (int r = 0; r < 12; ++r) {
                double score = 0, highScore = 0, outside = 0;
                const auto& scale = m ? minorTypes : majorTypes;
                for (int i = 0; i < 12; ++i) {
                    const double weight = pitch[(r + i) % 12] / frames;
                    const double above = melodyTotal > 0 ? melody[(r + i) % 12] / melodyTotal : weight;
                    score += (weight - 1. / 12) * (profile[m][i] - mean);
                    highScore += (above - 1. / 12) * (profile[m][i] - mean);
                    if (scale[i] < 0)
                        outside += (.44 * weight + .56 * above) * (m && i == 11 ? .45 : 1.);
                }
                score = .31 * score / std::sqrt(norm * variance) +
                        .57 * highScore / std::sqrt(norm * std::max(.00001, melodyVariance)) - .62 * outside;
                score += .085 * low[r] / frames;
                // A repeated approach into the tonic from its fourth or fifth
                // helps resolve relative modes that share the same pitch set.
                const auto fromFifth = bassMotion[(r + 7) % 12][r];
                const auto fromFourth = bassMotion[(r + 5) % 12][r];
                const auto fromFlatSeventh = m ? bassMotion[(r + 10) % 12][r] : 0;
                score += .086 * std::min(2u, fromFifth) + .071 * std::min(2u, fromFourth) +
                         .038 * std::min(2u, fromFlatSeventh);
                const int relative = (r + (m ? 3 : 9)) % 12;
                const auto relativeArrivals = bassMotion[(relative + 5) % 12][relative] +
                                              bassMotion[(relative + 7) % 12][relative];
                if (fromFourth + fromFifth + relativeArrivals >= 2) {
                    // Relative keys cover the same notes. Give the more
                    // frequently grounded tonic a bounded preference.
                    score += std::clamp(.58 * (low[r] - low[relative]) / frames, -.070, .070);
                }
                ranked[index++] = {score, outside, r, m != 0};
            }
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.score > b.score; });
        const auto& best = ranked[0];
        const auto margin = best.score - ranked[1].score;
        if (best.score < .44 || best.outside > .29)
            return {};
        double confidence = std::clamp(.46 * best.score + 2.10 * margin, 0., 1.);
        if (degrees < 5)
            confidence = std::min(.56, confidence);
        return {best.root, best.minor, float(confidence)};
    }
};
} // namespace onion
