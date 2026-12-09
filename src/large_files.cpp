#include "preen/large_files.hpp"
#include "linux_directory.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <ctime>
#include <cstdlib>
#include <fnmatch.h>
#include <linux/fs.h>
#include <limits>
#include <optional>
#include <queue>
#include <string>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>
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
        file.device = status.st_dev;
        file.inode = status.st_ino;
        file.size = status.st_size;
        file.modified_seconds = status.st_mtim.tv_sec;
        file.modified_nanoseconds = status.st_mtim.tv_nsec;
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

namespace {

std::error_code error_code_from(int code) {
    return {code, std::generic_category()};
}

bool changed(const std::error_code& error) {
    return error == std::errc::no_such_file_or_directory ||
           error == std::errc::not_a_directory ||
           error == std::errc::too_many_symbolic_link_levels ||
           error == std::errc::cross_device_link || error == error_code_from(ESTALE);
}

struct TrashDirectories {
    Directory root;
    Directory files;
    Directory info;
    dev_t device = 0;
};

fs::path default_trash_root(std::error_code& error) {
    if (const auto* value = std::getenv("XDG_DATA_HOME"); value != nullptr) {
        const fs::path path(value);
        if (path.is_absolute()) {
            return path / "Trash";
        }
    }
    if (const auto* home = std::getenv("HOME"); home != nullptr) {
        const fs::path path(home);
        if (path.is_absolute()) {
            return path / ".local/share/Trash";
        }
    }
    error = error_code_from(EINVAL);
    return {};
}

bool open_or_create_trash(const fs::path& path, TrashDirectories& directories,
                          std::error_code& error) {
    if (!path.is_absolute() ||
        std::ranges::any_of(path, [](const auto& component) {
            return component.empty() || component == "..";
        })) {
        error = error_code_from(EINVAL);
        return false;
    }

    std::error_code files_error;
    fs::create_directories(path / "files", files_error);
    if (files_error) {
        error = files_error;
        return false;
    }
    std::error_code info_error;
    fs::create_directories(path / "info", info_error);
    if (info_error) {
        error = info_error;
        return false;
    }

    std::vector<ScanIssue> issues;
    directories.root = detail::open_root(path, issues);
    if (!directories.root) {
        error = issues.empty() ? error_code_from(EINVAL) : issues.front().error;
        return false;
    }
    directories.files = detail::open_confined_directory(dirfd(directories.root.get()), "files", error);
    if (!directories.files) {
        return false;
    }
    directories.info = detail::open_confined_directory(dirfd(directories.root.get()), "info", error);
    if (!directories.info) {
        return false;
    }
    struct stat status {};
    if (fstat(dirfd(directories.root.get()), &status) == -1) {
        error = error_code_from(errno);
        return false;
    }
    directories.device = status.st_dev;
    if (status.st_uid != geteuid()) {
        error = error_code_from(EACCES);
        return false;
    }
    return true;
}

std::string encode_trash_path(const std::string& text) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(text.size());
    for (const unsigned char byte : text) {
        const bool plain = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
                           (byte >= '0' && byte <= '9') || byte == '/' || byte == '-' ||
                           byte == '_' || byte == '.' || byte == '~';
        if (plain) {
            encoded.push_back(static_cast<char>(byte));
        } else {
            encoded.push_back('%');
            encoded.push_back(hex[byte >> 4]);
            encoded.push_back(hex[byte & 0x0f]);
        }
    }
    return encoded;
}

std::string trash_date() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    if (localtime_r(&now, &local) == nullptr) {
        return {};
    }
    std::array<char, 32> buffer{};
    if (std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%S", &local) == 0) {
        return {};
    }
    return buffer.data();
}

