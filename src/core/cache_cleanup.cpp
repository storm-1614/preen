#include "preen/cache_cleanup.hpp"
#include "linux_directory.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace preen {
namespace {

namespace fs = std::filesystem;
using detail::Directory;

std::error_code system_error(int code) {
    return {code, std::generic_category()};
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
    if (rule.root != ".") {
        for (const auto& root_component : rule.root) {
            if (part == end) {
                return true;
            }
            if (*part != root_component) {
                return false;
            }
            ++part;
        }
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

// Directory rules accept the rule root, a matched directory, or a prefix of a
// possible matched directory so that selecting a parent folder includes the
// package directories below it.
bool directory_path_matches(const CacheDirectoryRule& rule, const fs::path& relative) {
    auto part = relative.begin();
    const auto end = relative.end();
    if (rule.root != ".") {
        for (const auto& root_component : rule.root) {
            if (part == end) {
                return true;
            }
            if (*part != root_component) {
                return false;
            }
            ++part;
        }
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
        return component == end;
    });
}

// Tree measurement and deletion deliberately avoid following symbolic links
// and refuse to cross a device boundary inside a candidate.

constexpr std::uint64_t hash_offset = 14695981039346656037ULL;
constexpr std::uint64_t hash_prime = 1099511628211ULL;

void hash_bytes(std::uint64_t& hash, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= hash_prime;
    }
}

template <typename T>
void hash_value(std::uint64_t& hash, const T& value) {
    hash_bytes(hash, &value, sizeof value);
}

void hash_entry(std::uint64_t& hash, std::string_view name, const struct stat& status) {
    hash_bytes(hash, name.data(), name.size());
    const unsigned char kind = S_ISDIR(status.st_mode) ? 'd' :
                               S_ISREG(status.st_mode) ? 'f' :
                               S_ISLNK(status.st_mode) ? 'l' : 'o';
    hash_value(hash, kind);
    hash_value(hash, status.st_ino);
    hash_value(hash, status.st_size);
    hash_value(hash, status.st_mtim.tv_sec);
    hash_value(hash, status.st_mtim.tv_nsec);
}

bool list_names(int fd, const fs::path& path, std::vector<std::string>& names, std::error_code& error) {
    // Open a fresh description instead of dup(2): duplicated directory
    // descriptors share their read offset, so a second listing would start at
    // the end after the first pass.
    const int listing_fd = openat(fd, ".", detail::directory_flags);
    if (listing_fd == -1) {
        error = system_error(errno);
        return false;
    }
    DIR* stream = fdopendir(listing_fd);
    if (stream == nullptr) {
        const int code = errno;
        close(listing_fd);
        error = system_error(code);
        return false;
    }
    Directory listing(stream);
    std::vector<ScanIssue> issues;
    names = detail::read_names(listing.get(), path, issues);
    if (!issues.empty()) {
        error = issues.front().error;
        return false;
    }
    std::sort(names.begin(), names.end());
    return true;
}

struct TreeMeasure {
    std::uint64_t bytes = 0;
    std::uint64_t entries = 0;
    std::uint64_t signature = hash_offset;
};

bool measure_tree(int fd, const fs::path& path, dev_t device, const std::set<std::string>& keep,
                  bool top, std::set<std::pair<dev_t, ino_t>>& hardlinks, TreeMeasure& measure,
                  std::vector<ScanIssue>& issues) {
    std::vector<std::string> names;
    std::error_code error;
    if (!list_names(fd, path, names, error)) {
        issues.push_back({path, error});
        return false;
    }

    for (const auto& name : names) {
        if (top && keep.contains(name)) {
            continue;
        }
        struct stat status {};
        if (fstatat(fd, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
            detail::report(issues, path / name, errno);
            return false;
        }
        if (status.st_dev != device) {
            detail::report(issues, path / name, EXDEV);
            return false;
        }
        ++measure.entries;
        hash_entry(measure.signature, name, status);

        if (S_ISDIR(status.st_mode)) {
            measure.bytes += detail::allocated_bytes(status);
            const int child = openat(fd, name.c_str(), detail::directory_flags);
            if (child == -1) {
                detail::report(issues, path / name, errno);
                return false;
            }
            DIR* stream = fdopendir(child);
            if (stream == nullptr) {
                const int code = errno;
                close(child);
                detail::report(issues, path / name, code);
                return false;
            }
            Directory directory(stream);
            struct stat opened {};
            if (fstat(dirfd(directory.get()), &opened) == -1) {
                detail::report(issues, path / name, errno);
                return false;
            }
            if (opened.st_dev != status.st_dev || opened.st_ino != status.st_ino) {
                detail::report(issues, path / name, ESTALE);
                return false;
            }
            if (!measure_tree(dirfd(directory.get()), path / name, device, keep, false, hardlinks,
                              measure, issues)) {
                return false;
            }
        } else {
            if (S_ISREG(status.st_mode) && status.st_nlink > 1 &&
                !hardlinks.emplace(status.st_dev, status.st_ino).second) {
                continue;
            }
            measure.bytes += detail::allocated_bytes(status);
        }
    }
    hash_value(measure.signature, static_cast<unsigned char>(0xFF));
    return true;
}

bool measure_candidate(int fd, const fs::path& path, const std::string& required_file,
                       const std::vector<std::string>& keep, TreeMeasure& measure,
                       std::vector<ScanIssue>& issues) {
    struct stat status {};
    if (fstat(fd, &status) == -1) {
        detail::report(issues, path, errno);
        return false;
    }
    if (!required_file.empty()) {
        struct stat marker {};
        if (fstatat(fd, required_file.c_str(), &marker, AT_SYMLINK_NOFOLLOW) != 0 ||
            !S_ISREG(marker.st_mode)) {
            return false;
        }
    }
    std::set<std::string> kept(keep.begin(), keep.end());
    std::set<std::pair<dev_t, ino_t>> hardlinks;
    if (!measure_tree(fd, path, status.st_dev, kept, true, hardlinks, measure, issues)) {
        return false;
    }
    if (keep.empty()) {
        measure.bytes += detail::allocated_bytes(status);
    }
    return true;
}

bool remove_tree_contents(int fd, const fs::path& path, dev_t device, const std::set<std::string>& keep,
                          bool top, std::error_code& error) {
    std::vector<std::string> names;
    if (!list_names(fd, path, names, error)) {
        return false;
    }

    for (const auto& name : names) {
        if (top && keep.contains(name)) {
            continue;
        }
        struct stat status {};
        if (fstatat(fd, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
            error = system_error(errno);
            return false;
        }
        if (S_ISDIR(status.st_mode)) {
            if (status.st_dev != device) {
                error = system_error(EXDEV);
                return false;
            }
            const int child = openat(fd, name.c_str(), detail::directory_flags);
            if (child == -1) {
                error = system_error(errno);
                return false;
            }
            DIR* stream = fdopendir(child);
            if (stream == nullptr) {
                const int code = errno;
                close(child);
                error = system_error(code);
                return false;
            }
            Directory directory(stream);
            struct stat opened {};
            if (fstat(dirfd(directory.get()), &opened) == -1) {
                error = system_error(errno);
                return false;
            }
            if (opened.st_dev != status.st_dev || opened.st_ino != status.st_ino) {
                error = system_error(ESTALE);
                return false;
            }
            if (!remove_tree_contents(dirfd(directory.get()), path / name, device, keep, false, error)) {
                return false;
            }
            directory.reset();
            if (unlinkat(fd, name.c_str(), AT_REMOVEDIR) == -1) {
                error = system_error(errno);
                return false;
            }
        } else if (unlinkat(fd, name.c_str(), 0) == -1) {
            error = system_error(errno);
            return false;
        }
    }
    return true;
}

}  // namespace

bool user_cache_path_supported(const fs::path& relative, const CleanupRules& rules, CacheBase base) {
    if (relative.empty() || relative.is_absolute() ||
        std::ranges::any_of(relative, [](const auto& component) {
            return component.empty() || component == "." || component == "..";
        })) {
        return false;
    }
    return std::ranges::any_of(rules.files, [&](const auto& rule) {
               return rule.base == base && rule_path_matches(rule, relative);
           }) ||
           std::ranges::any_of(rules.directories, [&](const auto& rule) {
               return rule.base == base && directory_path_matches(rule, relative);
           });
}

bool user_cache_path_supported(const fs::path& relative, const CleanupRules& rules) {
    return user_cache_path_supported(relative, rules, CacheBase::cache);
}

bool user_cache_path_supported(const fs::path& relative) {
    return user_cache_path_supported(relative, default_cleanup_rules());
}

struct CachePlanBuilder {
    FileCleanupPlan plan;
    Directory root;
    std::set<fs::path> captured;
    std::set<fs::path> captured_trees;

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
        root = detail::open_confined_directory(dirfd(base.get()), scope, error);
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
        auto directory = detail::open_confined_directory(dirfd(root.get()), relative, error);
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

    [[nodiscard]] bool inside_captured_tree(const fs::path& relative) const {
        for (auto parent = relative.parent_path(); !parent.empty(); parent = parent.parent_path()) {
            if (captured_trees.contains(parent)) {
                return true;
            }
        }
        return false;
    }

    void capture(const fs::path& relative, const CacheFileRule& rule) {
        if (inside_captured_tree(relative)) {
            return;
        }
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
                plan.candidates_.push_back({candidate, detail::allocated_bytes(status), rule.label, false, {}, {}});
                plan.snapshots_.push_back({
                    {status.st_dev, status.st_ino}, {parent.st_dev, parent.st_ino}, status.st_size,
                    status.st_ctim.tv_sec, status.st_ctim.tv_nsec
                });
            }
        }
    }

