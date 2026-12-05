#pragma once

#include "Music.hpp"
#include <atomic>
#include <chrono>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
#endif

namespace onion {
class SpectralKeyAnalysis {
    static constexpr size_t window = 4096, hop = 1024;
    FFT spectrum{window};
    PitchModel pitches;

public:
    template<class Cancel>
    Estimate detect(const std::vector<float>& audio, Cancel cancelled) {
        pitches.reset();
        KeyTracker key;
        std::array<unsigned, 12> runs{}, sustained{};
        for (size_t offset = 0; offset + window <= audio.size() && !cancelled(); offset += hop) {
            spectrum.measure([&](unsigned i) { return Stereo{audio[offset + i], audio[offset + i]}; });
            auto frame = pitches.measure(spectrum, 22050., Engine::Balanced, 0.);
            float total = 0, melodyTotal = 0;
            frame.notes = 0;
            for (size_t pc = 0; pc < runs.size(); ++pc) {
                auto& run = runs[pc];
                if (frame.quality >= .40f && frame.chroma[pc] > .095f)
                    ++run;
                else
                    run = 0;
                if (run >= 3) {
                    ++sustained[pc];
                    total += frame.chroma[pc];
                    melodyTotal += frame.melody[pc];
                    ++frame.notes;
                } else {
                    frame.chroma[pc] = 0;
                    frame.melody[pc] = 0;
                }
            }
            if (!frame.notes)
                continue;
            if (frame.bass >= 0 && !frame.chroma[frame.bass]) frame.bass = -1;
            if (frame.anchor >= 0 && !frame.chroma[frame.anchor]) frame.anchor = -1;
            for (size_t pc = 0; pc < runs.size(); ++pc) {
                frame.chroma[pc] /= total;
                frame.melody[pc] = melodyTotal > 0 ? frame.melody[pc] / melodyTotal : frame.chroma[pc];
            }
            key.add(frame);
        }
        if (std::count_if(sustained.begin(), sustained.end(), [](unsigned n) { return n >= 2; }) < 3 ||
            cancelled())
            return {};
        // Short voiced takes contain fewer analysis frames than a full loop.
        auto estimate = key.result(audio.size() < 22050 ? 2.5 : 6.);
        estimate.confidence *= .72f;
        estimate.approximate = true;
        return estimate;
    }
};

class EssentiaKeyAnalysis {
    struct Job {
        std::filesystem::path dir;

        Job() {
            static std::atomic<unsigned> serial{0};
            const auto temp = std::filesystem::temp_directory_path();
            std::random_device random;
            for (unsigned i = 0; i < 8; ++i) {
                const auto candidate = temp / ("OniOnBSC-" + std::to_string(random()) +
                                              "-" + std::to_string(serial.fetch_add(1)));
                if (std::filesystem::create_directory(candidate)) {
                    dir = candidate;
                    break;
                }
            }
        }

        ~Job() {
            if (!dir.empty()) {
                std::error_code ignored;
                std::filesystem::remove_all(dir, ignored);
            }
        }
    };

