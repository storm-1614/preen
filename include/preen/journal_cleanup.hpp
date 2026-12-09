#pragma once

#include "preen/command.hpp"

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace preen {

using JournalRunner =
    std::function<CommandOutput(std::span<const std::string> arguments, bool interactive)>;

struct JournalPolicy {
    unsigned days = 30;
    bool operator==(const JournalPolicy&) const = default;
};

struct JournalFile {
    std::filesystem::path path;
    std::uint64_t bytes = 0;
    std::time_t modified_at = 0;
};

struct JournalPlan {
    JournalPolicy policy;
    std::uint64_t usage_bytes = 0;
    // Archived journal files older than the retention cutoff. journalctl does
    // not expose a dry-run mode, so this is the preview shown before vacuuming.
    std::vector<JournalFile> files;
    // Sum of the previewed files.
    std::uint64_t estimated_bytes = 0;
    std::string error;
};

enum class JournalCleanupState { completed, nothing_to_do, failed };

struct JournalCleanupReport {
    JournalCleanupState state = JournalCleanupState::failed;
    std::uint64_t before_bytes = 0;
    std::uint64_t after_bytes = 0;
    std::string error;
};

[[nodiscard]] CommandOutput run_journal_command(std::span<const std::string> arguments,
                                                bool interactive);
[[nodiscard]] JournalPlan preview_journal(const std::filesystem::path& journal_root,
                                          JournalPolicy policy = {},
                                          const JournalRunner& run = run_journal_command);
[[nodiscard]] JournalCleanupReport clean_journal(const JournalPlan& confirmed,
                                                 const JournalRunner& run = run_journal_command);

}  // namespace preen
