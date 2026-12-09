#include "preen/disk_sources.hpp"

#include <cstdlib>

namespace preen {
namespace {

namespace fs = std::filesystem;

fs::path xdg_home(const char* variable, const fs::path& fallback) {
    if (const auto* value = std::getenv(variable); value != nullptr && fs::path(value).is_absolute()) {
        return value;
    }
    if (const auto* home = std::getenv("HOME"); home != nullptr && fs::path(home).is_absolute()) {
        return fs::path(home) / fallback;
    }
    return {};
}

}  // namespace

std::vector<DiskSource> discover_disk_sources(const PacmanRunner& run) {
    std::vector<DiskSource> sources;
    if (const auto cache = xdg_home("XDG_CACHE_HOME", ".cache"); !cache.empty()) {
        sources.push_back({DiskCategory::application_cache, cache});
    }
    for (const auto& path : pacman_directories(run).paths) {
        sources.push_back({DiskCategory::package_cache, path});
    }
    sources.push_back({DiskCategory::system_logs, "/var/log"});
    sources.push_back({DiskCategory::temporary_files, "/var/tmp"});
    if (const auto data = xdg_home("XDG_DATA_HOME", ".local/share"); !data.empty()) {
        sources.push_back({DiskCategory::trash, data / "Trash"});
    }
    return sources;
}

}  // namespace preen
