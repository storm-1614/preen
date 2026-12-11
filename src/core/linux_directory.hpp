#pragma once

#include "preen/scan.hpp"

#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <memory>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace preen::detail {

namespace fs = std::filesystem;

struct CloseDirectory {
    void operator()(DIR* stream) const noexcept {
        closedir(stream);
    }
};

using Directory = std::unique_ptr<DIR, CloseDirectory>;

constexpr int directory_flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;

inline void report(std::vector<ScanIssue>& issues, const fs::path& path, int error) {
    issues.push_back({path, {error, std::generic_category()}});
}

inline Directory open_directory(int parent_fd, const fs::path& name, const fs::path& path,
                         std::vector<ScanIssue>& issues) {
    const int fd = openat(parent_fd, name.c_str(), directory_flags);
    if (fd == -1) {
        report(issues, path, errno);
        return {};
    }

    DIR* stream = fdopendir(fd);
    if (stream == nullptr) {
        const int error = errno;
        close(fd);
        report(issues, path, error);
    }
    return Directory(stream);
}

inline Directory open_confined_directory(int parent, const fs::path& name, std::error_code& error) {
    error.clear();
    const open_how how{
        .flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC,
        .mode = 0,
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV,
    };
    const int fd = static_cast<int>(syscall(SYS_openat2, parent, name.c_str(), &how, sizeof how));
    if (fd == -1) {
        error = std::error_code(errno, std::generic_category());
        return {};
    }
    DIR* stream = fdopendir(fd);
    if (stream == nullptr) {
        error = std::error_code(errno, std::generic_category());
        close(fd);
    }
    return Directory(stream);
}

class PathDescriptor {
public:
    PathDescriptor() = default;
    PathDescriptor(const PathDescriptor&) = delete;
    PathDescriptor& operator=(const PathDescriptor&) = delete;

    ~PathDescriptor() {
        if (fd_ != AT_FDCWD) {
            close(fd_);
        }
    }

    [[nodiscard]] int get() const noexcept { return fd_; }

    bool descend(const fs::path& component) {
        const int next = openat(fd_, component.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (next == -1) {
            return false;
        }
        if (fd_ != AT_FDCWD) {
            close(fd_);
        }
        fd_ = next;
        return true;
    }

private:
    int fd_ = AT_FDCWD;
};

inline Directory open_root(const fs::path& root, std::vector<ScanIssue>& issues) {
    if (root.empty()) {
        return open_directory(AT_FDCWD, root, root, issues);
    }

    // Only the target directory needs read permission. Its parents need search permission.
    PathDescriptor path;
    if (!path.descend(root.is_absolute() ? "/" : ".")) {
        report(issues, root, errno);
        return {};
    }
    for (const auto& component : root.relative_path()) {
        if (!component.empty() && component != "." && !path.descend(component)) {
            report(issues, root, errno);
            return {};
        }
    }
    return open_directory(path.get(), ".", root, issues);
}

inline std::vector<std::string> read_names(DIR* directory, const fs::path& path, std::vector<ScanIssue>& issues,
                                    std::stop_token stop = {}) {
    std::vector<std::string> names;
    while (!stop.stop_requested()) {
        errno = 0;
        const dirent* entry = readdir(directory);
        if (entry == nullptr) {
            if (errno != 0) {
                report(issues, path, errno);
            }
            return names;
        }

        const std::string_view name(entry->d_name);
        if (name != "." && name != "..") {
            names.emplace_back(name);
        }
    }
    return names;
}

inline std::uint64_t allocated_bytes(const struct stat& status) {
    // Linux reports st_blocks in units of 512 bytes, not filesystem blocks.
    return static_cast<std::uint64_t>(status.st_blocks) * 512;
}

}  // namespace preen::detail
