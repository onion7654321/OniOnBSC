#pragma once
#include "SignalAnalysis.hpp"
#include "Settings.hpp"

namespace onion {
struct TempoResult {
    float bpm = 0, confidence = 0;
    bool inferred = false;
    bool hostMatched = false;
    float alternate = 0;
};
class TempoTracker {
    static constexpr unsigned capacity = 3400, minLag = 25, maxLag = 150;
    using Envelope = std::array<float, capacity>;
    struct Hit {
        unsigned index;
        float weight, time;
    };
    struct Attacks {
        std::array<Hit, capacity / 12 + 1> hits{};
        unsigned count = 0;
        void add(Hit hit) {
            if (count && hit.index - hits[count - 1].index < 12) {
                if (hit.weight > hits[count - 1].weight)
                    hits[count - 1] = hit;
            } else
                hits[count++] = hit;
        }
        float intervalSupport(float lag) const {
            if (count < 2)
                return 0;
            float total = 0, matched = 0;
            for (unsigned i = 1; i < count; ++i) {
                const auto& a = hits[i - 1];
                const auto& b = hits[i];
                const float weight = std::sqrt(a.weight * b.weight);
                const float error = std::abs((b.time - a.time) / lag - 1);
                total += weight;
                matched += weight * std::max(0.f, 1 - error / .15f);
            }
            return total > 0 ? matched / total : 0;
        }
        float gridSupport(float lag) const {
            if (count < 4)
                return 0;
            std::complex<double> phase{};
            double total = 0;
            for (unsigned i = 0; i < count; ++i) {
                const double weight = std::sqrt(hits[i].weight);
                phase += std::polar(weight, 2 * pi * hits[i].time / lag);
                total += weight;
            }
            return float(std::abs(phase) / total);
        }
        // A fit through beat-aligned onsets reduces the finite-window bias of
        // the spectral/interpolated autocorrelation estimate.
        float periodFromHits(float lag) const {
            unsigned matching = 0;
            double total = 0, support = 0, sum = 0, weight = 0;
            for (unsigned i = 1; i < count; ++i) {
                for (unsigned j = i; j > 0; --j) {
                    const auto& start = hits[j - 1];
                    const auto& end = hits[i];
                    const float span = end.time - start.time;
                    const float grids = span / lag;
                    if (grids > 6.15f)
                        break;
                    if (grids < .62f)
                        continue;
                    const float importance = std::sqrt(start.weight * end.weight);
                    total += importance;
                    const int beats = int(std::lround(grids));
                    if (std::abs(grids - beats) > .115f)
                        continue;
                    support += importance;
                    const double leverage = importance * beats;
                    sum += leverage * span / beats;
                    weight += leverage;
                    ++matching;
                }
            }
            if (matching < 6 || support < .58 * total)
                return 0;
            return float(sum / weight);
        }
    };
    static constexpr unsigned energyBands = 5, spectralBands = 2;
    std::array<Envelope, energyBands + spectralBands> onset{};
    std::array<float, 5> previous{}, power{};
    std::array<std::array<float, 4>, 2> filters{};
    std::array<float, 4> pole{};
    std::array<double, 201> votes{}, weightedBpm{}, reliability{}, inferredVotes{};
    static constexpr unsigned transientSize = 1024;
    FFT transients{transientSize};
    std::array<Stereo, transientSize> transientInput{};
    std::array<float, transientSize / 2 + 1> previousSpectrum{};
    static constexpr unsigned voteFrames = 600, longestVote = 3 * voteFrames;
    uint64_t cursor = 0, last = 0, voteStart = 0, nextVote = voteFrames;
    TempoResult votedTempo, context, previousSegment;
    unsigned bucketSamples = 0;
    uint64_t samples = 0, boundary = 480;
    double sampleRate = 48000;
    Engine engine = Engine::Balanced;
    unsigned range = 0;

