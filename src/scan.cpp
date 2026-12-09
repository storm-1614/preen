#include "preen/scan.hpp"
#include "linux_directory.hpp"

#include <algorithm>
#include <set>
#include <string>
#include <utility>

namespace preen {
namespace {

namespace fs = std::filesystem;
using detail::allocated_bytes;
using detail::open_directory;
using detail::open_root;
using detail::read_names;
using detail::report;

struct Scanner {
    dev_t device;
    ScanResult& result;
    const ScanOptions& options;
    std::uint64_t visited = 0;
    std::set<std::pair<dev_t, ino_t>> counted_hardlinks;

    void visit() {
        ++visited;
        if (options.on_progress) {
            options.on_progress(visited);
        }
    }

    std::uint64_t scan_entry(int parent_fd, const std::string& name, const fs::path& path) {
        struct stat status {};
        visit();
        if (fstatat(parent_fd, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
            report(result.issues, path, errno);
            return 0;
        }
        if (status.st_dev != device) {
            return 0;
        }
        if (S_ISDIR(status.st_mode)) {
            return scan_subdirectory(parent_fd, name, path, allocated_bytes(status));
        }
        if (status.st_nlink > 1 && !counted_hardlinks.emplace(status.st_dev, status.st_ino).second) {
            return 0;
        }
        return allocated_bytes(status);
    }

    std::uint64_t scan_subdirectory(int parent_fd, const std::string& name, const fs::path& path,
                                    std::uint64_t observed_bytes) {
        const auto directory = open_directory(parent_fd, name, path, result.issues);
        if (!directory) {
            return observed_bytes;
        }
        const int fd = dirfd(directory.get());
        struct stat status {};
        if (fstat(fd, &status) == -1) {
            report(result.issues, path, errno);
            return 0;
        }
        if (status.st_dev != device) {
            return 0;
        }

        auto total = allocated_bytes(status);
        for (const auto& child : read_names(directory.get(), path, result.issues, options.stop)) {
            if (options.stop.stop_requested()) {
                break;
            }
            total += scan_entry(fd, child, path / child);
        }
        return total;
    }
};

}  // namespace

ScanResult scan_directory(const fs::path& root, const ScanOptions& options) {
    ScanResult result;
    if (options.stop.stop_requested()) {
        result.cancelled = true;
        return result;
    }
    const auto directory = open_root(root, result.issues);
    if (!directory) {
        return result;
    }

    const int fd = dirfd(directory.get());
    struct stat status {};
    if (fstat(fd, &status) == -1) {
        report(result.issues, root, errno);
        return result;
    }

    result.allocated_bytes = allocated_bytes(status);
    Scanner scanner{status.st_dev, result, options, 0, {}};
    auto names = read_names(directory.get(), root, result.issues, options.stop);
    // Attribute a shared allocation to the same top-level entry on repeat scans.
    if (!options.stop.stop_requested()) {
        std::sort(names.begin(), names.end());
    }
    for (const auto& name : names) {
        if (options.stop.stop_requested()) {
            break;
        }
        const auto bytes = scanner.scan_entry(fd, name, root / name);
        result.entries.push_back({name, bytes});
        result.allocated_bytes += bytes;
    }
    result.cancelled = options.stop.stop_requested();
    return result;
}

ScanResult scan_directory(const fs::path& root) {
    return scan_directory(root, {});
}

}  // namespace preen