    void capture_directory(const fs::path& relative, const CacheDirectoryRule& rule) {
        if (inside_captured_tree(relative)) {
            return;
        }
        const auto directory = open(relative);
        if (!directory) {
            return;
        }
        const auto path = plan.root_ / plan.scope_ / relative;
        const int fd = dirfd(directory.get());
        struct stat status {};
        if (fstat(fd, &status) == -1) {
            detail::report(plan.issues_, path, errno);
            return;
        }
        if (!S_ISDIR(status.st_mode) || status.st_uid != geteuid()) {
            return;
        }

        const auto parent_path = relative.has_parent_path() ? relative.parent_path() : fs::path(".");
        const auto parent = open(parent_path);
        if (!parent) {
            return;
        }
        struct stat parent_status {};
        if (fstat(dirfd(parent.get()), &parent_status) == -1) {
            detail::report(plan.issues_, path, errno);
            return;
        }

        const auto issues_before = plan.issues_.size();
        TreeMeasure measure;
        if (!measure_candidate(fd, path, rule.required_file, rule.keep, measure, plan.issues_) ||
            plan.issues_.size() != issues_before) {
            return;
        }
        if (!captured.insert(relative).second) {
            return;
        }
        captured_trees.insert(relative);
        plan.candidates_.push_back({relative, measure.bytes, rule.label, true, rule.required_file, rule.keep});
        plan.snapshots_.push_back({
            {status.st_dev, status.st_ino}, {parent_status.st_dev, parent_status.st_ino}, status.st_size,
            status.st_ctim.tv_sec, status.st_ctim.tv_nsec, true, measure.entries, measure.signature
        });
    }

