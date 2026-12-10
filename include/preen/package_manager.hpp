#pragma once

#include "preen/installed_packages.hpp"

#include <optional>

namespace preen {

struct PackageScanOptions {
    std::filesystem::path mountinfo = "/proc/self/mountinfo";
    std::filesystem::path proc = "/proc";
    std::int64_t now = 0;
    std::filesystem::path database;
    std::function<void(std::size_t)> progress;
    std::stop_token stop;
};

class PackageManager {
public:
    virtual ~PackageManager() = default;

    [[nodiscard]] virtual PackageCommandRunner runner() const = 0;
    [[nodiscard]] virtual PackageCacheDirectories cache_directories(
        const PackageCommandRunner& run) const = 0;
    [[nodiscard]] virtual PackageCachePlan preview_cache(
        std::optional<PackageCachePolicy> policy, const PackageCommandRunner& run) const = 0;
    [[nodiscard]] virtual PackageCacheCleanupReport clean_cache(
        const PackageCachePlan& confirmed, const PackageCommandRunner& run) const = 0;
    [[nodiscard]] virtual InstalledSoftwareScan scan_installed(
        const PackageScanOptions& options, const PackageCommandRunner& run) const = 0;
    [[nodiscard]] virtual std::vector<std::string> removal_arguments(
        std::span<const std::string> names, bool simulate) const = 0;
};

[[nodiscard]] PackageBackend system_package_backend();
[[nodiscard]] const PackageManager& package_manager(PackageBackend backend);

}  // namespace preen
