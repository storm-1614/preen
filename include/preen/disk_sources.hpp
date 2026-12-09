#pragma once

#include "preen/pacman_cleanup.hpp"

#include <filesystem>
#include <utility>
#include <vector>

namespace preen {

enum class DiskCategory { directory, application_cache, package_cache, system_logs, temporary_files, trash };

struct DiskSource {
    DiskSource(DiskCategory category, std::filesystem::path root,
               std::vector<std::filesystem::path> roots = {})
        : category(category), root(std::move(root)), roots(std::move(roots)) {}

    DiskCategory category;
    std::filesystem::path root;
    // All locations measured for one overview row. Empty means `root` alone;
    // the trash row lists every discovered home and volume trash here.
    std::vector<std::filesystem::path> roots;
};

inline std::vector<std::filesystem::path> scan_roots(const DiskSource& source) {
    return source.roots.empty() ? std::vector<std::filesystem::path>{source.root} : source.roots;
}

// A trash directory discovered on the current user's mounted filesystems.
// `mount` is the mount point for per-volume trash directories and empty for
// the XDG home trash.
struct TrashRoot {
    std::filesystem::path root;
    std::filesystem::path mount;
    bool home = false;
};

[[nodiscard]] std::vector<DiskSource> discover_disk_sources(const PacmanRunner& run = run_pacman_command);

// Existing trash directories for the current user, home trash first. An empty
// `mounts` path reads PREEN_MOUNTS_FILE when it is set, otherwise
// /proc/self/mounts; the parameter exists for tests.
[[nodiscard]] std::vector<TrashRoot> discover_trash_roots(
    const std::filesystem::path& mounts = {});

}  // namespace preen