std::optional<std::string> free_trash_name(int info_fd, int files_fd, const std::string& base) {
    for (unsigned suffix = 0; suffix < 1000; ++suffix) {
        auto candidate = base;
        if (suffix != 0) {
            candidate += "." + std::to_string(suffix);
        }
        struct stat status {};
        errno = 0;
        const bool info_exists = fstatat(info_fd, (candidate + ".trashinfo").c_str(), &status,
                                         AT_SYMLINK_NOFOLLOW) == 0;
        const int info_error = errno;
        errno = 0;
        const bool files_exists = fstatat(files_fd, candidate.c_str(), &status,
                                          AT_SYMLINK_NOFOLLOW) == 0;
        const int files_error = errno;
        if (!info_exists && !files_exists && info_error == ENOENT && files_error == ENOENT) {
            return candidate;
        }
    }
    return std::nullopt;
}

bool write_trash_info(int info_fd, const std::string& name, const std::string& contents,
                      std::error_code& error) {
    const int fd = openat(info_fd, name.c_str(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd == -1) {
        error = error_code_from(errno);
        return false;
    }
    std::size_t written = 0;
    bool ok = true;
    while (written < contents.size()) {
        const auto count = write(fd, contents.data() + written, contents.size() - written);
        if (count == -1 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            error = error_code_from(count == -1 ? errno : EIO);
            ok = false;
            break;
        }
        written += static_cast<std::size_t>(count);
    }
    if (ok && fsync(fd) == -1) {
        error = error_code_from(errno);
        ok = false;
    }
    if (close(fd) == -1 && ok) {
        error = error_code_from(errno);
        ok = false;
    }
    if (!ok) {
        unlinkat(info_fd, name.c_str(), 0);
    }
    return ok;
}

}  // namespace

