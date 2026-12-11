#include "preen/package_manager.hpp"
#include "preen/disk_sources.hpp"
#include "preen/cache_cleanup.hpp"
#include "preen/system_cache.hpp"
#include "preen/i18n.hpp"
#include "xdg_home.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include <sys/types.h>
#include <unistd.h>

namespace preen {
namespace {

namespace fs = std::filesystem;

std::string_view cache_location_label(CacheBase base) {
    switch (base) {
    case CacheBase::cache:
        return tr("source.application_cache");
    case CacheBase::data:
        return tr("source.application_data_cache");
    case CacheBase::config:
        return tr("source.application_config_cache");
    case CacheBase::state:
        return tr("source.application_state_cache");
    case CacheBase::flatpak:
        return tr("source.flatpak_cache");
    }
    return tr("source.application_cache");
}

fs::path mounts_location() {
    if (const auto* value = std::getenv("PREEN_MOUNTS_FILE"); value != nullptr && *value != '\0') {
        return value;
    }
    return "/proc/self/mounts";
}

// Mount points in /proc/self/mounts escape space, tab, newline and backslash
// as three-digit octal sequences such as \040.
std::optional<fs::path> decode_mount_point(std::string_view field) {
    std::string decoded;
    decoded.reserve(field.size());
    for (std::size_t i = 0; i < field.size(); ++i) {
        if (field[i] == '\\' && i + 3 < field.size() && field[i + 1] >= '0' && field[i + 1] <= '3' &&
            field[i + 2] >= '0' && field[i + 2] <= '7' && field[i + 3] >= '0' && field[i + 3] <= '7') {
            const int value = (field[i + 1] - '0') * 64 + (field[i + 2] - '0') * 8 + (field[i + 3] - '0');
            if (value == 0) {
                return std::nullopt;
            }
            decoded.push_back(static_cast<char>(value));
            i += 3;
        } else {
            decoded.push_back(field[i]);
        }
    }
    fs::path path(decoded);
    if (path.empty() || !path.is_absolute() ||
        std::ranges::any_of(path, [](const auto& part) { return part == ".."; })) {
        return std::nullopt;
    }
    return path.lexically_normal();
}

std::vector<fs::path> read_mount_points(const fs::path& mounts) {
    std::ifstream input(mounts);
    std::set<fs::path> points;
    std::string line;
    while (std::getline(input, line)) {
        const auto separator = line.find(' ');
        if (separator == std::string::npos) {
            continue;
        }
        auto field = std::string_view(line).substr(separator + 1);
        field = field.substr(0, field.find(' '));
        if (auto point = decode_mount_point(field)) {
            points.insert(std::move(*point));
        }
    }
    return {points.begin(), points.end()};
}

bool usable_shared_trash(const fs::path& path) {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    if (error || !fs::is_directory(status)) {
        return false;
    }
    return (status.permissions() & fs::perms::sticky_bit) != fs::perms::none;
}

std::optional<TrashRoot> volume_trash(const fs::path& mount, uid_t uid) {
    std::error_code error;
    const auto shared = mount / ".Trash";
    if (usable_shared_trash(shared)) {
        const auto candidate = shared / std::to_string(uid);
        const auto status = fs::symlink_status(candidate, error);
        if (!error && fs::is_directory(status)) {
            return TrashRoot{candidate, mount, false};
        }
    }
    const auto candidate = mount / (".Trash-" + std::to_string(uid));
    const auto status = fs::symlink_status(candidate, error);
    if (!error && fs::is_directory(status)) {
        return TrashRoot{candidate, mount, false};
    }
    return std::nullopt;
}

}  // namespace

std::vector<TrashRoot> discover_trash_roots(const fs::path& mounts) {
    std::vector<TrashRoot> roots;
    std::set<fs::path> seen;
    const auto add = [&](TrashRoot candidate) {
        std::error_code error;
        auto key = fs::weakly_canonical(candidate.root, error);
        if (error) {
            key = candidate.root.lexically_normal();
        }
        if (seen.insert(std::move(key)).second) {
            roots.push_back(std::move(candidate));
        }
    };

    if (const auto data = xdg_home("XDG_DATA_HOME", ".local/share"); !data.empty()) {
        const auto home = data / "Trash";
        std::error_code error;
        const auto status = fs::symlink_status(home, error);
        if (!error && fs::is_directory(status)) {
            add(TrashRoot{home, {}, true});
        }
    }

    const auto uid = geteuid();
    for (const auto& mount : read_mount_points(mounts.empty() ? mounts_location() : mounts)) {
        if (auto root = volume_trash(mount, uid)) {
            add(std::move(*root));
        }
    }
    return roots;
}

std::vector<CacheLocation> discover_cache_locations() {
    std::vector<CacheLocation> locations;
    std::set<std::pair<CacheBase, fs::path>> seen;
    const auto add = [&](CacheBase base, fs::path path) {
        if (path.empty()) {
            return;
        }
        auto key = std::pair{base, path.lexically_normal()};
        if (seen.insert(std::move(key)).second) {
            locations.push_back({base, std::move(path)});
        }
    };

    add(CacheBase::cache, xdg_home("XDG_CACHE_HOME", ".cache"));
    add(CacheBase::data, xdg_home("XDG_DATA_HOME", ".local/share"));
    add(CacheBase::config, xdg_home("XDG_CONFIG_HOME", ".config"));
    add(CacheBase::state, xdg_home("XDG_STATE_HOME", ".local/state"));
    // Flatpak is optional. Only list its root when it exists, so a machine
    // without Flatpak does not get a permanent "not found" row in the
    // overview.
    if (const auto* home = std::getenv("HOME"); home != nullptr && fs::path(home).is_absolute()) {
        const auto flatpak = fs::path(home) / ".var/app";
        std::error_code error;
        if (fs::is_directory(flatpak, error)) {
            add(CacheBase::flatpak, flatpak);
        }
    }
    return locations;
}

std::vector<DiskSource> discover_disk_sources(const PackageCommandRunner& run,
                                             std::optional<PackageBackend> backend) {
    std::vector<DiskSource> sources;
    const auto& rules = default_cleanup_rules();
    const auto has_rules = [&](CacheBase base) {
        return std::ranges::any_of(rules.files, [&](const auto& rule) { return rule.base == base; }) ||
               std::ranges::any_of(rules.directories, [&](const auto& rule) {
                   return rule.base == base;
               });
    };
    for (const auto& location : discover_cache_locations()) {
        const bool has_config_logs = location.base == CacheBase::config &&
            std::ranges::any_of(rules.logs, [&](const auto& rule) {
                const auto relative = rule.root.lexically_relative(location.path.lexically_normal());
                return rule.user_config && !relative.empty() && *relative.begin() != "..";
            });
        if (!has_rules(location.base) && !has_config_logs) {
            continue;
        }
        const bool mixed_root = location.base != CacheBase::cache;
        sources.push_back({DiskCategory::application_cache, location.path, {}, location.base,
                           std::string(cache_location_label(location.base)), mixed_root});
    }
    const auto package_backend = backend ? *backend : system_package_backend();
    const auto& manager = package_manager(package_backend);
    for (const auto& path : manager.cache_directories(run ? run : manager.runner()).paths) {
        DiskSource source{DiskCategory::package_cache, path};
        source.package_backend = package_backend;
        sources.push_back(std::move(source));
    }
    std::vector<fs::path> system_roots;
    for (const auto& entry : system_cache_whitelist()) {
        std::error_code error;
        const auto status = fs::symlink_status(entry.path, error);
        if (!error && fs::is_directory(status)) {
            system_roots.push_back(entry.path);
        }
    }
    if (!system_roots.empty()) {
        sources.push_back({DiskCategory::system_cache, "/var/cache", std::move(system_roots),
                           CacheBase::cache, std::string(tr("source.system_cache"))});
    }
    sources.push_back({DiskCategory::system_logs, "/var/log"});
    sources.push_back({DiskCategory::temporary_files, "/var/tmp"});
    if (const auto data = xdg_home("XDG_DATA_HOME", ".local/share"); !data.empty()) {
        std::vector<fs::path> roots;
        for (const auto& root : discover_trash_roots()) {
            roots.push_back(root.root);
        }
        if (roots.empty()) {
            roots.push_back(data / "Trash");
        }
        sources.push_back({DiskCategory::trash, roots.front(), std::move(roots)});
    }
    return sources;
}

DiskSourceUsage measure_disk_source(const DiskSource& source, std::stop_token stop) {
    if (stop.stop_requested()) {
        return {0, true, false};
    }
    if (source.category == DiskCategory::application_cache && source.cache_usage_only) {
        const auto plan = preview_user_cache(source.root, default_cleanup_rules(), source.cache_base);
        std::uint64_t bytes = 0;
        for (const auto& candidate : plan.candidates()) {
            bytes += candidate.estimated_bytes;
        }
        const bool missing = plan.candidates().empty() && plan.issues().size() == 1 &&
                             plan.issues().front().error == std::errc::no_such_file_or_directory &&
                             plan.issues().front().path == source.root;
        return {bytes, !plan.issues().empty(), missing};
    }

    std::uint64_t bytes = 0;
    bool partial = false;
    bool found = false;
    for (const auto& root : scan_roots(source)) {
        const auto result = scan_directory(root, {stop, {}});
        bytes += result.allocated_bytes;
        partial = partial || result.cancelled || !result.issues.empty();
        const bool missing = result.entries.empty() && result.issues.size() == 1 &&
                             result.issues.front().error == std::errc::no_such_file_or_directory &&
                             result.issues.front().path == root;
        found = found || !missing;
        if (result.cancelled || stop.stop_requested()) {
            break;
        }
    }
    return {bytes, partial, !found};
}

}  // namespace preen
