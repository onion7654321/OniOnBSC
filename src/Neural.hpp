#pragma once

#include "Analysis.hpp"
#include "ModelRuntime.hpp"
#include "NeuralTempo.hpp"
#include "KeyAnalysis.hpp"

namespace onion {

inline std::vector<float> neuralMono(const std::vector<Stereo>& audio, double rate) {
    if (audio.empty() || rate <= 0)
        return {};
    const double step = rate / 22050.;
    const auto length = size_t(std::ceil(audio.size() / step));
    double left = 0, right = 0, cross = 0;
    for (size_t i = 0; i < audio.size(); i += 17) {
        const auto f = audio[i];
        left += f.left * f.left;
        right += f.right * f.right;
        cross += f.left * f.right;
    }
    const bool cancellation = cross < -.80 * std::sqrt(left * right);
    const auto mix = [&](Stereo x) {
        return cancellation ? (left >= right ? x.left : x.right) : (x.left + x.right) * .5f;
    };
    std::vector<float> output(length);
    for (size_t i = 0; i < length; ++i) {
        const double source = i * step;
        const auto a = std::min(size_t(source), audio.size() - 1);
        const float u = float(source - a);
        const auto b = std::min(a + 1, audio.size() - 1);
        output[i] = std::clamp((1 - u) * mix(audio[a]) + u * mix(audio[b]), -1.f, 1.f);
    }
    return output;
}

class NeuralAnalyzer {
    static constexpr size_t noteWindow = 43844, noteOverlap = 7680, noteHop = noteWindow - noteOverlap;
    ModelRuntime runtime;
    ModelRuntime::Session notes{nullptr, {}}, pulse{nullptr, {}};
    BeatFeatures logMel;
    FFT keySpectrum{2048};

    struct Tonality {
        std::array<float, 12> mass{};
        std::array<unsigned, 12> dominant{};
        Estimate key;
        size_t frames = 0, pitched = 0;
    };
    std::unique_ptr<SpectralKeyAnalysis> spectral;

    Tonality noteEvidence(const std::vector<float>& audio) {
        const size_t windows = (audio.size() + noteOverlap / 2 + noteHop - 1) / noteHop;
        std::vector<float> windowsIn(windows * noteWindow);
        for (size_t i = 0; i < windows; ++i) {
            const auto start = int64_t(i * noteHop) - int64_t(noteOverlap / 2);
            const auto begin = std::max<int64_t>(0, start);
            const auto end = std::min<int64_t>(audio.size(), start + noteWindow);
            if (end > begin)
                std::copy(audio.begin() + begin, audio.begin() + end,
                          windowsIn.begin() + i * noteWindow + (begin - start));
        }
        constexpr std::array<const char*, 1> heads{"StatefulPartitionedCall:1"};
        constexpr size_t notesPerFrame = 88, framesPerWindow = 172;
        const std::array<int64_t, 3> dims{int64_t(windows), noteWindow, 1};
        const auto out = runtime.run(notes, "serving_default_input_2:0", windowsIn, dims, heads);
        if (out[0].shape != std::vector<int64_t>{int64_t(windows), framesPerWindow, notesPerFrame})
            throw std::runtime_error("Unexpected note output");
        Tonality result;
        KeyTracker key;
        size_t nextSample = 0;
        for (size_t i = 0; i < windows; ++i) {
            for (size_t f = 15; f < 157; ++f) {
                const auto sample = i * noteHop + (f - 15) * 256;
                if (sample >= audio.size()) break;
                if (sample < nextSample) continue;
                nextSample = sample + 1;
                ++result.frames;
                const auto* pitch = out[0].values.data() + (i * framesPerWindow + f) * notesPerFrame;
                const auto peakNote = std::max_element(pitch, pitch + notesPerFrame);
                const auto strength = *peakNote;
                if (strength < .29f)
                    continue;
                ++result.pitched;
                ++result.dominant[(peakNote - pitch + 21) % 12];
                PitchEvidence frame;
                frame.quality = strength;
                frame.level = .018f;
                float total = 0;
                for (size_t n = 0; n < notesPerFrame; ++n) {
                    const int pc = int((n + 21) % 12);
                    const float weight = std::max(0.f, pitch[n] - .28f);
                    result.mass[pc] += weight;
                    frame.chroma[pc] += weight;
                    total += weight;
                    if (frame.bass < 0 && pitch[n] >= std::max(.32f, .58f * strength))
                        frame.bass = pc;
                }
                for (auto& pc : frame.chroma) {
                    pc /= total;
                    frame.notes += pc >= .07f;
                }
                frame.melody = frame.chroma;
                frame.anchor = frame.bass;
                key.add(frame);
            }
        }
        result.key = key.result();
        result.key.confidence *= .85f;
        result.key.approximate = true;
        return result;
    }

