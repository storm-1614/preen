#pragma once

#include "preen/package_cache.hpp"

#include <utility>

namespace preen {

using PacmanRunner = PackageCommandRunner;
using PacmanDirectories = PackageCacheDirectories;
using PacmanCandidate = PackageCacheFile;
using PacmanPlan = PackageCachePlan;
using PacmanCleanupState = PackageCacheCleanupState;
using PacmanCleanupReport = PackageCacheCleanupReport;

[[nodiscard]] unsigned configured_pacman_keep();

struct PacmanPolicy : PackageCachePolicy {
    PacmanPolicy(unsigned keep = configured_pacman_keep(), std::vector<std::string> packages = {})
        : PackageCachePolicy{keep, std::move(packages)} {}
};

[[nodiscard]] bool valid_package_name(std::string_view name);
[[nodiscard]] CommandOutput run_pacman_command(std::span<const std::string> arguments, bool interactive);
[[nodiscard]] PacmanDirectories pacman_directories(const PacmanRunner& run = run_pacman_command);
[[nodiscard]] PacmanPlan preview_pacman(const PacmanRunner& run = run_pacman_command);
[[nodiscard]] PacmanPlan preview_pacman(PacmanPolicy policy, const PacmanRunner& run = run_pacman_command);
[[nodiscard]] PacmanCleanupReport clean_pacman(const PacmanPlan& confirmed,
                                               const PacmanRunner& run = run_pacman_command);

}  // namespace preen
