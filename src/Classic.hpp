#pragma once
#include "Analysis.hpp"
#include <memory>

namespace onion {
class ClassicAnalyzer {
    static constexpr unsigned window = 8192, hop = 2048;
    FFT spectrum{window};
    PitchModel pitches;

public:
    template<class Cancel>
    AnalysisResult detect(const std::vector<Stereo>& audio, double rate, double hostBpm, Cancel cancelled) {
        if (audio.size() < rate || cancelled())
            return {};
        auto onset = std::make_unique<TempoTracker>();
        onset->reset(rate, Engine::Balanced, fullTempoRange);
        pitches.reset();
        KeyTracker key;
        for (size_t offset = 0; offset < audio.size(); offset += hop) {
            if (cancelled())
                return {};
            const auto end = std::min(audio.size(), offset + hop);
            for (size_t i = offset; i < end; ++i)
                onset->push(audio[i]);
            if (offset + window <= audio.size()) {
                spectrum.measure([&](unsigned i) { return audio[offset + i]; });
                key.add(pitches.measure(spectrum, rate, Engine::Balanced, 0.));
            }
        }
        onset->update(true);
        auto tempo = onset->resolveFastPulse();
        if (hostBpm >= 40 && hostBpm <= 240 && tempo.bpm > 0)
            for (const auto candidate : {tempo.bpm, tempo.bpm * .5f, tempo.bpm * 2.f, tempo.alternate})
                if (std::abs(candidate - hostBpm) <= 1.35) {
                    tempo = {float(hostBpm), tempo.confidence, false, true};
                    break;
                }
        return {tempo, key.result()};
    }
};
} // namespace onion
