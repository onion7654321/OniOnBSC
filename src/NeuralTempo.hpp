#pragma once

#include "Tempo.hpp"
#include <memory>

namespace onion {
class BeatFeatures {
    struct Band { unsigned index; float weight; };
    std::array<std::vector<Band>, 128> bank;
    FFT spectrum{1024};

    static double mel(double hz) {
        return hz < 1000 ? hz / (200. / 3) : 15 + std::log(hz / 1000) / (std::log(6.4) / 27);
    }
    static double hz(double mel) {
        return mel < 15 ? mel * (200. / 3) : 1000 * std::exp((mel - 15) * std::log(6.4) / 27);
    }

public:
    BeatFeatures() {
        const auto lo = mel(30), hi = mel(11000);
        std::array<double, 130> h{};
        for (unsigned i = 0; i < h.size(); ++i)
            h[i] = hz(lo + (hi - lo) * i / (h.size() - 1));
        for (unsigned b = 0; b < bank.size(); ++b)
            for (unsigned i = 0; i <= 512; ++i) {
                const double f = i * (22050. / 1024);
                const double v = std::min((f - h[b]) / (h[b + 1] - h[b]),
                                          (h[b + 2] - f) / (h[b + 2] - h[b + 1]));
                if (v > 0) bank[b].push_back({i, float(v)});
            }
    }

    std::vector<float> operator()(const std::vector<float>& audio) {
        if (audio.size() <= 1024)
            return {};
        const size_t frames = 1 + audio.size() / 441;
        std::vector<float> result(frames * bank.size());
        for (size_t frame = 0; frame < frames; ++frame) {
            const auto center = int64_t(frame * 441);
            spectrum.measure([&](unsigned i) {
                auto pos = center + i - 512;
                if (pos < 0) pos = -pos;
                if (pos >= int64_t(audio.size())) pos = 2 * int64_t(audio.size() - 1) - pos;
                const auto value = audio[size_t(pos)];
                return Stereo{value, value};
            });
            for (size_t b = 0; b < bank.size(); ++b) {
                float sum = 0;
                for (const auto& entry : bank[b])
                    sum += entry.weight * spectrum.magnitude[entry.index];
                // Recover the frame-length normalization used by Beat This.
                result[frame * bank.size() + b] = std::log1p(8000 * sum);
            }
        }
        return result;
    }
};

class NeuralTempoDecoder {
    struct Pulse {
        double period = 0;
        float alignment = 0;
    };

    static std::vector<double> peaks(const std::vector<float>& values, unsigned separation) {
        std::vector<size_t> candidates;
        for (size_t i = 1; i + 1 < values.size(); ++i) {
            if (values[i] >= 0 && values[i] > values[i - 1] && values[i] >= values[i + 1])
                candidates.push_back(i);
        }
        std::stable_sort(candidates.begin(), candidates.end(), [&](size_t a, size_t b) { return values[a] > values[b]; });
        std::vector<size_t> selected;
        for (const auto i : candidates) {
            const auto next = std::lower_bound(selected.begin(), selected.end(), i);
            if ((next == selected.end() || *next - i >= separation) &&
                (next == selected.begin() || i - *(next - 1) >= separation))
                selected.insert(next, i);
        }
        std::vector<double> result;
        for (auto i : selected) {
            const double curvature = values[i - 1] - 2 * values[i] + values[i + 1];
            const double correction = curvature < -.00001 ?
                std::clamp(.5 * (values[i - 1] - values[i + 1]) / curvature, -.5, .5) : 0.;
            result.push_back((i + correction) * .02);
        }
        return result;
    }

