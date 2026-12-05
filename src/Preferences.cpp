#include "Settings.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#ifdef _WIN32
# include <windows.h>
#endif

namespace onion {
namespace {
std::filesystem::path preferenceFile() {
#ifdef _WIN32
    if (const auto folder = _wgetenv(L"APPDATA"); folder && *folder)
        return std::filesystem::path(folder) / "MiAudio" / "OniOnBSC" / "settings.txt";
#else
    if (const auto folder = std::getenv("XDG_CONFIG_HOME"); folder && *folder)
        return std::filesystem::path(folder) / "MiAudio" / "OniOnBSC" / "settings.txt";
    if (const auto folder = std::getenv("HOME"); folder && *folder)
        return std::filesystem::path(folder) / ".config" / "MiAudio" / "OniOnBSC" / "settings.txt";
#endif
    return {};
}
}
Options loadDefaults() {
    std::ifstream file(preferenceFile(), std::ios::binary);
    char stored[512]{};
    return file.getline(stored, sizeof(stored)) ? Options::decode(stored) : Options{};
}
bool saveDefaults(const Options& options) {
    const auto path = preferenceFile();
    if (path.empty())
        return false;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
        return false;
    static std::atomic<unsigned> counter{0};
    auto partial = path;
    const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
    partial += "." + std::to_string(id) + "-" + std::to_string(counter++) + ".tmp";
    std::ofstream file(partial, std::ios::binary | std::ios::trunc);
    file << options.encode() << '\n';
    file.close();
    bool saved = bool(file);
    if (saved) {
#ifdef _WIN32
        saved = MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        std::filesystem::rename(partial, path, error);
        saved = !error;
#endif
    }
    if (!saved)
        std::filesystem::remove(partial, error);
    return saved;
}
} // namespace onion
