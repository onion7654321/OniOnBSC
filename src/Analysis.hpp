#pragma once
#include "Music.hpp"
#include "Tempo.hpp"

namespace onion {
class Decimator {
    struct Lowpass {
        float b = 0, a1 = 0, a2 = 0;
        float z1[2]{}, z2[2]{};
        float tick(float input, unsigned channel) {
            const float y = b * input + z1[channel];
            z1[channel] = 2 * b * input - a1 * y + z2[channel];
            z2[channel] = b * input - a2 * y;
            return y;
        }
    };
    std::array<Lowpass, 2> filters{};
    unsigned stride = 1, count = 0;
  public:
    double reset(double rate) {
        stride = unsigned(std::max(1., std::ceil(rate / 26000)));
        count = 0;
        const double analysisRate = rate / stride;
        const double cutoff = std::min(10300., analysisRate * .42);
        const double k = std::tan(pi * cutoff / rate);
        constexpr double q[]{.54119610015, 1.30656296488};
        for (unsigned i = 0; i < filters.size(); ++i) {
            const double gain = 1 / (1 + k / q[i] + k * k);
            filters[i] = {float(k * k * gain), float(2 * (k * k - 1) * gain), float((1 - k / q[i] + k * k) * gain)};
        }
        return analysisRate;
    }
    bool process(Stereo& x) {
        if (stride == 1)
            return true;
        for (auto& filter : filters)
            x = {filter.tick(x.left, 0), filter.tick(x.right, 1)};
        if (++count != stride)
            return false;
        count = 0;
        return true;
    }
};

enum class Stage { Waiting, Listening, Held, Silent };
enum class FileStage { Live, Reading, Ready, Error };

struct FileState {
    FileStage stage = FileStage::Live;
    std::string name;
    double progress = -1;
    bool midi = false;
};

enum class AnalysisStatus { Idle, Running, Checked, Unavailable };

struct Snapshot {
    uint64_t generation = 0;
    Stage stage = Stage::Waiting;
    TempoResult session;
    Estimate scale;
    double seconds = 0;
    FileState file;
    AnalysisStatus status = AnalysisStatus::Idle;
};

struct AnalysisResult {
    TempoResult tempo;
    Estimate key;
};
} // namespace onion
