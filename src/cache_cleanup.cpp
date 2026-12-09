#include "preen/cache_cleanup.hpp"
#include "linux_directory.hpp"

#include <algorithm>
#include <linux/openat2.h>
#include <set>
#include <sys/syscall.h>

namespace preen {
namespace {

namespace fs = std::filesystem;
using detail::Directory;

std::error_code system_error(int code) {
    return {code, std::generic_category()};
}

Directory open_cache_subdirectory(int parent, const fs::path& name, std::error_code& error) {
    error.clear();
    const open_how how{
        .flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC,
        .mode = 0,
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV,
    };
    const int fd = static_cast<int>(syscall(SYS_openat2, parent, name.c_str(), &how, sizeof how));
    if (fd == -1) {
        error = system_error(errno);
        return {};
    }
    DIR* stream = fdopendir(fd);
    if (stream == nullptr) {
        error = system_error(errno);
        close(fd);
    }
    return Directory(stream);
}

bool eligible(const struct stat& status, const struct stat& parent) {
    return S_ISREG(status.st_mode) && status.st_uid == geteuid() &&
           status.st_nlink == 1 && status.st_dev == parent.st_dev;
}

bool path_changed(const std::error_code& error) {
    return error == std::errc::no_such_file_or_directory ||
           error == std::errc::not_a_directory ||
           error == std::errc::too_many_symbolic_link_levels ||
           error == std::errc::cross_device_link || error == system_error(ESTALE);
}

CleanupOutcome unsuccessful(const fs::path& path, const std::error_code& error) {
    return {path, path_changed(error) ? CleanupState::skipped : CleanupState::failed, error};
}

std::string_view companion_base(const CacheFileRule& rule, std::string_view name) {
    if (!rule.companion_suffix.empty() && name.ends_with(rule.companion_suffix)) {
        return name.substr(0, name.size() - rule.companion_suffix.size());
    }
    return {};
}

bool matches(const std::regex& pattern, std::string_view name) {
    return std::regex_match(name.begin(), name.end(), pattern);
}

bool file_name_matches(const CacheFileRule& rule, std::string_view name) {
    const auto archive = companion_base(rule, name);
    return matches(rule.file_pattern, name) || (!archive.empty() && matches(rule.file_pattern, archive));
}

bool file_matches(const CacheFileRule& rule, const std::string& name, int fd) {
    if (matches(rule.file_pattern, name)) {
        return true;
    }
    const auto base = companion_base(rule, name);
    if (base.empty() || !matches(rule.file_pattern, base)) {
        return false;
    }
    struct stat status {};
    const std::string file(base);
    return fstatat(fd, file.c_str(), &status, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(status.st_mode);
}

bool rule_path_matches(const CacheFileRule& rule, const fs::path& relative) {
    auto part = relative.begin();
    const auto end = relative.end();
    for (const auto& root_component : rule.root) {
        if (part == end) {
            return true;
        }
        if (*part != root_component) {
            return false;
        }
        ++part;
    }

    return std::ranges::any_of(rule.directories, [&](const auto& pattern) {
        auto component = part;
        for (const auto& expression : pattern) {
            if (component == end) {
                return true;
            }
            if (!matches(expression, component->native())) {
                return false;
            }
            ++component;
        }
        if (component == end) {
            return true;
        }
        return file_name_matches(rule, component->native()) && ++component == end;
    });
}

}  // namespace

bool user_cache_path_supported(const fs::path& relative, const CleanupRules& rules) {
    if (relative.empty() || relative.is_absolute() ||
        std::ranges::any_of(relative, [](const auto& component) {
            return component.empty() || component == "." || component == "..";
        })) {
        return false;
    }
    return std::ranges::any_of(rules.files, [&](const auto& rule) {
        return rule_path_matches(rule, relative);
    });
}

bool user_cache_path_supported(const fs::path& relative) {
    return user_cache_path_supported(relative, default_cleanup_rules());
}

struct CachePlanBuilder {
    FileCleanupPlan plan;
    Directory root;
    std::set<fs::path> captured;

