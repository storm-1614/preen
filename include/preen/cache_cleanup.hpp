#pragma once

#include "preen/scan.hpp"
#include "preen/cleanup_rules.hpp"

#include <cstddef>
#include <span>

namespace preen {

struct CleanupCandidate {
    std::filesystem::path relative_path;
    std::uint64_t estimated_bytes;
    std::string rule_label;
    // Directory candidates are cleaned as a tree. Everything below the
    // directory is removed except the top-level names in `keep`; an empty
    // `keep` removes the directory itself as well.
    bool directory = false;
    std::string required_file;
    std::vector<std::string> keep;
};

enum class CleanupState { removed, skipped, failed };

struct CleanupOutcome {
    std::filesystem::path relative_path;
    CleanupState state;
    std::error_code error;
};

using CleanupReport = std::vector<CleanupOutcome>;

struct CachePlanBuilder;

class FileCleanupPlan {
public:
    [[nodiscard]] const std::vector<CleanupCandidate>& candidates() const noexcept { return candidates_; }
    [[nodiscard]] const std::vector<ScanIssue>& issues() const noexcept { return issues_; }

private:
    struct Identity {
        std::uintmax_t device;
        std::uintmax_t inode;
        bool operator==(const Identity&) const = default;
    };

    struct Snapshot {
        Identity file;
        Identity parent;
        std::int64_t size;
        std::int64_t changed_seconds;
        std::int64_t changed_nanoseconds;
        bool directory = false;
        std::uint64_t tree_entries = 0;
        std::uint64_t tree_signature = 0;
    };

    std::filesystem::path root_;
    std::filesystem::path scope_;
    Identity root_identity_{};
    std::vector<CleanupCandidate> candidates_;
    std::vector<Snapshot> snapshots_;
    std::vector<ScanIssue> issues_;

    friend struct CachePlanBuilder;
    friend CleanupReport clean_user_cache(const FileCleanupPlan&, std::span<const std::size_t>);
};

using ThumbnailPlan = FileCleanupPlan;

[[nodiscard]] bool user_cache_path_supported(const std::filesystem::path& relative);
// A path is supported when a rule for `base` matches it. The cache-only
// overloads keep the original XDG_CACHE_HOME behaviour.
[[nodiscard]] bool user_cache_path_supported(const std::filesystem::path& relative,
                                             const CleanupRules& rules, CacheBase base);
// Build a plan that removes one existing directory tree. The directory must be
// absolute and owned by the current user; the plan stores a tree snapshot so
// execution can reject a directory that changed after the preview.
[[nodiscard]] FileCleanupPlan preview_directory_cleanup(const std::filesystem::path& directory,
                                                        const std::string& label);
[[nodiscard]] FileCleanupPlan preview_user_cache(const std::filesystem::path& cache_home);
[[nodiscard]] FileCleanupPlan preview_user_cache(const std::filesystem::path& cache_home,
                                                  const CleanupRules& rules);
[[nodiscard]] FileCleanupPlan preview_user_cache(const std::filesystem::path& cache_home,
                                                  const CleanupRules& rules, CacheBase base);
[[nodiscard]] bool user_cache_path_supported(const std::filesystem::path& relative,
                                              const CleanupRules& rules);
[[nodiscard]] ThumbnailPlan preview_thumbnails(const std::filesystem::path& cache_home);
[[nodiscard]] CleanupReport clean_user_cache(const FileCleanupPlan& plan, std::span<const std::size_t> selected);
// Remove every entry below `directory` while keeping the directory itself.
// Used by the privileged system-cache helper after it resolves a whitelist ID.
[[nodiscard]] bool clear_directory_contents(const std::filesystem::path& directory,
                                            std::error_code& error);
[[nodiscard]] CleanupReport clean_thumbnails(const ThumbnailPlan& plan, std::span<const std::size_t> selected);

}  // namespace preen
