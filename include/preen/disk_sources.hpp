#pragma once

#include "preen/cleanup_rules.hpp"
#include "preen/package_cache.hpp"
#include "preen/scan.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

namespace preen {

enum class DiskCategory { directory, application_cache, package_cache, system_cache, system_logs, temporary_files, trash };

struct DiskSource {
    DiskSource(DiskCategory category, std::filesystem::path root,
               std::vector<std::filesystem::path> roots = {},
               CacheBase cache_base = CacheBase::cache, std::string label = {},
               bool cache_usage_only = false)
        : category(category), root(std::move(root)), roots(std::move(roots)),
          cache_base(cache_base), label(std::move(label)),
          cache_usage_only(cache_usage_only) {}

    DiskCategory category;
    std::filesystem::path root;
    // All locations measured for one overview row. Empty means `root` alone;
    // the trash row lists every discovered home and volume trash here.
    std::vector<std::filesystem::path> roots;
    // Which rule base applies when this row is an application-cache location.
    CacheBase cache_base = CacheBase::cache;
    // Optional display name; empty means the category label.
    std::string label;
    // Application-data and application-config roots contain much more than
    // caches. Measure only rule-matched cache candidates for those rows so the
    // overview does not report documents, profiles, and package stores as
    // cache usage.
    bool cache_usage_only = false;
    PackageBackend package_backend = PackageBackend::pacman;
};

// One user-writable cache location. The same XDG layout is not assumed for
// every application: Chromium-family and Electron apps keep caches under
// XDG_CONFIG_HOME, and Flatpak keeps them under ~/.var/app.
struct CacheLocation {
    CacheBase base;
    std::filesystem::path path;
};

[[nodiscard]] std::vector<CacheLocation> discover_cache_locations();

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

[[nodiscard]] std::vector<DiskSource> discover_disk_sources(
    const PackageCommandRunner& run = {}, std::optional<PackageBackend> backend = {});

struct DiskSourceUsage {
    std::uint64_t bytes = 0;
    bool partial = false;
    bool missing = false;
};

// Measure one overview row. For cache rows whose root mixes caches with other
// application data, only the rule-matched candidates are summed.
[[nodiscard]] DiskSourceUsage measure_disk_source(const DiskSource& source,
                                                  std::stop_token stop = {});

// Existing trash directories for the current user, home trash first. An empty
// `mounts` path reads PREEN_MOUNTS_FILE when it is set, otherwise
// /proc/self/mounts; the parameter exists for tests.
[[nodiscard]] std::vector<TrashRoot> discover_trash_roots(
    const std::filesystem::path& mounts = {});

}  // namespace preen
