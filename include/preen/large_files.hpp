#pragma once

#include "preen/scan.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

namespace preen {

struct LargeFile {
    // Path under the scan root. relative_path is suitable for display and
    // filtering; path is the same path joined with the root as given.
    std::filesystem::path path;
    std::filesystem::path relative_path;
    std::uint64_t allocated_bytes = 0;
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
};

// Recursively finds regular files at or above the configured threshold. The
// scan never follows symbolic links and stays on the root device.
[[nodiscard]] LargeFileResult find_large_files(const std::filesystem::path& root,
                                               const LargeFileOptions& options = {});

}  // namespace preen
