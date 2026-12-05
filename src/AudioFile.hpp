#pragma once

#include "SignalAnalysis.hpp"
#include <filesystem>
#include <memory>

namespace onion {
class AudioFile {
    struct Decoder;
    std::unique_ptr<Decoder> decoder;

  public:
    AudioFile();
    ~AudioFile();
    static bool supports(const std::filesystem::path& path);
    bool open(const std::filesystem::path& path);
    void close();
    bool seek(uint64_t frame);
    unsigned rate() const;
    uint64_t frames() const;
    size_t read(Stereo* output, size_t capacity);
};
} // namespace onion