    static void smooth(const Envelope& source, Envelope& result, unsigned n) {
        for (unsigned i = 2; i + 2 < n; ++i)
            result[i] = .08f * (source[i - 2] + source[i + 2]) + .23f * (source[i - 1] + source[i + 1]) +
                        .38f * source[i];
    }
    static Attacks attacks(const Envelope& envelope, unsigned n, float threshold) {
        Attacks result;
        const float maximum = *std::max_element(envelope.begin(), envelope.begin() + n);
        if (maximum < 1e-5f)
            return result;
        for (unsigned i = 2; i + 2 < n; ++i) {
            const float value = envelope[i];
            if (value < maximum * threshold || value <= envelope[i - 1] || value < envelope[i + 1])
                continue;
            const auto before = std::min_element(envelope.begin() + (i > 8 ? i - 8 : 0), envelope.begin() + i);
            const auto after = std::min_element(envelope.begin() + i + 1, envelope.begin() + std::min(n, i + 9));
            if (value - std::max(*before, *after) <= maximum * .075f)
                continue;
            const float edge = *before + .38f * (value - *before);
            unsigned first = i;
            while (first > 0 && i - first < 8 && envelope[first - 1] > edge)
                --first;
            const float slope = first ? envelope[first] - envelope[first - 1] : 0;
            const float time = slope > 0 ? first - std::clamp((envelope[first] - edge) / slope, 0.f, 1.f) : first;
            result.add({i, value / maximum, time});
        }
        return result;
    }
    static std::array<float, maxLag + 2> autocorrelation(const Envelope& envelope, unsigned n) {
        std::array<float, maxLag + 2> result{};
        for (unsigned lag = minLag - 1; lag <= maxLag + 1 && lag + 30 < n; ++lag) {
            double cross = 0, a = 0, b = 0;
            for (unsigned i = lag; i < n; ++i) {
                const float first = envelope[i], second = envelope[i - lag];
                cross += first * second;
                a += first * first;
                b += second * second;
            }
            result[lag] = float(cross / std::sqrt(std::max(.00001, a * b)));
        }
        return result;
    }
    static float pulseSupport(const Envelope& input, unsigned n, double period) {
        if (n < 3.0 * period)
            return 0;
        float best = 0;
        const auto center = unsigned(std::lround(period));
        const unsigned radius = std::max(2u, unsigned(std::lround(.035 * period)));
        for (unsigned lag = center - radius; lag <= center + radius && lag + 30 < n; ++lag) {
            double a = 0, b = 0, aa = 0, bb = 0, ab = 0;
            for (unsigned i = lag; i < n; ++i) {
                const double x = input[i - lag], y = input[i];
                a += x;
                b += y;
                aa += x * x;
                bb += y * y;
                ab += x * y;
            }
            const double count = n - lag;
            const double power = std::max(0., aa - a * a / count) * std::max(0., bb - b * b / count);
            if (power > 1e-12)
                best = std::max(best, float((ab - a * b / count) / std::sqrt(power)));
        }
        return best;
    }
    float alternatePulse(uint64_t end, unsigned n, float bpm) const {
        if (n < 310 || bpm <= 0)
            return 0;
        const double period = 6000. / bpm;
        float half = 0, twice = 0;
        for (unsigned band : {0u, 2u, energyBands, energyBands + 1}) {
            Envelope raw{}, filtered{};
            const auto start = end - n;
            for (unsigned i = 0; i < n; ++i)
                raw[i] = onset[band][(start + i) % capacity];
            smooth(raw, filtered, n);
            const float primary = pulseSupport(filtered, n, period);
            if (primary < .10f)
                continue;
            if (bpm >= 80) {
                const float candidate = pulseSupport(filtered, n, 2 * period);
                if (candidate >= std::max(.21f, .55f * primary))
                    half = std::max(half, candidate);
            }
            if (bpm <= 146) {
                const float candidate = pulseSupport(filtered, n, .5 * period);
                if (candidate >= std::max(.19f, .50f * primary))
                    twice = std::max(twice, candidate);
            }
        }
        if (!half && !twice)
            return 0;
        if (half && (!twice || half + (bpm >= 112 ? .095f : -.095f) >= twice))
            return bpm * .5f;
        return bpm * 2;
    }
    // Log-spectral attacks retain the timing of plucks and strums even when
    // their bass energy or inter-onset gaps do not follow the beat.
    TempoResult spectralPulse(uint64_t end, unsigned n) const {
        if (n < 356)
            return {};
        Envelope combined{}, smoothed{};
        unsigned activeBands = 0;
        for (unsigned band = energyBands; band < onset.size(); ++band) {
            double energy = 0;
            const auto start = end - n;
            for (unsigned i = 0; i < n; ++i) {
                const float x = onset[band][(start + i) % capacity];
                energy += double(x) * x;
            }
            if (energy < .013)
                continue;
            const float gain = float(1. / std::sqrt(energy));
            for (unsigned i = 0; i < n; ++i)
                combined[i] += gain * onset[band][(start + i) % capacity];
            ++activeBands;
        }
        if (!activeBands)
            return {};
        smooth(combined, smoothed, n);
        constexpr unsigned correlationSize = 4 * maxLag + 3;
        std::array<float, correlationSize> ac{};
        std::array<double, capacity + 1> sum{}, square{};
        for (unsigned i = 0; i < n; ++i) {
            sum[i + 1] = sum[i] + smoothed[i];
            square[i + 1] = square[i] + double(smoothed[i]) * smoothed[i];
        }
        const unsigned limit = std::min<unsigned>(correlationSize - 2, n * 3 / 5);
        for (unsigned lag = minLag - 1; lag <= limit; ++lag) {
            const double a = sum[n - lag], b = sum[n] - sum[lag];
            const double count = n - lag;
            const double va = std::max(0., square[n - lag] - a * a / count);
            const double vb = std::max(0., square[n] - square[lag] - b * b / count);
            double product = 0;
            for (unsigned i = lag; i < n; ++i)
                product += double(smoothed[i]) * smoothed[i - lag];
            ac[lag] = float((product - a * b / count) / std::sqrt(std::max(1e-10, va * vb)));
        }
        const auto bestAt = [&](unsigned center, unsigned radius) {
            const auto lo = std::max(minLag, center > radius ? center - radius : 0);
            const auto hi = std::min(limit - 1, center + radius);
            if (lo > hi)
                return 0u;
            return unsigned(std::max_element(ac.begin() + lo, ac.begin() + hi + 1) - ac.begin());
        };
        const auto lower = std::max(minLag, unsigned(std::floor(6000. / tempoMax[range])));
        const auto upper = std::min(maxLag, unsigned(std::ceil(6000. / tempoMin[range])));
        unsigned best = 0;
        float score = .22f, repeat = 0;
        for (unsigned lag = lower; lag <= upper && 3 * lag <= n; ++lag) {
            if (ac[lag] < .155f || ac[lag] < ac[lag - 1] || ac[lag] < ac[lag + 1])
                continue;
            const unsigned twice = bestAt(2 * lag, 3), third = bestAt(3 * lag, 4);
            const float recurrence = .33f * std::max(0.f, ac[twice]) + .16f * std::max(0.f, ac[third]);
            const float value = ac[lag] + recurrence;
            if (value > score) {
                score = value;
                best = lag;
                repeat = recurrence;
            }
        }
        if (!best || repeat < .035f)
            return {};
        const auto refine = [&](unsigned lag) {
            const float curvature = ac[lag - 1] + ac[lag + 1] - 2 * ac[lag];
            return lag + (curvature < 0 ?
                std::clamp(.5f * (ac[lag - 1] - ac[lag + 1]) / curvature, -.5f, .5f) : 0.f);
        };
        double weight = ac[best], period = weight * refine(best);
        for (unsigned multiple = 2; multiple <= 4; ++multiple) {
            const auto peak = bestAt(best * multiple, multiple + 1);
            if (!peak || ac[peak] < std::max(.11f, .48f * ac[best]))
                continue;
            const double w = ac[peak] * std::sqrt(double(multiple));
            period += w * refine(peak) / multiple;
            weight += w;
        }
        const float confidence = std::min(.92f, .42f + .72f * score);
        return {std::clamp(float(6000 * weight / period), float(tempoMin[range]), float(tempoMax[range])),
                confidence, false};
    }
    TempoResult sparsePulse(const Attacks& accents) const {
        if (accents.count < 3)
            return {};
        std::array<unsigned, capacity / 12 + 1> gaps{};
        const unsigned count = accents.count - 1;
        for (unsigned i = 0; i < count; ++i)
            gaps[i] = accents.hits[i + 1].index - accents.hits[i].index;
        std::nth_element(gaps.begin(), gaps.begin() + count / 2, gaps.begin() + count);
        const unsigned period = gaps[count / 2];
        if (period <= maxLag || period > 440)
            return {};
        double sum = 0, weight = 0;
        float matching = 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto& a = accents.hits[i];
            const auto& b = accents.hits[i + 1];
            const float distance = b.time - a.time;
            if (std::abs(distance - period) <= period * .08f) {
                const float importance = std::sqrt(a.weight * b.weight);
                sum += importance * distance;
                weight += importance;
                ++matching;
            }
        }
        if (matching < 2 || matching / count < .65f || weight <= 0)
            return {};
        // A repeating accent slower than 40/min can mark a bar. Infer its beat
        // in a plausible tempo range and expose that inference to the user.
        const double pulse = 6000 * weight / sum;
        float bpm = 0;
        for (const double multiple : {2., 4.}) {
            const float next = float(pulse * multiple);
            if (next >= tempoMin[range] && next <= tempoMax[range] &&
                (!bpm || std::abs(std::log2(next / 116)) < std::abs(std::log2(bpm / 116))))
                bpm = next;
        }
        return bpm > 0 ? TempoResult{bpm, float(std::min(.53, .37 + .16 * matching / count)), true} : TempoResult{};
    }
    TempoResult directPulse(const Envelope& envelope, const Envelope& bass, unsigned n, const Attacks& hits) const {
        if (hits.count < 3)
            return {};
        const auto fullAC = autocorrelation(envelope, n);
        const auto bassAC = autocorrelation(bass, n);
        const bool hasBass = *std::max_element(bassAC.begin(), bassAC.end()) > .18f;
        const auto lowHits = hasBass ? attacks(bass, n, .20f) : Attacks{};
        auto score = fullAC;
        if (hasBass)
            for (unsigned i = minLag - 1; i <= maxLag + 1; ++i)
                score[i] = .65f * fullAC[i] + .35f * bassAC[i];
        float best = .255f;
        unsigned period = 0;
        for (unsigned lag = minLag; lag <= maxLag && lag * 2 < n; ++lag) {
            if (score[lag] < score[lag - 1] || score[lag] < score[lag + 1])
                continue;
            const float bpmAtLag = 6000.f / lag;
            if (bpmAtLag < tempoMin[range] - 1.8f || bpmAtLag > tempoMax[range] + 1.8f)
                continue;
            const float support = hits.intervalSupport(float(lag));
            const float repeat = lag * 2 <= maxLag ? .075f * score[lag * 2] : 0;
            const float prior = .125f * std::abs(std::log2(bpmAtLag / 116));
            // Validate the autocorrelation peak against the phase of the attacks.
            // The low band helps when hats and ghost notes mark subdivisions.
            const float grid = .09f * hits.gridSupport(float(lag)) + .08f * lowHits.gridSupport(float(lag));
            const float value = score[lag] + repeat + .22f * support + grid - prior;
            if (score[lag] > .205f && value > best) {
                best = value;
                period = lag;
            }
        }
        if (!period)
            return {};
        float bassSupport = lowHits.intervalSupport(float(period));
        if (lowHits.count >= 3 && bassSupport < .38f) {
            // Two autocorrelation peaks can be octaves apart when melodic and
            // measure accents recur less often than an audible kick pulse.
            const auto dominant = period;
            const float correlationFloor = lowHits.count >= 5 ? .58f : .79f;
            const float supportFloor = lowHits.count >= 5 ? .71f : .89f;
            for (double factor : {.5, 2.}) {
                const int expected = int(std::lround(factor * dominant));
                for (int lag = expected - 2; lag <= expected + 2; ++lag) {
                    if (lag < int(minLag) || lag > int(maxLag) || unsigned(lag * 2) >= n)
                        continue;
                    const float bpm = 6000.f / lag;
                    if (bpm < tempoMin[range] - 1.f || bpm > tempoMax[range] + 1.f ||
                        bassAC[lag] < std::max(correlationFloor, .68f * bassAC[dominant]) ||
                        score[lag] < .48f * score[dominant] ||
                        bassAC[lag] < bassAC[lag - 1] || bassAC[lag] < bassAC[lag + 1])
                        continue;
                    const float support = lowHits.intervalSupport(float(lag));
                    if (support >= supportFloor && support > bassSupport) {
                        bassSupport = support;
                        period = unsigned(lag);
                    }
                }
            }
        }
        const auto refinedLag = [&](unsigned k) {
            const float left = score[k - 1], peak = score[k], right = score[k + 1];
            const float curve = left + right - 2 * peak;
            return k + (curve < 0 ? std::clamp(.5f * (left - right) / curve, -.5f, .5f) : 0);
        };
        const float center = refinedLag(period);
        double sum = center * score[period], weight = score[period];
        for (unsigned order = 2; center * order + 2 < maxLag; ++order) {
            const unsigned bins = unsigned(std::lround(center * order));
            const unsigned lo = std::max(minLag, bins - 2 * order);
            const unsigned hi = std::min(maxLag, bins + 2 * order);
            const auto peak = std::max_element(score.begin() + lo, score.begin() + hi + 1);
            if (*peak >= .74f * score[period]) {
                const float importance = *peak * order;
                sum += importance * refinedLag(unsigned(peak - score.begin())) / order;
                weight += importance;
            }
        }
        const float rough = std::clamp(float(6000 * weight / sum), float(tempoMin[range]), float(tempoMax[range]));
        double coherence = -1;
        float estimate = rough;
        const int variation = engine == Engine::Fast ? 7 : 16;
        for (int step = -variation; step <= variation; ++step) {
            const float candidate = rough + .10f * step;
            if (candidate < tempoMin[range] || candidate > tempoMax[range])
                continue;
            const auto turn = std::polar(1., (2 * pi / 6000) * candidate);
            std::complex<double> phase{1, 0}, energy{};
            for (unsigned i = 2; i + 2 < n; ++i) {
                energy += static_cast<double>(envelope[i] + .45f * bass[i]) * phase;
                phase *= turn;
            }
            if (const double value = std::norm(energy); value > coherence) {
                coherence = value;
                estimate = candidate;
            }
        }
        const bool regularBass = bassSupport >= .72f && bassAC[period] >= .58f;
        const float bassCertainty = regularBass ? .70f * bassAC[period] + .19f * bassSupport : 0.f;
        const float certainty = std::min(n < 270 ? .59f : .99f,
            std::max(score[period] + .12f * hits.intervalSupport(center), bassCertainty));
        if (certainty >= .65f) {
            const auto& aligned = regularBass ? lowHits : hits;
            const float onsetPeriod = aligned.periodFromHits(6000.f / estimate);
            const float fitted = onsetPeriod > 0 ? 6000.f / onsetPeriod : 0.f;
            if (fitted >= tempoMin[range] && fitted <= tempoMax[range] &&
                std::abs(fitted - estimate) < .023f * estimate)
                estimate += (fitted - estimate) * (regularBass ? .94f : .72f);
        }
        return {estimate, certainty, false};
    }
    void remember(TempoResult result, double seconds) {
        if (result.bpm <= 0)
            return;
        const int center = int(std::lround(result.bpm)) - 40;
        for (int shift = -2; shift <= 2; ++shift) {
            const int i = center + shift;
            if (i < 0 || i >= int(votes.size()))
                continue;
            const double weight = seconds * result.confidence * result.confidence *
                                  (result.inferred ? .65 : 1.) * (1. - .26 * std::abs(shift));
            votes[i] += weight;
            weightedBpm[i] += weight * result.bpm;
            reliability[i] += weight * result.confidence;
            if (result.inferred)
                inferredVotes[i] += weight;
        }
        const auto voteAt = [&](double bpm) {
            const int below = int(std::floor(bpm)) - 40;
            if (bpm < 40 || bpm > 240)
                return 0.;
            if (below == int(votes.size()) - 1)
                return votes[below];
            const double after = bpm - std::floor(bpm);
            return (1 - after) * votes[below] + after * votes[below + 1];
        };
        double best = 0;
        for (unsigned i = 0; i < votes.size(); ++i) {
            if (votes[i] <= 0)
                continue;
            const double bpm = weightedBpm[i] / votes[i];
            // Let independently measured half- and double-time windows
            // strengthen their shared tempo family without inventing votes.
            const double score = votes[i] + .42 * std::max(voteAt(bpm * .5), voteAt(bpm * 2));
            if (score > best) {
                best = score;
                votedTempo = {float(bpm), float(reliability[i] / votes[i]), inferredVotes[i] > .5 * votes[i]};
            }
        }
    }
    void captureFlux() {
        if (samples < transientSize)
            return;
        const auto first = samples - transientSize;
        transients.measure([&](unsigned i) { return transientInput[(first + i) % transientSize]; });
        std::array<float, spectralBands> rise{};
        std::array<unsigned, spectralBands> bins{};
        const double binHz = sampleRate / transientSize;
        for (unsigned i = unsigned(std::ceil(370 / binHz)); i < transients.magnitude.size() && i * binHz < 5600.; ++i) {
            const unsigned band = i * binHz >= 1450;
            const float value = std::log1p(1100 * transients.magnitude[i]);
            rise[band] += std::max(0.f, value - previousSpectrum[i] - .008f);
            previousSpectrum[i] = value;
            ++bins[band];
        }
        for (unsigned i = 0; i < spectralBands; ++i)
            onset[energyBands + i][cursor % capacity] = bins[i] ? rise[i] / bins[i] : 0;
    }
    void captureFrame() {
        for (unsigned band = 0; band < power.size(); ++band) {
            const float level = std::log1p(90 * std::sqrt(power[band] / bucketSamples));
            onset[band][cursor % capacity] = std::max(0.f, level - previous[band] - .009f);
            previous[band] += .43f * (level - previous[band]);
        }
        captureFlux();
        ++cursor;
        boundary = uint64_t(std::llround((cursor + 1) * sampleRate / 100));
        power = {};
        bucketSamples = 0;
    }
  public:
    TempoResult session;
    void reset(double sr, Engine method, unsigned limits) {
        engine = method;
        range = limits;
        sampleRate = sr;
        onset = {};
        previous = power = {};
        filters = {};
        previousSpectrum = {};
        votes = weightedBpm = reliability = inferredVotes = {};
        session = votedTempo = context = previousSegment = {};
        cursor = last = voteStart = samples = bucketSamples = 0;
        nextVote = voteFrames;
        boundary = uint64_t(std::llround(sr / 100));
        const float hz[]{145, 580, 2250, 7000};
        for (unsigned i = 0; i < pole.size(); ++i)
            pole[i] = float(-std::expm1(-2 * pi * hz[i] / sr));
    }
    void breakStream() {
        // Segment boundaries never contribute artificial onset intervals.
        previousSegment = session;
        context = {};
        onset = {};
        previous = power = {};
        filters = {};
        previousSpectrum = {};
        cursor = last = voteStart = samples = bucketSamples = 0;
        nextVote = voteFrames;
        boundary = uint64_t(std::llround(sampleRate / 100));
    }
    void push(Stereo sample) {
        transientInput[samples % transientSize] = sample;
        const float channels[]{sample.left, sample.right};
        for (unsigned ch = 0; ch < 2; ++ch) {
            auto& state = filters[ch];
            const float x = channels[ch];
            for (unsigned i = 0; i < state.size(); ++i)
                state[i] += pole[i] * (x - state[i]);
            power[0] += .5f * state[0] * state[0];
            for (unsigned i = 1; i < state.size(); ++i) {
                const float band = state[i] - state[i - 1];
                power[i] += .5f * band * band;
            }
            const float band = x - state.back();
            power[4] += .5f * band * band;
        }
        ++bucketSamples;
        if (++samples >= boundary)
            captureFrame();
    }
  private:
    TempoResult estimate(uint64_t end, unsigned n) const {
        if (n < 115)
            return {};
        Envelope broadband{}, bass{}, accents{}, smoothFull{}, smoothBass{}, smoothAccents{};
        constexpr float bandWeights[]{1.25f, .87f, .82f, .70f, .55f};
        for (unsigned band = 0; band < energyBands; ++band) {
            if (engine == Engine::Fast && (band == 1 || band == 3))
                continue;
            float energy = 0;
            for (unsigned i = 0; i < n; ++i) {
                const float level = onset[band][(end - n + i) % capacity];
                energy += level * level;
            }
            if (energy < .016f)
                continue;
            const float norm = bandWeights[band] / std::sqrt(energy);
            for (unsigned i = 0; i < n; ++i) {
                const float level = norm * onset[band][(end - n + i) % capacity];
                broadband[i] += level;
                if (band < 2)
                    bass[i] += level * (band == 0 ? 1.3f : .65f);
                else
                    accents[i] += level;
            }
        }
        smooth(broadband, smoothFull, n);
        smooth(bass, smoothBass, n);
        smooth(accents, smoothAccents, n);
        const auto fullHits = attacks(smoothFull, n, .23f);
        const auto trebleHits = attacks(smoothAccents, n, .29f);
        const auto direct = directPulse(smoothFull, smoothBass, n, fullHits);
        if (direct.confidence >= .62f)
            return direct;
        auto bar = sparsePulse(trebleHits);
        if (!bar.bpm)
            bar = sparsePulse(fullHits);
        return bar.bpm ? bar : direct;
    }