LargeFileTrashResult trash_large_files(const fs::path& root, std::span<const LargeFile> files,
                                      const fs::path& trash_root) {
    LargeFileTrashResult result;
    if (files.empty()) {
        return result;
    }

    std::error_code trash_error;
    const auto target_root = trash_root.empty() ? default_trash_root(trash_error) : trash_root;
    TrashDirectories trash;
    if (trash_error || !open_or_create_trash(target_root, trash, trash_error)) {
        result.outcomes.reserve(files.size());
        for (const auto& file : files) {
            result.outcomes.push_back({root / file.relative_path, LargeFileTrashState::failed,
                                       trash_error, {}});
        }
        return result;
    }

    std::vector<ScanIssue> issues;
    const auto directory = detail::open_root(root, issues);
    if (!directory) {
        const auto error = issues.empty() ? error_code_from(EINVAL) : issues.front().error;
        result.outcomes.reserve(files.size());
        for (const auto& file : files) {
            result.outcomes.push_back({root / file.relative_path, LargeFileTrashState::failed,
                                       error, {}});
        }
        return result;
    }
    struct stat root_status {};
    if (fstat(dirfd(directory.get()), &root_status) == -1) {
        const auto error = error_code_from(errno);
        result.outcomes.reserve(files.size());
        for (const auto& file : files) {
            result.outcomes.push_back({root / file.relative_path, LargeFileTrashState::failed,
                                       error, {}});
        }
        return result;
    }

    const auto trash_absolute = fs::absolute(target_root).lexically_normal();
    result.outcomes.reserve(files.size());
    for (const auto& file : files) {
        const auto& relative = file.relative_path;
        const auto path = root / relative;
        if (relative.empty() || relative.is_absolute() ||
            std::ranges::any_of(relative, [](const auto& component) {
                return component.empty() || component == "." || component == "..";
            })) {
            result.outcomes.push_back({path, LargeFileTrashState::failed, error_code_from(EINVAL), {}});
            continue;
        }

        std::error_code absolute_error;
        const auto absolute = fs::absolute(path, absolute_error).lexically_normal();
        if (absolute_error) {
            result.outcomes.push_back({path, LargeFileTrashState::failed, absolute_error, {}});
            continue;
        }
        const auto in_trash = absolute.lexically_relative(trash_absolute);
        if (!in_trash.empty() && *in_trash.begin() != "..") {
            result.outcomes.push_back({path, LargeFileTrashState::skipped, error_code_from(EINVAL), {}});
            continue;
        }

        std::error_code parent_error;
        const auto parent_path = relative.has_parent_path() ? relative.parent_path() : fs::path(".");
        const auto parent = detail::open_confined_directory(dirfd(directory.get()), parent_path,
                                                            parent_error);
        if (!parent) {
            result.outcomes.push_back({path, changed(parent_error) ? LargeFileTrashState::skipped :
                                                                     LargeFileTrashState::failed,
                                       parent_error, {}});
            continue;
        }

        const int parent_fd = dirfd(parent.get());
        const auto name = relative.filename();
        struct stat status {};
        if (fstatat(parent_fd, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
            const auto error = error_code_from(errno);
            result.outcomes.push_back({path, changed(error) ? LargeFileTrashState::skipped :
                                                                LargeFileTrashState::failed,
                                       error, {}});
            continue;
        }
        if (!S_ISREG(status.st_mode) || status.st_uid != geteuid() ||
            status.st_dev != root_status.st_dev) {
            result.outcomes.push_back({path, LargeFileTrashState::skipped,
                                       error_code_from(ESTALE), {}});
            continue;
        }
        if (file.device == 0 || file.inode == 0 ||
            status.st_dev != static_cast<dev_t>(file.device) ||
            status.st_ino != static_cast<ino_t>(file.inode) || status.st_size != file.size ||
            status.st_mtim.tv_sec != file.modified_seconds ||
            status.st_mtim.tv_nsec != file.modified_nanoseconds) {
            result.outcomes.push_back({path, LargeFileTrashState::skipped,
                                       error_code_from(ESTALE), {}});
            continue;
        }

        const int files_fd = dirfd(trash.files.get());
        const int info_fd = dirfd(trash.info.get());
        const auto trash_name = free_trash_name(info_fd, files_fd, name.native());
        if (!trash_name) {
            result.outcomes.push_back({path, LargeFileTrashState::failed, error_code_from(EEXIST), {}});
            continue;
        }
        const auto info_name = *trash_name + ".trashinfo";
        const auto date = trash_date();
        if (date.empty()) {
            result.outcomes.push_back({path, LargeFileTrashState::failed, error_code_from(EINVAL), {}});
            continue;
        }
        const std::string contents = "[Trash Info]\nPath=" + encode_trash_path(absolute.native()) +
                                     "\nDeletionDate=" + date + "\n";
        std::error_code info_error;
        if (!write_trash_info(info_fd, info_name, contents, info_error)) {
            result.outcomes.push_back({path, LargeFileTrashState::failed, info_error, {}});
            continue;
        }

        struct stat recheck {};
        if (fstatat(parent_fd, name.c_str(), &recheck, AT_SYMLINK_NOFOLLOW) == -1 ||
            recheck.st_dev != status.st_dev || recheck.st_ino != status.st_ino ||
            recheck.st_size != status.st_size || recheck.st_mtim.tv_sec != status.st_mtim.tv_sec ||
            recheck.st_mtim.tv_nsec != status.st_mtim.tv_nsec) {
            unlinkat(info_fd, info_name.c_str(), 0);
            result.outcomes.push_back({path, LargeFileTrashState::skipped,
                                       error_code_from(ESTALE), {}});
            continue;
        }

        if (syscall(SYS_renameat2, parent_fd, name.c_str(), files_fd, trash_name->c_str(),
                    RENAME_NOREPLACE) == -1) {
            const auto error = error_code_from(errno);
            unlinkat(info_fd, info_name.c_str(), 0);
            result.outcomes.push_back({path, LargeFileTrashState::failed, error, {}});
            continue;
        }

        if (status.st_nlink == 1) {
            result.moved_bytes += detail::allocated_bytes(status);
        }
        result.outcomes.push_back({path, LargeFileTrashState::moved, {},
                                   target_root / "files" / *trash_name});
    }
    return result;
}

}  // namespace preen
