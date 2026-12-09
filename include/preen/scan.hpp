#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <system_error>
#include <vector>

namespace preen {

struct EntryUsage {
    std::filesystem::path name;
    std::uint64_t allocated_bytes = 0;
};

struct ScanIssue {
    std::filesystem::path path;
    std::error_code error;
};

struct ScanResult {
    std::uint64_t allocated_bytes = 0;
    std::vector<EntryUsage> entries;
    std::vector<ScanIssue> issues;
    bool cancelled = false;
};

struct ScanOptions {
    std::stop_token stop;
    std::function<void(std::uint64_t)> on_progress;
};

[[nodiscard]] ScanResult scan_directory(const std::filesystem::path& root);
[[nodiscard]] ScanResult scan_directory(const std::filesystem::path& root, const ScanOptions& options);

}  // namespace preen
