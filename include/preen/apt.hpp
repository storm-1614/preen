#pragma once

#include "preen/installed_packages.hpp"

namespace preen {

inline constexpr auto kAptArchives = "/var/cache/apt/archives";

[[nodiscard]] bool apt_available();
[[nodiscard]] CommandOutput run_apt_command(std::span<const std::string> arguments, bool interactive);

[[nodiscard]] PackageCachePlan preview_apt_cache(
    const std::filesystem::path& root = kAptArchives);
[[nodiscard]] PackageCacheCleanupReport clean_apt_cache(
    const PackageCachePlan& confirmed, const PackageCommandRunner& run = run_apt_command);

[[nodiscard]] InstalledSoftwareScan scan_apt_software(
    const std::filesystem::path& mountinfo = "/proc/self/mountinfo",
    std::int64_t now = 0, const PacmanRunner& run = run_apt_command,
    const std::function<void(std::size_t)>& progress = {}, std::stop_token stop = {},
    const std::filesystem::path& proc = "/proc",
    const std::filesystem::path& info = "/var/lib/dpkg/info");

}  // namespace preen