    template<class Cancel>
    static bool run(const std::filesystem::path& directory, const std::filesystem::path& input,
                    const std::filesystem::path& output, Cancel cancelled) {
        using Clock = std::chrono::steady_clock;
        const auto timeout = Clock::now() + std::chrono::seconds(15);
        const auto script = directory / "key-worker.cjs";
#ifdef _WIN32
        const auto executable = directory / "node.exe";
        const auto quote = [](const std::filesystem::path& path) {
            return L"\"" + path.wstring() + L"\"";
        };
        auto args = quote(executable) + L" " + quote(script) + L" " + quote(input) + L" " + quote(output);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        std::array<wchar_t, MAX_PATH> systemDirectory{};
        const auto length = GetWindowsDirectoryW(systemDirectory.data(), unsigned(systemDirectory.size()));
        std::wstring environment;
        if (length > 0 && length < systemDirectory.size())
            environment = L"SystemRoot=" + std::wstring(systemDirectory.data(), length);
        environment.push_back(L'\0');
        if (!CreateProcessW(executable.c_str(), args.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, environment.data(), directory.c_str(),
                            &startup, &process))
            return false;
        CloseHandle(process.hThread);
        auto state = WaitForSingleObject(process.hProcess, 0);
        while (state == WAIT_TIMEOUT && !cancelled() && Clock::now() < timeout)
            state = WaitForSingleObject(process.hProcess, 25);
        if (state != WAIT_OBJECT_0) {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 1000);
        }
        DWORD exitCode = 1;
        GetExitCodeProcess(process.hProcess, &exitCode);
        CloseHandle(process.hProcess);
        return state == WAIT_OBJECT_0 && exitCode == 0 && !cancelled();
#else
        const auto executable = directory / "node";
        std::array<std::string, 4> values{executable.string(), script.string(), input.string(), output.string()};
        std::array<char*, 5> args{values[0].data(), values[1].data(), values[2].data(), values[3].data(), nullptr};
        char* environment[]{nullptr};
        pid_t process;
        if (posix_spawn(&process, executable.c_str(), nullptr, nullptr, args.data(), environment) != 0)
            return false;
        int status = 0;
        for (;;) {
            const auto state = waitpid(process, &status, WNOHANG);
            if (state == process)
                return WIFEXITED(status) && WEXITSTATUS(status) == 0 && !cancelled();
            if (state < 0 && errno != EINTR)
                return false;
            if (cancelled() || Clock::now() >= timeout)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        kill(process, SIGKILL);
        while (waitpid(process, &status, 0) < 0 && errno == EINTR) {}
        return false;
#endif
    }

public:
    template<class Cancel>
    static Estimate detect(const std::vector<float>& audio, const std::filesystem::path& resources,
                           Cancel cancelled, const std::array<float, 12>& pitchMass) {
        try {
            const auto directory = std::filesystem::absolute(resources / "essentia");
            if (cancelled() || !std::filesystem::is_regular_file(directory / "key-worker.cjs"))
                return {};
            Job job;
            if (job.dir.empty())
                return {};
#ifndef _WIN32
            std::filesystem::permissions(job.dir, std::filesystem::perms::owner_all);
#endif
            const auto input = job.dir / "audio.f32";
            const auto output = job.dir / "key.txt";
            {
                std::ofstream stream(input, std::ios::binary);
                stream.write(reinterpret_cast<const char*>(audio.data()), audio.size() * sizeof(float));
                stream.close();
                if (!stream) return {};
            }
            if (!run(directory, input, output, cancelled))
                return {};
            std::ifstream result(output);
            const auto read = [&]() -> Estimate {
                std::string note, mode;
                float strength;
                if (!(result >> note >> mode >> strength) || !std::isfinite(strength) || strength < .30f ||
                    (mode != "major" && mode != "minor"))
                    return {};
                for (int root = 0; root < 12; ++root)
                    if (note == noteName(root, NoteNames::Sharps) || note == noteName(root, NoteNames::Flats))
                        return {root, mode == "minor", std::min(strength, 1.f)};
                return {};
            };
            const auto primary = read();
            const auto other = read();
            if (primary.root < 0)
                return other;
            if (other.root < 0 || (other.root == primary.root && other.minor == primary.minor))
                return primary;
            const auto outside = [&](const Estimate& key) {
                constexpr unsigned major = 0xAB5, minor = 0x5AD;
                const auto mask = key.minor ? minor : major;
                float total = 0, out = 0;
                for (unsigned pc = 0; pc < pitchMass.size(); ++pc) {
                    total += pitchMass[pc];
                    if ((mask & (1u << ((pc + 12 - key.root) % 12))) == 0)
                        out += pitchMass[pc];
                }
                return total > 0 ? out / total : 0;
            };
            return outside(primary) - outside(other) > .065f ? other : primary;
        } catch (const std::exception&) {
            return {};
        }
    }
};
} // namespace onion
