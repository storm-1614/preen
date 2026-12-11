#pragma once

#include <filesystem>
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace preen {

using DirectoryPattern = std::vector<std::regex>;

// Where a cache rule's relative root starts. Application caches are not
// limited to XDG_CACHE_HOME: Chromium-family and Electron apps often keep
// regenerable data under XDG_CONFIG_HOME, package managers under
// XDG_DATA_HOME, and Flatpak apps below ~/.var/app.
enum class CacheBase { cache, data, config, state, flatpak };

struct CacheFileRule {
    std::string id;
    std::string label;
    CacheBase base = CacheBase::cache;
    std::filesystem::path root;
    std::vector<DirectoryPattern> directories;
    std::regex file_pattern;
    std::string required_file;
    std::string companion_suffix;
};

// A rule whose candidates are directories rather than individual files.
// Cleaning a candidate removes everything below it except the top-level
// names listed in `keep`. An empty `keep` removes the directory itself.
struct CacheDirectoryRule {
    std::string id;
    std::string label;
    CacheBase base = CacheBase::cache;
    std::filesystem::path root;
    std::vector<DirectoryPattern> directories;
    std::string required_file;
    std::vector<std::string> keep;
};

// A rule for line-oriented log files. The timestamp expression is searched in
// each line and must contain exactly one capture group; that capture is parsed
// with `timestamp_format`. Only a prefix of the file is ever removed, so the
// file keeps its inode, permissions, and any leading non-timestamp header.
struct LogFileRule {
    static constexpr unsigned max_retention_days = 3650;

    std::string id;
    std::string label;
    std::filesystem::path root;
    std::vector<std::regex> files;
    std::regex timestamp;
    std::string timestamp_format;
    bool yearless = false;
    bool has_zone = false;
    bool user_config = false;
    std::optional<unsigned> retention_days;
    bool clipse_orphan_images = false;
};

struct CleanupRules {
    std::vector<CacheFileRule> files;
    std::vector<CacheDirectoryRule> directories;
    std::vector<LogFileRule> logs;
    unsigned pacman_keep;
};

// Restrict the default rule snapshot to the listed rule IDs. An empty list
// keeps every rule. Call before the first default_cleanup_rules() lookup.
void set_enabled_rule_ids(std::vector<std::string> ids);

[[nodiscard]] CleanupRules load_cleanup_rules(const std::filesystem::path& directory);
[[nodiscard]] const CleanupRules& default_cleanup_rules();
[[nodiscard]] std::filesystem::path default_rules_directory();

}  // namespace preen
