#pragma once
#include "Neural.hpp"
#include "AudioFile.hpp"
#include "MidiFile.hpp"
#include "Classic.hpp"
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace onion {
class Inspector {
    static constexpr size_t packetSize = 128, packetCapacity = 1024;
    struct Packet {
        std::array<Stereo, packetSize> samples{};
        double rate = 0, bpm = 0, project = -1;
        uint64_t position = 0, generation = 0;
        unsigned count = 0;
        bool playing = false;
    };
    std::unique_ptr<Packet[]> packets = std::make_unique<Packet[]>(packetCapacity);
    alignas(64) std::atomic<uint64_t> written{0};
    alignas(64) std::atomic<uint64_t> consumed{0};
    static constexpr uint64_t nextGeneration = 1ULL << 32;
    static constexpr uint32_t fileMode = 1u << 16;
    std::atomic<uint64_t> command{nextGeneration};
    std::atomic<bool> closing{false};
    Decimator decimator;
    double sourceRate = 0, rate = 24000;
    uint64_t clock = 0;
    bool wasCapturing = false, playingLastBlock = false, captureSawPlayback = false;
    uint64_t captureGeneration = 0;
    std::atomic<uint64_t> transportStarts{0};
    std::mutex sourceMutex;
    std::filesystem::path requestedFile;
    uint64_t fileRequest = 0;
    std::array<std::optional<Snapshot>, 2> fileResults;
    std::mutex snapshotMutex;
    Snapshot display;
    std::atomic<uint64_t> revision{0};
    std::thread worker;

    struct LiveAudio {
        std::deque<Stereo> samples;
        uint64_t first = 0;
        void clear() { samples.clear(); first = 0; }
        void add(uint64_t frame, Stereo sample, size_t limit) {
            if (frame < first || frame > first + samples.size()) {
                samples.clear();
                first = frame;
            } else if (frame < first + samples.size()) {
                samples.resize(size_t(frame - first));
            }
            samples.push_back(sample);
            if (samples.size() > limit) {
                samples.pop_front();
                ++first;
            }
        }
        std::vector<Stereo> read(uint64_t from, uint64_t end) const {
            if (from < first || end > first + samples.size() || end <= from)
                return {};
            return {samples.begin() + (from - first), samples.begin() + (end - first)};
        }
    };

    void publish(Snapshot next) {
        const std::lock_guard<std::mutex> lock(snapshotMutex);
        display = std::move(next);
        revision.fetch_add(1, std::memory_order_release);
    }
    void push(const Packet& packet) {
        const auto tail = written.load(std::memory_order_relaxed);
        if (tail - consumed.load(std::memory_order_acquire) == packetCapacity)
            return;
        packets[tail % packetCapacity] = packet;
        written.store(tail + 1, std::memory_order_release);
    }
    void changeSource(std::filesystem::path path) {
        const std::lock_guard<std::mutex> lock(sourceMutex);
        requestedFile = std::move(path);
        ++fileRequest;
        fileResults = {};
        auto before = command.load(std::memory_order_acquire);
        for (;;) {
            auto after = before + nextGeneration;
            after = requestedFile.empty() ? after & ~uint64_t(fileMode) : after | fileMode;
            if (command.compare_exchange_weak(before, after, std::memory_order_acq_rel))
                return;
        }
    }
    struct InferenceSummary {
        struct Reading {
            AnalysisResult result;
            double duration;
        };
        std::deque<Reading> readings;

        void append(AnalysisResult result, double length) {
            if (readings.size() >= 512)
                readings.pop_front();
            readings.push_back({std::move(result), length});
        }

        TempoResult tempo() const {
            TempoResult best;
            double bestWeight = 0;
            for (const auto& seed : readings) {
                if (seed.result.tempo.bpm <= 0)
                    continue;
                double sum = 0, weight = 0;
                for (const auto& row : readings) {
                    if (row.result.tempo.bpm <= 0)
                        continue;
                    double measured = row.result.tempo.bpm;
                    if (std::abs(measured - seed.result.tempo.bpm) > 2.2 && row.result.tempo.inferred)
                        for (auto family : {measured * .5, measured * 2.})
                            if (std::abs(family - seed.result.tempo.bpm) <= 2.2)
                                measured = family;
                    if (std::abs(measured - seed.result.tempo.bpm) > 2.2)
                        continue;
                    const auto evidence = row.duration * row.result.tempo.confidence *
                                          (row.result.tempo.inferred ? .8 : 1.);
                    sum += evidence * measured;
                    weight += evidence;
                }
                if (weight > bestWeight) {
                    bestWeight = weight;
                    best = seed.result.tempo;
                    if (!best.hostMatched && weight > 0) best.bpm = float(sum / weight);
                }
            }
            return best;
        }

        Estimate key() const {
            std::array<double, 24> support{};
            std::array<bool, 24> fullEstimate{};
            double weight = 0;
            for (const auto& row : readings) {
                const auto& key = row.result.key;
                if (key.root < 0)
                    continue;
                const auto index = key.root + (key.minor ? 12 : 0);
                support[index] += row.duration * key.confidence;
                fullEstimate[index] |= !key.approximate;
                weight += row.duration;
            }
            const auto best = std::max_element(support.begin(), support.end());
            if (*best <= 0)
                return {};
            const auto index = int(best - support.begin());
            return {index % 12, index >= 12, float(*best / weight), !fullEstimate[index]};
        }

        void apply(Snapshot& view) const {
            view.session = tempo();
            view.scale = key();
        }
    };

    struct Analyzers {
        std::unique_ptr<NeuralAnalyzer> modern;
        std::unique_ptr<ClassicAnalyzer> classic;

        template<class Cancel>
        AnalysisResult detect(Mode mode, const std::vector<Stereo>& input, double rate,
                              double hostTempo, Cancel cancelled) {
            if (mode == Mode::Classic) {
                if (!classic) classic = std::make_unique<ClassicAnalyzer>();
                return classic->detect(input, rate, hostTempo, cancelled);
            }
            if (!modern) modern = std::make_unique<NeuralAnalyzer>();
            return modern->detect(neuralMono(input, rate), hostTempo, cancelled);
        }
    };

    static constexpr unsigned sectionSeconds = 28;

    template<class Cancel>
    void analyzeFile(const std::filesystem::path& path, Snapshot& view, Analyzers& engines, Mode mode, Cancel cancelled) {
        view.file = {FileStage::Reading, path.filename().u8string(), -1, MidiFile::supports(path)};
        if (cancelled())
            return;
        publish(view);
        if (view.file.midi) {
            Snapshot midi;
            const bool ok = MidiFile::analyze(path, view.generation, midi);
            midi.generation = view.generation;
            midi.file = view.file;
            midi.file.stage = ok ? FileStage::Ready : FileStage::Error;
            midi.file.progress = ok ? 1 : -1;
            if (!cancelled()) view = std::move(midi);
            return;
        }
        AudioFile input;
        if (!input.open(path)) {
            view.file.stage = FileStage::Error;
            return;
        }
        Decimator downsample;
        const auto rate = downsample.reset(input.rate());
        const auto chunkFrames = size_t(sectionSeconds * rate);
        std::array<Stereo, 4096> buffer{};
        std::vector<Stereo> chunk;
        chunk.reserve(chunkFrames);
        InferenceSummary summary;
        uint64_t sourceFrames = 0;
        view.status = AnalysisStatus::Running;
        const auto scan = [&] {
            auto result = engines.detect(mode, chunk, rate, 0, cancelled);
            summary.append(std::move(result), chunk.size() / rate);
            chunk.clear();
        };
        try {
            while (!cancelled()) {
                const auto count = input.read(buffer.data(), buffer.size());
                if (!count)
                    break;
                for (size_t i = 0; i < count; ++i) {
                    auto sample = buffer[i];
                    if (downsample.process(sample)) chunk.push_back(sample);
                    if (chunk.size() == chunkFrames) {
                        scan();
                        if (cancelled()) return;
                    }
                }
                sourceFrames += count;
                if (double(sourceFrames) / input.rate() > view.seconds + .6) {
                    view.seconds = double(sourceFrames) / input.rate();
                    view.file.progress = input.frames() ? std::min(.95, double(sourceFrames) / input.frames() * .95) : -1;
                    publish(view);
                }
            }
            if (cancelled()) return;
            if (!chunk.empty()) scan();
            if (cancelled()) return;
            view.seconds = double(sourceFrames) / input.rate();
            summary.apply(view);
            view.file.stage = sourceFrames ? FileStage::Ready : FileStage::Error;
            view.file.progress = sourceFrames ? 1 : -1;
            view.status = AnalysisStatus::Checked;
        } catch (const std::exception&) {
            view.file.stage = FileStage::Error;
            view.status = AnalysisStatus::Unavailable;
        }
    }

    void inspect() {
        using Time = std::chrono::steady_clock;
        struct Passage {
            uint64_t start, end;
            double tempo;
            Stage complete;
        };
        LiveAudio capture;
        Analyzers engines;
        InferenceSummary summary;
        Snapshot view;
        std::deque<Passage> waiting;
        uint64_t tail = 0, expected = 0, elapsed = 0, lastSound = 0, begin = 0;
        double inputRate = 24000, nextProject = -1, segmentTempo = 0;
        bool active = false, wasPlaying = false, sawPlayback = false, contiguous = false, dirty = false;
        bool tempoChanged = false;
        auto lastAudio = Time::now(), lastPublish = lastAudio;
        const auto finish = [&](Stage after) {
            if (!active)
                return;
            if (lastSound > begin)
                waiting.push_back({begin, lastSound, tempoChanged ? 0 : segmentTempo, after});
            elapsed = lastSound;
            active = false;
            view.seconds = elapsed / inputRate;
            dirty = true;
        };

        while (!closing.load(std::memory_order_acquire)) {
            const auto state = command.load(std::memory_order_acquire);
            const auto version = state >> 32;
            const bool fileInput = (state & fileMode) != 0;
            const auto settings = Options::fromAnalysis(uint32_t(state));
            const auto cancelled = [&] { return closing.load() || generation() != version; };
            if (view.generation != version) {
                view = {};
                view.generation = version;
                summary = {};
                capture.clear();
                waiting.clear();
                active = wasPlaying = sawPlayback = contiguous = dirty = false;
                elapsed = lastSound = begin = 0;
                if (settings.mode == Mode::Classic) engines.modern.reset();
                else engines.classic.reset();
                if (fileInput) {
                    if (!readCachedFile(settings.mode, version, view)) {
                        std::filesystem::path path;
                        uint64_t request;
                        {
                            const std::lock_guard<std::mutex> lock(sourceMutex);
                            if (cancelled()) continue;
                            path = requestedFile;
                            request = fileRequest;
                        }
                        analyzeFile(path, view, engines, settings.mode, cancelled);
                        if (view.file.stage == FileStage::Ready) {
                            const std::lock_guard<std::mutex> lock(sourceMutex);
                            if (request == fileRequest) {
                                // MIDI tempo and key are independent of the audio engine.
                                if (view.file.midi) fileResults = {view, view};
                                else fileResults[unsigned(settings.mode)] = view;
                            }
                        }
                    }
                }
                if (!cancelled()) publish(view);
            }
            if (cancelled())
                continue;
            if (fileInput) {
                tail = written.load(std::memory_order_acquire);
                consumed.store(tail, std::memory_order_release);
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                continue;
            }

            const auto available = written.load(std::memory_order_acquire);
            const auto end = std::min(available, tail + 256);
            const auto previous = tail;
            while (tail < end) {
                const auto& packet = packets[tail++ % packetCapacity];
                if (packet.generation != version)
                    continue;
                if (inputRate != packet.rate) {
                    view = {};
                    view.generation = version;
                    summary = {};
                    capture.clear();
                    waiting.clear();
                    active = contiguous = false;
                    inputRate = packet.rate;
                    elapsed = lastSound = 0;
                    dirty = true;
                }
                if (packet.playing && !wasPlaying) {
                    finish(Stage::Held);
                    if (settings.resetOnPlay) {
                        summary = {};
                        capture.clear();
                        waiting.clear();
                        elapsed = lastSound = 0;
                        view.session = {};
                        view.scale = {};
                    }
                    contiguous = false;
                    dirty = true;
                }
                if (!packet.playing && wasPlaying) {
                    finish(Stage::Held);
                    contiguous = false;
                }
                sawPlayback |= packet.playing;
                wasPlaying = packet.playing;

                if (packet.playing || !sawPlayback) {
                    if (contiguous && packet.position != expected) {
                        finish(Stage::Held);
                    } else if (contiguous && packet.project >= 0 && nextProject >= 0 &&
                               std::abs(packet.project - nextProject) > .004) {
                        finish(Stage::Held);
                    }
                    contiguous = true;
                    expected = packet.position + packet.count;
                    nextProject = packet.project >= 0 ? packet.project + packet.count / inputRate : -1;
                    const float floor = settings.mode == Mode::Modern ? .00010f : .00062f;
                    for (unsigned i = 0; i < packet.count; ++i) {
                        const auto sample = packet.samples[i];
                        const bool audible = std::max(std::abs(sample.left), std::abs(sample.right)) > floor;
                        if (!active) {
                            if (!audible) continue;
                            begin = elapsed;
                            segmentTempo = packet.bpm;
                            tempoChanged = false;
                            active = true;
                        }
                        capture.add(elapsed++, sample, size_t(120 * inputRate));
                        if (audible) lastSound = elapsed;
                        const auto silenceLimit = silenceSeconds[settings.silence];
                        if (silenceLimit > 0 && double(elapsed - lastSound) >= silenceLimit * inputRate)
                            finish(Stage::Silent);
                        dirty = true;
                    }
                    if (active && packet.bpm > 0 && segmentTempo > 0 && std::abs(packet.bpm - segmentTempo) > .1)
                        tempoChanged = true;
                }
                lastAudio = Time::now();
            }
            consumed.store(tail, std::memory_order_release);
            const auto now = Time::now();
            if (active && tail == previous &&
                now - lastAudio >= std::chrono::duration<double>(std::max(.7, silenceSeconds[settings.silence])))
                finish(wasPlaying ? Stage::Silent : Stage::Held);
            if (!active && !waiting.empty() && tail == available && !cancelled()) {
                const auto part = waiting.front();
                waiting.pop_front();
                const auto transport = transportStarts.load(std::memory_order_acquire);
                const auto interrupted = [&] {
                    return cancelled() || transportStarts.load(std::memory_order_acquire) != transport;
                };
                view.stage = part.complete;
                view.status = AnalysisStatus::Running;
                publish(view);
                try {
                    auto current = summary;
                    for (uint64_t start = std::max(part.start, capture.first); start < part.end && !interrupted();) {
                        const uint64_t stop = std::min(part.end, start + uint64_t(sectionSeconds * inputRate));
                        const auto data = capture.read(start, stop);
                        if (!data.empty()) {
                            auto estimate = engines.detect(settings.mode, data, inputRate, part.tempo, interrupted);
                            if (interrupted()) break;
                            current.append(std::move(estimate), (stop - start) / inputRate);
                        }
                        start = stop;
                    }
                    if (!interrupted()) {
                        view.seconds = double(elapsed) / inputRate;
                        current.apply(view);
                        summary = std::move(current);
                        view.status = AnalysisStatus::Checked;
                    } else if (!cancelled()) {
                        waiting.push_front(part);
                        view.status = AnalysisStatus::Idle;
                    }
                } catch (const std::exception&) {
                    view.status = AnalysisStatus::Unavailable;
                }
                if (!cancelled()) publish(view);
                dirty = false;
            } else if (dirty && now - lastPublish >= std::chrono::milliseconds(90) && !cancelled()) {
                view.seconds = double(active ? lastSound : elapsed) / inputRate;
                if (active) {
                    view.stage = Stage::Listening;
                    view.status = AnalysisStatus::Idle;
                }
                publish(view);
                lastPublish = now;
                dirty = false;
            }
            if (tail == available)
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
    }
    static float clean(float value) {
        return std::isfinite(value) && std::abs(value) >= 1e-15f ? std::clamp(value, -128.f, 128.f) : 0.f;
    }

  public:
    Inspector() : worker([this] { inspect(); }) {}
    ~Inspector() {
        closing.store(true, std::memory_order_release);
        worker.join();
    }
    uint64_t generation() const { return command.load(std::memory_order_acquire) >> 32; }
    void loadFile(std::filesystem::path path) { changeSource(std::move(path)); }
    void useLiveInput() { changeSource({}); }
    void restart() {
        const std::lock_guard<std::mutex> lock(sourceMutex);
        ++fileRequest;
        fileResults = {};
        command.fetch_add(nextGeneration, std::memory_order_acq_rel);
    }
    void setOptions(const Options& options) {
        const auto bits = options.analysisWord();
        auto before = command.load(std::memory_order_acquire);
        for (;;) {
            auto after = (before & ~uint64_t(Options::analysisMask)) | bits;
            if ((before ^ after) & Options::modeBit)
                after += nextGeneration;
            if (before == after || command.compare_exchange_weak(before, after, std::memory_order_acq_rel))
                return;
        }
    }
    bool readCachedFile(Mode mode, uint64_t version, Snapshot& result) {
        const std::lock_guard<std::mutex> lock(sourceMutex);
        const auto state = command.load(std::memory_order_acquire);
        if (!(state & fileMode) || (state >> 32) != version ||
            Options::fromAnalysis(uint32_t(state)).mode != mode)
            return false;
        const auto& cached = fileResults[unsigned(mode)];
        if (!cached)
            return false;
        result = *cached;
        result.generation = version;
        return true;
    }
    bool read(Snapshot& result, uint64_t& seen) {
        if (revision.load(std::memory_order_acquire) == seen)
            return false;
        const std::lock_guard<std::mutex> lock(snapshotMutex);
        result = display;
        seen = revision.load(std::memory_order_relaxed);
        return true;
    }
    void process(const float** input, float** output, uint32_t frames, double sampleRate, bool playing, double bpm,
                 double project = -1) {
        const bool stopped = !playing && playingLastBlock;
        if (playing && !playingLastBlock)
            transportStarts.fetch_add(1, std::memory_order_release);
        playingLastBlock = playing;
        const auto state = command.load(std::memory_order_acquire);
        const bool captureHost = !(state & fileMode);
        const auto version = state >> 32;
        if (version != captureGeneration) {
            captureGeneration = version;
            captureSawPlayback = false;
        }
        captureSawPlayback |= playing;
        const bool captureAudio = captureHost && (playing || !captureSawPlayback);
        if (captureHost && (!wasCapturing || sampleRate != sourceRate)) {
            sourceRate = sampleRate;
            rate = decimator.reset(sampleRate);
            clock = 0;
        }
        wasCapturing = captureHost;
        Packet next;
        next.rate = rate;
        next.position = clock;
        next.generation = version;
        next.playing = playing;
        next.bpm = bpm;
        if (captureHost && stopped)
            push(next);
        for (uint32_t i = 0; i < frames; ++i) {
            const float l = input[0][i], r = input[1][i];
            if (captureAudio) {
                Stereo capture{clean(l), clean(r)};
                if (decimator.process(capture)) {
                    if (!next.count)
                        next.project = project >= 0 ? project + i / sampleRate : -1;
                    next.samples[next.count++] = capture;
                    ++clock;
                    if (next.count == packetSize) {
                        push(next);
                        next.count = 0;
                        next.position = clock;
                    }
                }
            }
            output[0][i] = l;
            output[1][i] = r;
        }
        if (next.count)
            push(next);
    }
};
} // namespace onion
