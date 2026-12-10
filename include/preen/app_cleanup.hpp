#pragma once

#include "preen/cache_cleanup.hpp"
#include "preen/large_files.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace preen {

// Categories of application-owned data. Chat history and chat media are
// irreversible to remove; cache and logs are rebuilt by the application.
enum class AppDataKind { chat_history, chat_media, cache, logs, other };

// One loaded rule target, before paths are expanded. `paths` are home-relative
// patterns such as "~/.config/QQ/nt_qq_*/nt_db".
struct AppRuleTarget {
    AppDataKind kind = AppDataKind::other;
    std::string label;
    std::vector<std::string> paths;
};

// One application rule file from rules/apps/*.toml.
struct AppRule {
    std::string id;
    std::string name;
    std::vector<std::string> processes;
    std::vector<AppRuleTarget> targets;
};

// A discovered, measured cleanup target. Directories are absolute canonical
// paths and `plans` contain one single-directory cleanup snapshot per path.
struct AppDataTarget {
    std::string app_id;
    std::string app_name;
    std::string label;
    AppDataKind kind = AppDataKind::other;
    std::vector<std::filesystem::path> directories;
    std::vector<FileCleanupPlan> plans;
    std::uint64_t estimated_bytes = 0;
    std::size_t issues = 0;
    std::vector<std::string> processes;
    bool running = false;
};

// Load every *.toml file directly inside `directory` (normally rules/apps).
// A missing directory yields no rules. Invalid files throw std::runtime_error.
[[nodiscard]] std::vector<AppRule> load_app_rules(const std::filesystem::path& directory);
[[nodiscard]] const std::vector<AppRule>& default_app_rules();

// Resolve rule paths under `home`, skip missing and unsafe locations, measure
// each directory, and snapshot cleanup plans. `progress(done, total)` is called
// from the scanning thread. An empty `home` reads HOME.
[[nodiscard]] std::vector<AppDataTarget> scan_app_data(
    const std::vector<AppRule>& rules, const std::filesystem::path& home,
    std::stop_token stop = {},
    const std::function<void(std::size_t, std::size_t)>& progress = {});

// True when any process name in `processes` is currently running.
[[nodiscard]] bool app_is_running(const std::vector<std::string>& processes);

// Remove every directory in the target. Returns a merged per-directory report.
// If the application is running, nothing is deleted and every directory is
// reported as skipped with EBUSY.
[[nodiscard]] CleanupReport clean_app_data(const AppDataTarget& target);

[[nodiscard]] std::string_view app_data_kind_id(AppDataKind kind);
[[nodiscard]] bool parse_app_data_kind(std::string_view id, AppDataKind& kind);

// Four age buckets used by the per-application file browser. The boundaries
// are 7 days, 30 days, and 182 days (half a year).
enum class AppTimeBucket { within_7_days, within_1_month, within_6_months, older };

[[nodiscard]] AppTimeBucket app_time_bucket(std::int64_t modified, std::int64_t now);
[[nodiscard]] std::string_view app_time_bucket_id(AppTimeBucket bucket);

// Database, journal and session files are never selected individually: a
// partial delete can corrupt the application's state. They remain visible in
// the file browser so their age can be inspected.
[[nodiscard]] bool app_file_protected(const std::filesystem::path& path);

struct AppFile {
    std::filesystem::path path;
    // Path relative to the scan root (one of the target directories).
    std::filesystem::path relative_path;
    std::filesystem::path scan_root;
    std::uint64_t allocated_bytes = 0;
    std::int64_t size = 0;
    std::int64_t modified = 0;
    std::int64_t modified_nanoseconds = 0;
    std::uintmax_t device = 0;
    std::uintmax_t inode = 0;
    bool protected_file = false;
};

struct AppFileListing {
    std::vector<AppFile> files;
    std::vector<ScanIssue> issues;
    std::uint64_t visited = 0;
    bool cancelled = false;
};

// Recursively list regular files below every directory of `target`, without
// following symbolic links or crossing devices. Results are sorted newest
// first. This is read-only.
[[nodiscard]] AppFileListing list_app_files(
    const AppDataTarget& target, std::stop_token stop = {},
    const std::function<void(std::uint64_t)>& progress = {});

// Move selected non-protected files to the FreeDesktop trash. A per-volume
// trash is used when one is available; otherwise the home trash is tried and
// cross-device moves fail rather than copying. Protected files are skipped.
// When any name in `processes` is running, every file is reported as skipped
// with EBUSY and nothing is moved.
[[nodiscard]] LargeFileTrashResult trash_app_files(
    std::span<const AppFile> files, std::span<const std::string> processes = {});

}  // namespace preen
