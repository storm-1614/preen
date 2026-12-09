#pragma once

#include "preen/scan.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <system_error>
#include <vector>

namespace preen {

struct LargeFile {
    // Path under the scan root. relative_path is suitable for display and
    // filtering; path is the same path joined with the root as given.
    std::filesystem::path path;
    std::filesystem::path relative_path;
    std::uint64_t allocated_bytes = 0;
    // Identity captured during the scan, used to recheck a file before
    // deletion.
    std::uintmax_t device = 0;
    std::uintmax_t inode = 0;
    std::int64_t size = 0;
    std::int64_t modified_seconds = 0;
    std::int64_t modified_nanoseconds = 0;
};

struct LargeFileFilter {
    // Files smaller than this are not listed. The default is 64 MiB.
    std::uint64_t min_bytes = 64ULL * 1024 * 1024;
    // 0 means no limit. The largest matches are retained.
    std::size_t max_results = 200;
    // Shell globs matched against the root-relative path and the file name.
    // When include_globs is nonempty, at least one pattern must match.
    std::vector<std::string> include_globs;
    // Any matching exclude pattern removes the file.
    std::vector<std::string> exclude_globs;
};

struct LargeFileOptions {
    LargeFileFilter filter;
    std::stop_token stop;
    std::function<void(std::uint64_t)> on_progress;
};

struct LargeFileResult {
    std::vector<LargeFile> files;  // Sorted by allocated_bytes descending.
    std::vector<ScanIssue> issues;
    std::uint64_t visited = 0;
    std::uint64_t matched_files = 0;
    bool cancelled = false;
    // Set when the result came from the persistent index rather than a fresh
    // filesystem scan.
    bool from_index = false;
    std::int64_t indexed_at = 0;
    std::uint64_t indexed_files = 0;
};

// Files below this size are not stored in the persistent index. The UI
// threshold can still be raised or lowered without rescanning.
inline constexpr std::uint64_t large_file_index_floor = 16ULL * 1024 * 1024;

// Recursively finds regular files at or above the configured threshold. The
// scan never follows symbolic links and stays on the root device.
[[nodiscard]] LargeFileResult find_large_files(const std::filesystem::path& root,
                                               const LargeFileOptions& options = {});

// Applies a filter to an existing result without touching the filesystem.
[[nodiscard]] LargeFileResult filter_large_files(const LargeFileResult& source,
                                                 const LargeFileFilter& filter);

struct LargeFileIndexChanges {
    std::size_t added = 0;
    std::size_t updated = 0;
    std::size_t removed = 0;
};

// SQLite-backed index for the large-file finder. Saving replaces the complete
// index for one root; load applies the requested threshold and glob filters.
class LargeFileIndex {
public:
    explicit LargeFileIndex(std::filesystem::path database = {});
    [[nodiscard]] const std::filesystem::path& database() const noexcept { return database_; }
    [[nodiscard]] std::optional<LargeFileResult> load(const std::filesystem::path& root,
                                                      const LargeFileFilter& filter) const;
    [[nodiscard]] bool save(const std::filesystem::path& root, const LargeFileResult& result,
                            std::error_code& error) const;
    // Delta applied by the most recent save.
    [[nodiscard]] const LargeFileIndexChanges& last_changes() const noexcept {
        return last_changes_;
    }
    // Removes entries that were moved to the trash without rescanning.
    [[nodiscard]] bool remove(const std::filesystem::path& root,
                              std::span<const std::filesystem::path> relative_paths,
                              std::error_code& error) const;

private:
    struct CachedIndex {
        std::filesystem::path root;
        std::vector<LargeFile> files;
        std::int64_t indexed_at = 0;
        std::uint64_t visited = 0;
        std::uint64_t indexed_files = 0;
        bool loaded = false;
    };

    std::filesystem::path database_;
    mutable CachedIndex cache_;
    mutable LargeFileIndexChanges last_changes_;
};

// Process-wide index cache. The UI keeps one instance until the program exits;
// the SQLite file remains the durable store.
[[nodiscard]] LargeFileIndex& shared_large_file_index();

enum class LargeFileTrashState { moved, skipped, failed };

struct LargeFileTrashOutcome {
    std::filesystem::path path;
    LargeFileTrashState state;
    std::error_code error;
    std::filesystem::path trashed_path;
};

struct LargeFileTrashResult {
    std::vector<LargeFileTrashOutcome> outcomes;
    // Allocated bytes now held by the trash, not space freed from disk.
    std::uint64_t moved_bytes = 0;
};

// Moves regular files into the FreeDesktop trash using renameat2(RENAME_NOREPLACE)
// and a matching .trashinfo file. The default trash root is
// $XDG_DATA_HOME/Trash (or ~/.local/share/Trash). Cross-device moves fail with
// EXDEV rather than copying huge files.
[[nodiscard]] LargeFileTrashResult trash_large_files(
    const std::filesystem::path& root, std::span<const LargeFile> files,
    const std::filesystem::path& trash_root = {});

}  // namespace preen
