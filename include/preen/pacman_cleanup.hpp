#pragma once

#include "preen/command.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace preen {

using PacmanRunner = std::function<CommandOutput(std::span<const std::string> arguments, bool interactive)>;

struct PacmanDirectories {
    std::vector<std::filesystem::path> paths;
    std::string error;
};

[[nodiscard]] unsigned configured_pacman_keep();

struct PacmanPolicy {
    unsigned keep = configured_pacman_keep();
    std::vector<std::string> packages;
    bool operator==(const PacmanPolicy&) const = default;
};

struct PacmanCandidate {
    std::filesystem::path path;
    std::uint64_t estimated_bytes;
    std::uintmax_t device;
    std::uintmax_t inode;
    std::int64_t changed_seconds;
    std::int64_t changed_nanoseconds;
    std::string package;
    bool operator==(const PacmanCandidate&) const = default;
};

struct PacmanPlan {
    PacmanPolicy policy;
    PacmanDirectories directories;
    std::vector<PacmanCandidate> candidates;
    std::string error;
};

enum class PacmanCleanupState { changed, nothing_to_do, completed, failed };

struct PacmanCleanupReport {
    PacmanCleanupState state;
    PacmanPlan refreshed;
    std::size_t missing_after = 0;
    std::string error;
};

[[nodiscard]] bool valid_package_name(std::string_view name);
[[nodiscard]] CommandOutput run_pacman_command(std::span<const std::string> arguments, bool interactive);
[[nodiscard]] PacmanDirectories pacman_directories(const PacmanRunner& run = run_pacman_command);
[[nodiscard]] PacmanPlan preview_pacman(const PacmanRunner& run = run_pacman_command);
[[nodiscard]] PacmanPlan preview_pacman(PacmanPolicy policy, const PacmanRunner& run = run_pacman_command);
[[nodiscard]] PacmanCleanupReport clean_pacman(const PacmanPlan& confirmed,
                                               const PacmanRunner& run = run_pacman_command);

}  // namespace preen