    void voteUntil(uint64_t end) {
        const auto n = unsigned(end - voteStart);
        const auto candidate = measureWindow(end, n);
        if (candidate.bpm > 0) {
            remember(candidate, n / 100.);
            voteStart = end;
        } else if (n >= longestVote) {
            voteStart = end;
        }
    }

    static bool samePulse(float first, float second) {
        return first > 0 && second > 0 && std::abs(first - second) < std::max(1.2f, .013f * first);
    }
    static bool octavePulse(float first, float second) {
        return samePulse(std::max(first, second), 2 * std::min(first, second));
    }
    TempoResult measureWindow(uint64_t end, unsigned n) const {
        auto pulse = estimate(end, n);
        const auto spectral = pulse.confidence >= .84f ? TempoResult{} : spectralPulse(end, n);
        if (spectral.confidence < .59f)
            return pulse;
        if (samePulse(pulse.bpm, spectral.bpm)) {
            if (spectral.confidence > pulse.confidence)
                pulse.bpm = .38f * pulse.bpm + .62f * spectral.bpm;
            pulse.inferred = false;
            pulse.confidence = std::min(.99f, std::max(pulse.confidence, spectral.confidence) + .05f);
            return pulse;
        }
        if (!pulse.inferred && pulse.confidence >= .72f && octavePulse(pulse.bpm, spectral.bpm)) {
            // A spectral onset train often follows accents on every other beat.
            // Keep a well-supported beat grid and preserve the second pulse.
            pulse.alternate = pulse.bpm * (spectral.bpm < pulse.bpm ? .5f : 2.f);
            pulse.confidence = std::min(.99f, pulse.confidence + .04f);
            return pulse;
        }
        if (pulse.inferred || spectral.confidence >= pulse.confidence + .085f)
            return spectral;
        return pulse;
    }

