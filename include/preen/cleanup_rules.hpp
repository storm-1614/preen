#pragma once

#include <filesystem>
#include <regex>
#include <string>
#include <vector>

namespace preen {

using DirectoryPattern = std::vector<std::regex>;

struct CacheFileRule {
    std::string id;
    std::string label;
    std::filesystem::path root;
    std::vector<DirectoryPattern> directories;
    std::regex file_pattern;
    std::string required_file;
    std::string companion_suffix;
};

struct CleanupRules {
    std::vector<CacheFileRule> files;
    unsigned pacman_keep;
};

[[nodiscard]] CleanupRules load_cleanup_rules(const std::filesystem::path& directory);
[[nodiscard]] const CleanupRules& default_cleanup_rules();

}  // namespace preen