    TempoResult detectTempo(const std::vector<float>& input, double hostBpm) {
        if (!pulse) pulse = runtime.session("model-beats.onnx");
        auto mel = logMel(input);
        constexpr std::array<const char*, 2> beatHeads{"beat_logits", "downbeat_logits"};
        const std::array<int64_t, 3> beatShape{1, int64_t(mel.size() / 128), 128};
        const auto beat = runtime.run(pulse, "mel", mel, beatShape, beatHeads);
        return NeuralTempoDecoder::decode(beat[0].values, beat[1].values, hostBpm);
    }

    template<class Cancel>
    bool hasTonalSpectrum(const std::vector<float>& audio, Cancel cancelled) {
        constexpr size_t window = 2048, hop = 4096;
        size_t audible = 0, tonal = 0;
        for (size_t offset = 0; offset + window <= audio.size() && !cancelled(); offset += hop) {
            keySpectrum.measure([&](unsigned i) { return Stereo{audio[offset + i], audio[offset + i]}; });
            const auto& spectrum = keySpectrum.magnitude;
            float energy = 0, band = 0;
            for (size_t bin = 3; bin + 1 < spectrum.size(); ++bin) {
                energy += spectrum[bin] * spectrum[bin];
                if (bin >= 4 && bin <= 420) {
                    const float left = spectrum[bin - 1], center = spectrum[bin], right = spectrum[bin + 1];
                    band = std::max(band, left * left + center * center + right * right);
                }
            }
            if (energy <= 1e-10f)
                continue;
            ++audible;
            tonal += band >= .13f * energy;
        }
        return tonal >= 2 && tonal * 5 >= audible && !cancelled();
    }

    template<class Cancel>
    Estimate detectKey(const std::vector<float>& input, float peak, Cancel cancelled) {
        // Give the pitch models enough level while preserving the original BPM input.
        std::vector<float> amplified;
        if (peak < .045f) {
            const float gain = std::min(256.f, .16f / peak);
            amplified.resize(input.size());
            std::transform(input.begin(), input.end(), amplified.begin(), [gain](float x) { return gain * x; });
        }
        const auto& audio = amplified.empty() ? input : amplified;
        if (!hasTonalSpectrum(audio, cancelled))
            return {};
        Tonality tone;
        try {
            if (!notes) notes = runtime.session("basic-pitch.onnx");
            tone = noteEvidence(audio);
        } catch (const std::runtime_error&) {
            // The spectrum can still be measured if the model is unavailable.
        }
        if (cancelled()) return {};
        if (tone.pitched >= 8 && tone.pitched >= tone.frames / 12) {
            const auto strongest = *std::max_element(tone.mass.begin(), tone.mass.end());
            const auto classes = std::count_if(tone.mass.begin(), tone.mass.end(),
                                              [strongest](float pc) { return pc > .075f * strongest; });
            const auto dominant = std::count_if(tone.dominant.begin(), tone.dominant.end(),
                [&](unsigned count) { return count >= std::max<size_t>(5, tone.pitched / 16); });
            if (classes >= 3 || (classes == 2 && dominant >= 2)) {
                // On short takes the note histogram is less affected by the
                // spectral overtones than the track-level estimator.
                const bool shortTake = input.size() < 22050 || (!amplified.empty() && input.size() < 3 * 22050);
                if (shortTake && tone.key.root >= 0) return tone.key;
                const auto key = EssentiaKeyAnalysis::detect(audio, runtime.resourceDirectory(), cancelled, tone.mass);
                if (cancelled() || key.root >= 0) return key;
                if (tone.key.root >= 0) return tone.key;
            }
        }
        if (!spectral) spectral = std::make_unique<SpectralKeyAnalysis>();
        return spectral->detect(audio, cancelled);
    }

public:
    template<class Cancel> AnalysisResult detect(const std::vector<float>& input, double hostBpm, Cancel cancelled) {
        if (input.size() < 22050 / 4 || cancelled())
            return {};
        float peak = 0;
        for (float sample : input)
            peak = std::max(peak, std::abs(sample));
        if (peak < .0000075f)
            return {};
        TempoResult tempo;
        if (input.size() >= 22050 && peak >= .001f) {
            try {
                tempo = detectTempo(input, hostBpm);
            } catch (const std::runtime_error&) {
                // Reconcile can recover tempo from onsets without the model.
            }
            if (cancelled()) return {};
            tempo = NeuralTempoDecoder::reconcile(tempo, input);
        }
        if (cancelled()) return {};
        return {tempo, detectKey(input, peak, cancelled)};
    }
};
} // namespace onion
