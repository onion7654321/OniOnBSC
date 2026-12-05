#pragma once
#include "Analysis.hpp"
#include <filesystem>

namespace onion {
class MidiFile {
  public:
    static bool supports(const std::filesystem::path& path);
    static bool analyze(const std::filesystem::path& path, uint64_t generation, Snapshot& output);
};
} // namespace onion