    void collect(const CacheFileRule& rule, const fs::path& position,
                 std::span<const std::regex> remaining) {
        if (remaining.empty()) {
            capture(position.empty() ? fs::path(".") : position, rule);
            return;
        }
        for (const auto& child : directories(position.empty() ? fs::path(".") : position)) {
            if (matches(remaining.front(), child)) {
                collect(rule, position.empty() || position == "." ? fs::path(child) : position / child,
                        remaining.subspan(1));
            }
        }
    }

    void collect_directory(const CacheDirectoryRule& rule, const fs::path& position,
                           std::span<const std::regex> remaining) {
        if (remaining.empty()) {
            capture_directory(position.empty() ? fs::path(".") : position, rule);
            return;
        }
        for (const auto& child : directories(position.empty() ? fs::path(".") : position)) {
            if (matches(remaining.front(), child)) {
                collect_directory(rule,
                                  position.empty() || position == "." ? fs::path(child) :
                                                                        position / child,
                                  remaining.subspan(1));
            }
        }
    }

    void apply(const CacheFileRule& rule, const fs::path& prefix) {
        for (const auto& pattern : rule.directories) {
            collect(rule, prefix, pattern);
        }
    }

    void apply_directory(const CacheDirectoryRule& rule, const fs::path& prefix) {
        for (const auto& pattern : rule.directories) {
            collect_directory(rule, prefix, pattern);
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

FileCleanupPlan preview_directory_cleanup(const fs::path& directory, const std::string& label) {
    if (!directory.is_absolute() || directory == directory.root_path() ||
        directory.filename().empty()) {
        return {};
    }
    CachePlanBuilder builder(directory.parent_path(), ".");
    CacheDirectoryRule rule;
    rule.label = label;
    builder.capture_directory(directory.filename(), rule);
    return std::move(builder.plan);
}

FileCleanupPlan preview_user_cache(const fs::path& cache_home, const CleanupRules& rules, CacheBase base) {
    CachePlanBuilder builder(cache_home, ".");
    // Tree rules are applied first so file rules never add candidates that
    // would be deleted as part of a larger directory candidate.
    for (const auto& rule : rules.directories) {
        if (rule.base == base) {
            builder.apply_directory(rule, rule.root);
        }
    }
    for (const auto& rule : rules.files) {
        if (rule.base == base) {
            builder.apply(rule, rule.root);
        }
    }
    return std::move(builder.plan);
}

FileCleanupPlan preview_user_cache(const fs::path& cache_home, const CleanupRules& rules) {
    return preview_user_cache(cache_home, rules, CacheBase::cache);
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
    const auto root = base ? detail::open_confined_directory(dirfd(base.get()), plan.scope_, error) : Directory{};
    if (root) {
        struct stat status {};
        if (fstat(dirfd(root.get()), &status) == -1) {
            error = system_error(errno);
        } else if (plan.root_identity_ != FileCleanupPlan::Identity{status.st_dev, status.st_ino}) {
            error = system_error(ESTALE);
        }
    }

    const auto clean_directory = [&](std::size_t index) -> CleanupOutcome {
        const auto& candidate = plan.candidates_[index];
        const auto& path = candidate.relative_path;
        if (error || !root) {
            return unsuccessful(path, error ? error : system_error(EBADF));
        }

        std::error_code parent_error;
        const auto parent_path = path.has_parent_path() ? path.parent_path() : fs::path(".");
        const auto parent = detail::open_confined_directory(dirfd(root.get()), parent_path, parent_error);
        if (!parent) {
            return unsuccessful(path, parent_error);
        }

        const int parent_fd = dirfd(parent.get());
        const auto name = path.filename();
        struct stat parent_status {}, status {};
        if (fstat(parent_fd, &parent_status) == -1 ||
            fstatat(parent_fd, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
            return unsuccessful(path, system_error(errno));
        }
        if (!S_ISDIR(status.st_mode) || status.st_uid != geteuid()) {
            return unsuccessful(path, system_error(ESTALE));
        }

        const auto& snapshot = plan.snapshots_[index];
        if (snapshot.parent != FileCleanupPlan::Identity{parent_status.st_dev, parent_status.st_ino} ||
            snapshot.file != FileCleanupPlan::Identity{status.st_dev, status.st_ino}) {
            return unsuccessful(path, system_error(ESTALE));
        }

        std::error_code open_error;
        auto directory = detail::open_confined_directory(parent_fd, name, open_error);
        if (!directory) {
            return unsuccessful(path, open_error);
        }
        struct stat opened {};
        if (fstat(dirfd(directory.get()), &opened) == -1) {
            return unsuccessful(path, system_error(errno));
        }
        if (snapshot.file != FileCleanupPlan::Identity{opened.st_dev, opened.st_ino}) {
            return unsuccessful(path, system_error(ESTALE));
        }

        if (!candidate.required_file.empty()) {
            struct stat marker {};
            if (fstatat(dirfd(directory.get()), candidate.required_file.c_str(), &marker,
                        AT_SYMLINK_NOFOLLOW) != 0 ||
                !S_ISREG(marker.st_mode)) {
                return unsuccessful(path, system_error(ESTALE));
            }
        }

        std::vector<ScanIssue> issues;
        TreeMeasure measure;
        if (!measure_candidate(dirfd(directory.get()), path, candidate.required_file, candidate.keep,
                               measure, issues) ||
            !issues.empty()) {
            return unsuccessful(path, issues.empty() ? system_error(ESTALE) : issues.front().error);
        }
        if (measure.entries != snapshot.tree_entries || measure.signature != snapshot.tree_signature) {
            return unsuccessful(path, system_error(ESTALE));
        }

        std::error_code remove_error;
        const std::set<std::string> keep(candidate.keep.begin(), candidate.keep.end());
        if (!remove_tree_contents(dirfd(directory.get()), path, opened.st_dev, keep, true, remove_error)) {
            return unsuccessful(path, remove_error);
        }

        if (keep.empty()) {
            directory.reset();
            if (unlinkat(parent_fd, name.c_str(), AT_REMOVEDIR) == -1) {
                return unsuccessful(path, system_error(errno));
            }
        }
        return {path, CleanupState::removed, {}};
    };

    const std::set<std::size_t> indexes(selected.begin(), selected.end());
    for (const auto index : indexes) {
        if (index >= plan.candidates_.size()) {
            report.push_back({{}, CleanupState::failed, system_error(EINVAL)});
            continue;
        }

        const auto& candidate = plan.candidates_[index];
        const auto& path = candidate.relative_path;
        if (candidate.directory) {
            report.push_back(clean_directory(index));
            continue;
        }

        const auto& snapshot = plan.snapshots_[index];
        if (error) {
            report.push_back(unsuccessful(path, error));
            continue;
        }
        std::error_code parent_error;
        const auto parent_path = path.has_parent_path() ? path.parent_path() : fs::path(".");
        const auto parent = detail::open_confined_directory(dirfd(root.get()), parent_path, parent_error);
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
bool clear_directory_contents(const fs::path& directory, std::error_code& error) {
    std::vector<ScanIssue> issues;
    auto root = detail::open_root(directory, issues);
    if (!root) {
        error = issues.empty() ? system_error(ENOENT) : issues.front().error;
        return false;
    }
    struct stat status {};
    if (fstat(dirfd(root.get()), &status) == -1) {
        error = system_error(errno);
        return false;
    }
    if (!S_ISDIR(status.st_mode)) {
        error = system_error(ENOTDIR);
        return false;
    }
    return remove_tree_contents(dirfd(root.get()), directory, status.st_dev, {}, true, error);
}


}  // namespace preen