  public:
    TempoResult resolveFastPulse() {
        if (range != fullTempoRange || session.bpm <= tempoMax[standardTempoRange] ||
            !samePulse(session.bpm, context.bpm))
            return session;

        // Give the slower accent grid a chance when the fast pulse could be
        // eighth notes or triplets. Compare both on the same audio window.
        range = standardTempoRange;
        auto slower = measureWindow(cursor, unsigned(std::min(cursor, uint64_t(1600))));
        range = fullTempoRange;
        if (slower.inferred || slower.confidence < std::max(.80f, context.confidence + .04f) ||
            (!octavePulse(session.bpm, slower.bpm) && !samePulse(session.bpm, 3.f * slower.bpm)))
            return session;
        slower.alternate = session.bpm;
        return slower;
    }

    bool hasRecurringAttacks(float bpm) const {
        if (bpm <= 0)
            return false;
        const auto n = unsigned(std::min(cursor, uint64_t(capacity)));
        const auto start = cursor - n;
        const double period = 6000. / bpm;
        if (n < 3 * period)
            return false;
        for (unsigned band : {0u, energyBands, energyBands + 1}) {
            Envelope raw{}, filtered{};
            for (unsigned i = 0; i < n; ++i)
                raw[i] = onset[band][(start + i) % capacity];
            smooth(raw, filtered, n);
            const auto detected = attacks(filtered, n, .24f);
            // Relative confidence alone can be high on faint beating between
            // sustained tones. Require actual attacks in a correlated band.
            const float floor = band == 0 ? .36f : .02f;
            const auto strong = std::count_if(detected.hits.begin(), detected.hits.begin() + detected.count,
                [&](const Hit& hit) { return filtered[hit.index] >= floor; });
            if (strong >= 3 && pulseSupport(filtered, n, period) >= .40f)
                return true;
        }
        return false;
    }