    CachePlanBuilder(const fs::path& cache_home, const fs::path& scope) {
        plan.root_ = cache_home;
        plan.scope_ = scope;
        if (!cache_home.is_absolute()) {
            detail::report(plan.issues_, cache_home, EINVAL);
            return;
        }
        const auto base = detail::open_root(cache_home, plan.issues_);
        if (!base) {
            return;
        }
        std::error_code error;
        root = open_cache_subdirectory(dirfd(base.get()), scope, error);
        if (!root) {
            if (error != std::errc::no_such_file_or_directory) {
                plan.issues_.push_back({cache_home / scope, error});
            }
            return;
        }
        struct stat status {};
        if (fstat(dirfd(root.get()), &status) == -1) {
            detail::report(plan.issues_, cache_home / scope, errno);
            root.reset();
        } else {
            plan.root_identity_ = {status.st_dev, status.st_ino};
        }
    }

    Directory open(const fs::path& relative) {
        if (!root) {
            return {};
        }
        std::error_code error;
        auto directory = open_cache_subdirectory(dirfd(root.get()), relative, error);
        if (!directory && error != std::errc::no_such_file_or_directory &&
            error != std::errc::not_a_directory) {
            plan.issues_.push_back({plan.root_ / plan.scope_ / relative, error});
        }
        return directory;
    }

