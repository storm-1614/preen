#pragma once

#include "preen/cache_cleanup.hpp"
#include "preen/cleanup_rules.hpp"
#include "preen/command.hpp"

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace preen {

using LogRunner = std::function<CommandOutput(std::span<const std::string> arguments,
                                              bool interactive)>;

struct LogPolicy {
    unsigned days = 30;
    std::filesystem::path config_folder = {};
    bool operator==(const LogPolicy&) const = default;
};

// One rule-matched file. `reclaimable_bytes` is the size of the old prefix
// that a cleanup would remove; `error` is set when the file could not be
// inspected or is not a safe regular file.
struct LogFile {
    LogFileRule rule;
    std::filesystem::path path;
    std::uint64_t bytes = 0;
    std::uint64_t reclaimable_bytes = 0;
    std::time_t modified_at = 0;
    std::string error;
};

struct ClipseImagePlan {
    FileCleanupPlan files;
    std::vector<std::size_t> eligible;
    std::uint64_t bytes = 0;
    unsigned retention_days = 0;
    std::string error;
};

struct LogPlan {
    LogPolicy policy;
    std::vector<LogFile> files;
    std::uint64_t total_bytes = 0;
    std::uint64_t estimated_bytes = 0;
    std::string error;
    bool adjustable_retention = true;
    std::optional<ClipseImagePlan> clipse_images;

    [[nodiscard]] std::size_t image_count() const noexcept {
        return clipse_images ? clipse_images->eligible.size() : 0;
    }
};

struct LogTruncateResult {
    bool changed = false;
    std::uint64_t before_bytes = 0;
    std::uint64_t after_bytes = 0;
    std::uint64_t removed_bytes = 0;
    std::string error;
};

enum class LogCleanupState { completed, nothing_to_do, failed };

struct LogCleanupReport {
    LogCleanupState state = LogCleanupState::failed;
    std::uint64_t before_bytes = 0;
    std::uint64_t after_bytes = 0;
    std::uint64_t removed_bytes = 0;
    std::size_t truncated_files = 0;
    std::size_t removed_images = 0;
    std::size_t skipped_files = 0;
    std::string error;
};

// Previews system logs, or only the rules rooted in policy.config_folder when set.
[[nodiscard]] bool has_config_log_rules(const std::filesystem::path& folder);
[[nodiscard]] LogPlan preview_logs(LogPolicy policy, std::time_t now = std::time(nullptr));
[[nodiscard]] LogPlan preview_logs(const CleanupRules& rules, LogPolicy policy,
                                   std::time_t now = std::time(nullptr));

// Re-opens a rule-matched file without following symlinks, verifies the
// timestamp boundary again, and removes the old prefix in place. The file's
// inode, owner, mode, and leading non-timestamp header are preserved.
[[nodiscard]] LogTruncateResult truncate_log_file(const std::filesystem::path& path,
                                                  const LogFileRule& rule, unsigned days,
                                                  std::time_t now = std::time(nullptr));

// Executes a confirmed plan. Writable files are truncated in-process; only
// system log rules can use the narrow privileged helper through `run`.
[[nodiscard]] LogCleanupReport clean_logs(const LogPlan& confirmed,
                                          const LogRunner& run = {},
                                          std::time_t now = std::time(nullptr));

[[nodiscard]] CommandOutput run_log_command(std::span<const std::string> arguments,
                                            bool interactive);
[[nodiscard]] std::filesystem::path log_helper_path();
[[nodiscard]] std::vector<std::string> log_helper_arguments(const LogFile& file, unsigned days);

// Checks that `path` is a regular, single-link file below `rule.root`, that
// the relative path matches one of the rule's file expressions, and that no
// symlinked parent escapes the root. Used by both discovery and the helper.
[[nodiscard]] bool log_file_matches_rule(const LogFileRule& rule,
                                         const std::filesystem::path& path,
                                         std::string& error);

}  // namespace preen
