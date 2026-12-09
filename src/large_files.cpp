#include "preen/large_files.hpp"
#include "linux_directory.hpp"

#include <algorithm>
#include <cerrno>
#include <fnmatch.h>
#include <limits>
#include <queue>
#include <string>
#include <utility>
#include <vector>

namespace preen {
namespace {

namespace fs = std::filesystem;
using detail::Directory;

struct SmallestFirst {
    bool operator()(const LargeFile& left, const LargeFile& right) const {
        if (left.allocated_bytes != right.allocated_bytes) {
            return left.allocated_bytes > right.allocated_bytes;
        }
        return left.relative_path < right.relative_path;
    }
};

bool matches_any(const std::vector<std::string>& patterns, const std::string& relative,
                 const std::string& filename) {
    return std::ranges::any_of(patterns, [&](const std::string& pattern) {
        if (pattern.empty()) {
            return false;
        }
        return fnmatch(pattern.c_str(), relative.c_str(), 0) == 0 ||
               fnmatch(pattern.c_str(), filename.c_str(), 0) == 0;
    });
}

bool accepted(const LargeFileFilter& filter, const fs::path& relative) {
    if (!filter.include_globs.empty() &&
        !matches_any(filter.include_globs, relative.generic_string(), relative.filename().native())) {
        return false;
    }
    return !matches_any(filter.exclude_globs, relative.generic_string(), relative.filename().native());
}

class Finder {
public:
    Finder(fs::path root, const LargeFileOptions& options, dev_t device)
        : root_(std::move(root)), options_(options), device_(device) {}

    LargeFileResult run() {
        const auto directory = detail::open_root(root_, result_.issues);
        if (!directory) {
            result_.cancelled = options_.stop.stop_requested();
            return std::move(result_);
        }
        struct stat status {};
        if (fstat(dirfd(directory.get()), &status) == -1) {
            detail::report(result_.issues, root_, errno);
            return std::move(result_);
        }
        device_ = status.st_dev;
        scan_directory(dirfd(directory.get()), root_, {});
        result_.cancelled = options_.stop.stop_requested();
        finish();
        return std::move(result_);
    }

private:
    void progress() {
        ++result_.visited;
        if (options_.on_progress) {
            options_.on_progress(result_.visited);
        }
    }

    void consider(const fs::path& path, const fs::path& relative, const struct stat& status) {
        const auto bytes = detail::allocated_bytes(status);
        if (bytes < options_.filter.min_bytes || !accepted(options_.filter, relative)) {
            return;
        }
        ++result_.matched_files;
        LargeFile file{path, relative, bytes};
        const auto limit = options_.filter.max_results == 0
                               ? std::numeric_limits<std::size_t>::max()
                               : options_.filter.max_results;
        if (heap_.size() < limit) {
            heap_.push(std::move(file));
        } else if (limit != 0 && SmallestFirst{}(file, heap_.top())) {
            // The candidate is larger than the smallest retained result.
            heap_.pop();
            heap_.push(std::move(file));
        }
    }

    void scan_directory(int fd, const fs::path& path, const fs::path& relative) {
        // Open a fresh description: the directory offset of fd may already be
        // in use by an outer readdir pass.
        const int listing_fd = openat(fd, ".", detail::directory_flags);
        if (listing_fd == -1) {
            detail::report(result_.issues, path, errno);
            return;
        }
        DIR* stream = fdopendir(listing_fd);
        if (stream == nullptr) {
            const int error = errno;
            close(listing_fd);
            detail::report(result_.issues, path, error);
            return;
        }
        Directory listing(stream);
        auto names = detail::read_names(listing.get(), path, result_.issues, options_.stop);
        std::sort(names.begin(), names.end());

        for (const auto& name : names) {
            if (options_.stop.stop_requested()) {
                return;
            }
            progress();
            struct stat status {};
            if (fstatat(fd, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
                detail::report(result_.issues, path / name, errno);
                continue;
            }
            if (status.st_dev != device_) {
                continue;
            }
            const auto child = relative / name;
            if (S_ISDIR(status.st_mode)) {
                const auto directory = detail::open_directory(fd, name, path / name, result_.issues);
                if (!directory) {
                    continue;
                }
                scan_directory(dirfd(directory.get()), path / name, child);
            } else if (S_ISREG(status.st_mode)) {
                consider(path / name, child, status);
            }
        }
    }

    void finish() {
        result_.files.reserve(heap_.size());
        while (!heap_.empty()) {
            result_.files.push_back(heap_.top());
            heap_.pop();
        }
        std::ranges::sort(result_.files, [](const LargeFile& left, const LargeFile& right) {
            if (left.allocated_bytes != right.allocated_bytes) {
                return left.allocated_bytes > right.allocated_bytes;
            }
            return left.relative_path < right.relative_path;
        });
    }

    fs::path root_;
    const LargeFileOptions& options_;
    dev_t device_;
    LargeFileResult result_;
    std::priority_queue<LargeFile, std::vector<LargeFile>, SmallestFirst> heap_;
};

}  // namespace

LargeFileResult find_large_files(const fs::path& root, const LargeFileOptions& options) {
    LargeFileResult result;
    if (options.stop.stop_requested()) {
        result.cancelled = true;
        return result;
    }
    Finder finder(root, options, 0);
    return finder.run();
}

}  // namespace preen