    // Fit a grid to the neural event times while allowing missed or extra events.
    static Pulse fit(const std::vector<double>& events, double minPeriod, double maxPeriod) {
        if (events.size() < 3)
            return {};
        std::vector<double> gaps;
        for (size_t i = 1; i < events.size(); ++i)
            if (events[i] - events[i - 1] >= minPeriod && events[i] - events[i - 1] <= maxPeriod)
                gaps.push_back(events[i] - events[i - 1]);
        if (gaps.size() < 2)
            return {};
        auto middle = gaps.begin() + gaps.size() / 2;
        std::nth_element(gaps.begin(), middle, gaps.end());
        const double median = *middle;
        const double tolerance = std::min(.105, std::max(.043, .095 * median));
        long most = 0;
        double best = 0, error = std::numeric_limits<double>::infinity();
        const auto count = std::min<size_t>(events.size(), 32);
        for (size_t a = 0; a + 2 < count; ++a) {
            for (size_t b = a + 1; b < std::min(count, a + 8); ++b) {
                const auto beats = std::max(1l, std::lround((events[b] - events[a]) / median));
                const auto period = (events[b] - events[a]) / beats;
                if (period < minPeriod || period > maxPeriod || std::abs(median - period) > .13 * median)
                    continue;
                double x = 0, y = 0, xx = 0, xy = 0, residual = 0;
                long matches = 0;
                long last = -100000;
                for (auto event : events) {
                    const auto beat = std::lround((event - events[a]) / period);
                    const auto e = event - (events[a] + beat * period);
                    if (std::abs(e) > tolerance || beat == last)
                        continue;
                    last = beat;
                    ++matches;
                    x += beat; y += event; xx += double(beat) * beat; xy += beat * event;
                    residual += e * e;
                }
                if (matches < 3 || matches < most || (matches == most && residual >= error))
                    continue;
                const double denom = xx - x * x / matches;
                if (denom <= 0) continue;
                most = matches;
                error = residual;
                best = (xy - x * y / matches) / denom;
            }
        }
        if (most < 3 || most * 5 < long(events.size()) * 3)
            return {};
        return {best, float(most) / float(events.size())};
    }

public:
    static TempoResult reconcile(TempoResult beat, const std::vector<float>& audio) {
        if (beat.hostMatched || (beat.bpm > 85.f && beat.bpm < 175.f))
            return beat;

        auto onset = std::make_unique<TempoTracker>();
        onset->reset(22050., Engine::Balanced, fullTempoRange);
        for (const auto sample : audio)
            onset->push({sample, sample});
        onset->update(true);
        if (beat.bpm <= 0) {
            const auto recovery = onset->resolveFastPulse();
            return recovery.confidence >= .80f && !recovery.inferred && onset->hasRecurringAttacks(recovery.bpm)
                ? recovery : beat;
        }

        const auto periodic = onset->session;
        const double alternate = beat.bpm >= 175 ? beat.bpm / 2. : beat.bpm * 2.;
        const auto consider = [&](float candidate) {
            return std::abs(candidate - alternate) <= .032 * alternate;
        };
        const bool direct = consider(periodic.bpm);
        const bool secondary = beat.bpm >= 175 && consider(periodic.alternate);
        if (!periodic.inferred && periodic.confidence >= .72f && (direct || secondary)) {
            const float previous = beat.bpm;
            beat.bpm = periodic.confidence < .82f ? float(alternate) : (direct ? periodic.bpm : periodic.alternate);
            beat.alternate = previous;
            beat.inferred = true;
        }
        return beat;
    }

    static TempoResult decode(const std::vector<float>& beatLogits, const std::vector<float>& downbeatLogits,
                              double hostTempo) {
        const auto beats = peaks(beatLogits, 12);
        const auto strong = peaks(downbeatLogits, 35);
        const auto beat = fit(beats, .245, 1.53);
        const auto bar = fit(strong, .8, 5.4);
        if (beat.period <= 0 && bar.period <= 0)
            return {};
        double bpm = beat.period > 0 ? 60 / beat.period : 0.;
        bool inferred = false;
        if (bar.period > 0 && bar.alignment >= .72f) {
            const double inBar = beat.period > 0 ? bar.period / beat.period : 4.;
            const auto count = std::lround(inBar);
            if (count >= 2 && count <= 8 && std::abs(count - inBar) < .32) {
                // Slow, two-pulse bars often mark metrical halves of 4/4.
                const auto level = count == 2 && 240. / bar.period <= 190 ? 4 : count;
                const auto estimate = 60. * level / bar.period;
                if (estimate >= 40 && estimate <= 240) {
                    inferred = count == 2 && level == 4;
                    bpm = estimate;
                }
            }
        } else if (bpm >= 40 && bpm < 74 && bpm * 2 <= 190) {
            bpm *= 2;
            inferred = true;
        }
        if (bpm < 40 || bpm > 240)
            return {};
        const double multiplier = bpm >= 116 ? .5 : 2.;
        if (hostTempo >= 40 && hostTempo <= 240) {
            for (const auto candidate : {bpm, bpm * .5, bpm * 2.})
                if (std::abs(candidate - hostTempo) <= 1.35)
                    return {float(hostTempo), .91f, false, true,
                            float(hostTempo * (hostTempo >= 116 ? .5 : 2.))};
        }
        const float confidence = .6f + .30f * std::max(beat.alignment, bar.alignment);
        return {float(bpm), confidence, inferred, false, float(bpm * multiplier)};
    }
};
} // namespace onion