    std::vector<std::string> directories(const fs::path& relative) {
        const auto directory = open(relative);
        if (!directory) {
            return {};
        }
        const auto path = plan.root_ / plan.scope_ / relative;
        auto names = detail::read_names(directory.get(), path, plan.issues_);
        std::erase_if(names, [&](const auto& name) {
            struct stat status {};
            return fstatat(dirfd(directory.get()), name.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0 ||
                   !S_ISDIR(status.st_mode);
        });
        std::sort(names.begin(), names.end());
        return names;
    }

    void capture(const fs::path& relative, const CacheFileRule& rule) {
        const auto directory = open(relative);
        if (!directory) {
            return;
        }
        const auto path = plan.root_ / plan.scope_ / relative;
        const int fd = dirfd(directory.get());
        if (!rule.required_file.empty()) {
            struct stat marker {};
            if (fstatat(fd, rule.required_file.c_str(), &marker, AT_SYMLINK_NOFOLLOW) != 0 ||
                !S_ISREG(marker.st_mode)) {
                return;
            }
        }
        struct stat parent {};
        if (fstat(fd, &parent) == -1) {
            detail::report(plan.issues_, path, errno);
            return;
        }
        auto names = detail::read_names(directory.get(), path, plan.issues_);
        std::sort(names.begin(), names.end());
        for (const auto& name : names) {
            if (!file_matches(rule, name, fd)) {
                continue;
            }
            struct stat status {};
            if (fstatat(fd, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
                detail::report(plan.issues_, path / name, errno);
                continue;
            }
            const auto candidate = relative == "." ? fs::path(name) : relative / name;
            if (eligible(status, parent) && captured.insert(candidate).second) {
                plan.candidates_.push_back({candidate, detail::allocated_bytes(status), rule.label});
                plan.snapshots_.push_back({
                    {status.st_dev, status.st_ino}, {parent.st_dev, parent.st_ino}, status.st_size,
                    status.st_ctim.tv_sec, status.st_ctim.tv_nsec
                });
            }
        }
    }

    void collect(const CacheFileRule& rule, const fs::path& position,
                 std::span<const std::regex> remaining) {
        if (remaining.empty()) {
            capture(position.empty() ? fs::path(".") : position, rule);
            return;
        }
        for (const auto& child : directories(position.empty() ? fs::path(".") : position)) {
            if (matches(remaining.front(), child)) {
                collect(rule, position / child, remaining.subspan(1));
            }
        }
    }

    void apply(const CacheFileRule& rule, const fs::path& prefix) {
        for (const auto& pattern : rule.directories) {
            collect(rule, prefix, pattern);
        }
    }
};

ThumbnailPlan preview_thumbnails(const fs::path& cache_home) {
    const auto& rules = default_cleanup_rules().files;
    const auto rule = std::ranges::find(rules, "desktop-thumbnails", &CacheFileRule::id);
    if (rule == rules.end()) {
        return {};
    }
    CachePlanBuilder builder(cache_home, rule->root);
    builder.apply(*rule, {});
    return std::move(builder.plan);
}

FileCleanupPlan preview_user_cache(const fs::path& cache_home, const CleanupRules& rules) {
    CachePlanBuilder builder(cache_home, ".");
    for (const auto& rule : rules.files) {
        builder.apply(rule, rule.root);
    }
    return std::move(builder.plan);
}

FileCleanupPlan preview_user_cache(const fs::path& cache_home) {
    return preview_user_cache(cache_home, default_cleanup_rules());
}

CleanupReport clean_user_cache(const FileCleanupPlan& plan, std::span<const std::size_t> selected) {
    CleanupReport report;
    if (selected.empty()) {
        return report;
    }

    std::vector<ScanIssue> errors;
    const auto base = detail::open_root(plan.root_, errors);
    auto error = errors.empty() ? std::error_code{} : errors.front().error;
    const auto root = base ? open_cache_subdirectory(dirfd(base.get()), plan.scope_, error) : Directory{};
    if (root) {
        struct stat status {};
        if (fstat(dirfd(root.get()), &status) == -1) {
            error = system_error(errno);
        } else if (plan.root_identity_ != FileCleanupPlan::Identity{status.st_dev, status.st_ino}) {
            error = system_error(ESTALE);
        }
    }

    const std::set<std::size_t> indexes(selected.begin(), selected.end());
    for (const auto index : indexes) {
        if (index >= plan.candidates_.size()) {
            report.push_back({{}, CleanupState::failed, system_error(EINVAL)});
            continue;
        }

        const auto& path = plan.candidates_[index].relative_path;
        const auto& snapshot = plan.snapshots_[index];
        if (error) {
            report.push_back(unsuccessful(path, error));
            continue;
        }
        std::error_code parent_error;
        const auto parent_path = path.has_parent_path() ? path.parent_path() : fs::path(".");
        const auto parent = open_cache_subdirectory(dirfd(root.get()), parent_path, parent_error);
        if (!parent) {
            report.push_back(unsuccessful(path, parent_error));
            continue;
        }

        const int fd = dirfd(parent.get());
        const auto name = path.filename();
        struct stat parent_status {}, status {};
        if (fstat(fd, &parent_status) == -1 || fstatat(fd, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
            report.push_back(unsuccessful(path, system_error(errno)));
            continue;
        }
        if (snapshot.parent != FileCleanupPlan::Identity{parent_status.st_dev, parent_status.st_ino} ||
            snapshot.file != FileCleanupPlan::Identity{status.st_dev, status.st_ino} ||
            !eligible(status, parent_status) || status.st_size != snapshot.size ||
            status.st_ctim.tv_sec != snapshot.changed_seconds ||
            status.st_ctim.tv_nsec != snapshot.changed_nanoseconds) {
            report.push_back(unsuccessful(path, system_error(ESTALE)));
            continue;
        }
        if (unlinkat(fd, name.c_str(), 0) == -1) {
            report.push_back(unsuccessful(path, system_error(errno)));
        } else {
            report.push_back({path, CleanupState::removed, {}});
        }
    }
    return report;
}

CleanupReport clean_thumbnails(const ThumbnailPlan& plan, std::span<const std::size_t> selected) {
    return clean_user_cache(plan, selected);
}

}  // namespace preen