    double alignOnset(double guess) const {
        const auto center = int64_t(std::llround(guess * 100));
        const auto first = std::max<int64_t>({0, int64_t(cursor) - capacity, center - 8});
        const auto lastFrame = std::min<int64_t>(int64_t(cursor) - 1, center + 4);
        if (lastFrame <= first + 2)
            return guess;
        const auto strength = [&](int64_t frame) {
            const auto pos = uint64_t(frame) % capacity;
            float value = onset[energyBands][pos] + onset[energyBands + 1][pos];
            for (unsigned band = 0; band < energyBands; ++band)
                value += .30f * onset[band][pos];
            return value;
        };
        auto peak = first;
        double average = 0;
        for (auto i = first; i <= lastFrame; ++i) {
            const auto value = strength(i);
            average += value;
            if (value > strength(peak))
                peak = i;
        }
        const auto value = strength(peak);
        if (peak == first || peak == lastFrame || value < .09f || value < average * 2.65 / (lastFrame - first + 1))
            return guess;
        const auto floor = .30f * value;
        auto edge = peak;
        while (edge > first + 1 && peak - edge < 4 && strength(edge - 1) >= floor)
            --edge;
        const auto before = strength(edge - 1), after = strength(edge);
        const float fraction = after > before ? std::clamp((floor - before) / (after - before), 0.f, 1.f) : 1.f;
        // Estimate the leading edge within this 10 ms onset bucket.
        return .01 * (edge - .5 + fraction);
    }

