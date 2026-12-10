#pragma once

#include "preen/command.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace preen {

enum class PackageBackend { pacman, apt };

using PackageCommandRunner = std::function<CommandOutput(std::span<const std::string> arguments, bool interactive)>;

struct PackageCacheDirectories {
    std::vector<std::filesystem::path> paths;
    std::string error;
};

struct PackageCachePolicy {
    unsigned keep = 0;
    std::vector<std::string> packages;
    bool operator==(const PackageCachePolicy&) const = default;
};

struct PackageCacheFile {
    std::filesystem::path path;
    std::uint64_t estimated_bytes;
    std::uintmax_t device;
    std::uintmax_t inode;
    std::int64_t changed_seconds;
    std::int64_t changed_nanoseconds;
    std::string package;
    bool operator==(const PackageCacheFile&) const = default;
};

struct PackageCachePlan {
    PackageCachePolicy policy;
    PackageCacheDirectories directories;
    std::vector<PackageCacheFile> candidates;
    std::string error;
    bool partial_unreadable = false;
    PackageBackend backend = PackageBackend::pacman;

    [[nodiscard]] std::uint64_t estimated_bytes() const {
        std::uint64_t bytes = 0;
        for (const auto& file : candidates) {
            bytes += std::min(file.estimated_bytes, std::numeric_limits<std::uint64_t>::max() - bytes);
        }
        return bytes;
    }
};

enum class PackageCacheCleanupState { changed, nothing_to_do, completed, failed };

struct PackageCacheCleanupReport {
    PackageCacheCleanupState state;
    PackageCachePlan refreshed;
    std::size_t missing_after = 0;
    std::string error;
};

}  // namespace preen