    TempoResult measureSection(double start, double end) const {
        const auto tail = std::min(cursor, uint64_t(std::max(0., std::round(end * 100))));
        const auto first = std::min(tail, uint64_t(std::max(0., std::round(start * 100))));
        const unsigned count = unsigned(std::min<uint64_t>(tail - first, capacity));
        if (cursor - tail + count > capacity)
            return {};
        auto pulse = measureWindow(tail, count);
        if (const auto alternate = alternatePulse(tail, count, pulse.bpm))
            pulse.alternate = alternate;
        return pulse;
    }
    void update(bool final = false) {
        if (!final && cursor - last < 52)
            return;
        if (cursor != last) {
            last = cursor;
            const auto span = unsigned(std::min(cursor, uint64_t(1600)));
            context = measureWindow(cursor, span);
        }
        // Count separate time spans for Session tempo. Only extend a span when
        // its onsets are too sparse to estimate a tempo at the first boundary.
        if (cursor - voteStart > capacity) {
            voteStart = cursor - capacity;
            nextVote = voteStart + voteFrames;
        }
        while (nextVote <= cursor) {
            voteUntil(nextVote);
            nextVote += voteFrames;
        }
        if (final && voteStart < cursor)
            voteUntil(cursor);
        const auto before = session;
        session = votedTempo.bpm > 0 ? votedTempo : context;
        // The longer window gives a finer reading when it agrees with the
        // winning tempo cluster. Its estimate does not add votes to that cluster.
        if (votedTempo.bpm > 0 && cursor >= 600 && !session.inferred && !context.inferred &&
            context.confidence >= .65f && samePulse(session.bpm, context.bpm))
            session.bpm = context.bpm;
        if (cursor >= 950 && !context.inferred && context.confidence >= .76f &&
            octavePulse(session.bpm, context.bpm))
            session = context;
        if (session.inferred && !context.inferred && context.confidence >= .62f)
            session = context;
        if (previousSegment.bpm > 0 &&
            (session.bpm <= 0 || (cursor < 310 && session.confidence < previousSegment.confidence)))
            session = previousSegment;
        if (session.bpm > 0) {
            const auto span = unsigned(std::min(cursor, uint64_t(1600)));
            const auto alternate = alternatePulse(cursor, span, session.bpm);
            if (alternate)
                session.alternate = alternate;
            else if (before.alternate > 0 && std::abs(session.bpm - before.bpm) < .025f * session.bpm)
                session.alternate = session.bpm * (before.alternate < before.bpm ? .5f : 2.f);
        }
    }
};
} // namespace onion
