#include "preen/trash.hpp"
#include "linux_directory.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <linux/fs.h>
#include <optional>
#include <set>

namespace preen {
namespace {

namespace fs = std::filesystem;
using detail::Directory;
using detail::open_confined_directory;

std::error_code sys_error(int error) {
    return {error, std::generic_category()};
}

struct Identity {
    dev_t device = 0;
    ino_t inode = 0;
    bool operator==(const Identity&) const = default;
};

struct Signature {
    Identity identity;
    uid_t owner;
    mode_t mode;
    off_t size;
    timespec modified;
    timespec changed;

    bool same_content(const Signature& other) const {
        return identity == other.identity && owner == other.owner && mode == other.mode &&
               size == other.size && modified.tv_sec == other.modified.tv_sec &&
               modified.tv_nsec == other.modified.tv_nsec;
    }

    bool operator==(const Signature& other) const {
        return same_content(other) && changed.tv_sec == other.changed.tv_sec &&
               changed.tv_nsec == other.changed.tv_nsec;
    }
};

Signature signature(const struct stat& info) {
    return {{info.st_dev, info.st_ino}, info.st_uid, info.st_mode, info.st_size, info.st_mtim, info.st_ctim};
}

struct Node {
    std::string name;
    Signature stamp;
    std::uint64_t bytes;
    std::vector<Node> children;
    bool operator==(const Node&) const = default;
};

struct Metadata {
    fs::path original;
    std::string date;
    std::optional<std::time_t> deleted_at;
    Signature stamp;
};

struct Directories {
    Directory root;
    Directory files;
    Directory info;
    std::array<Identity, 3> identity{};
    explicit operator bool() const { return static_cast<bool>(info); }
};

bool is_trash_directory(const fs::path& path) {
    const auto owned_name = std::to_string(geteuid());
    const auto name = path.filename().native();
    if (name == "Trash" || name == ".Trash-" + owned_name) {
        return true;
    }
    return path.parent_path().filename() == ".Trash" && name == owned_name;
}

Directories open_trash(const fs::path& path, std::vector<ScanIssue>& issues) {
    if (!path.is_absolute() || !is_trash_directory(path) ||
        std::ranges::any_of(path, [](const auto& part) { return part == ".."; })) {
        detail::report(issues, path, EINVAL);
        return {};
    }
    Directories dirs;
    dirs.root = detail::open_root(path, issues);
    if (!dirs.root) {
        return {};
    }
    std::error_code error;
    dirs.files = open_confined_directory(dirfd(dirs.root.get()), "files", error);
    if (!dirs.files) {
        issues.push_back({path / "files", error});
        return {};
    }
    dirs.info = open_confined_directory(dirfd(dirs.root.get()), "info", error);
    if (!dirs.info) {
        issues.push_back({path / "info", error});
        return {};
    }
    const std::array opened{dirs.root.get(), dirs.files.get(), dirs.info.get()};
    for (std::size_t i = 0; i < opened.size(); ++i) {
        struct stat status {};
        if (fstat(dirfd(opened[i]), &status) == -1) {
            detail::report(issues, path, errno);
            return {};
        }
        if (status.st_uid != geteuid()) {
            detail::report(issues, path, EACCES);
            return {};
        }
        dirs.identity[i] = {status.st_dev, status.st_ino};
    }
    return dirs;
}

int hex(char digit) {
    if (digit >= '0' && digit <= '9') {
        return digit - '0';
    }
    if (digit >= 'a' && digit <= 'f') {
        return digit - 'a' + 10;
    }
    if (digit >= 'A' && digit <= 'F') {
        return digit - 'A' + 10;
    }
    return -1;
}

std::optional<fs::path> decode_origin(std::string_view encoded, const fs::path& root) {
    std::string decoded;
    while (!encoded.empty()) {
        char ch = encoded.front();
        encoded.remove_prefix(1);
        if (ch == '%') {
            if (encoded.size() < 2 || hex(encoded[0]) < 0 || hex(encoded[1]) < 0) {
                return std::nullopt;
            }
            ch = static_cast<char>(hex(encoded[0]) * 16 + hex(encoded[1]));
            encoded.remove_prefix(2);
        }
        if (ch == '\0') {
            return std::nullopt;
        }
        decoded += ch;
    }
    fs::path result(decoded);
    if (!result.has_filename() || result.filename() == "." ||
        std::ranges::any_of(result, [](const auto& part) { return part == ".."; })) {
        return std::nullopt;
    }
    if (!result.is_absolute()) {
        result = root.parent_path() / result;
    }
    result = result.lexically_normal();
    const auto relative = result.lexically_relative(root.lexically_normal());
    if (!relative.empty() && *relative.begin() != "..") {
        return std::nullopt;
    }
    return result;
}

std::optional<std::time_t> parse_date(const std::string& date) {
    if (date.size() != 19) {
        return std::nullopt;
    }
    std::tm calendar{};
    const auto* parsed = strptime(date.c_str(), "%Y-%m-%dT%H:%M:%S", &calendar);
    if (parsed == nullptr || *parsed != '\0') {
        return std::nullopt;
    }
    calendar.tm_isdst = -1;
    const auto timestamp = std::mktime(&calendar);
    std::array<char, 32> normalized{};
    if (std::strftime(normalized.data(), normalized.size(), "%Y-%m-%dT%H:%M:%S", &calendar) == 0 ||
        date != normalized.data()) {
        return std::nullopt;
    }
    return timestamp;
}

struct CloseFile {
    int fd;
    ~CloseFile() { close(fd); }
};

std::optional<Metadata> read_metadata(int parent, const std::string& name, const fs::path& root,
                                      std::error_code& error) {
    const int fd = openat(parent, name.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd == -1) {
        error = sys_error(errno);
        return std::nullopt;
    }
    const CloseFile file{fd};
    struct stat before {};
    if (fstat(fd, &before) == -1) {
        error = sys_error(errno);
        return std::nullopt;
    }
    if (!S_ISREG(before.st_mode) || before.st_uid != geteuid()) {
        error = sys_error(EINVAL);
        return std::nullopt;
    }
    std::string contents;
    std::array<char, 4096> buffer{};
    for (;;) {
        const auto count = read(fd, buffer.data(), buffer.size());
        if (count == -1 && errno == EINTR) {
            continue;
        }
        if (count == -1) {
            error = sys_error(errno);
            return std::nullopt;
        }
        if (count == 0) {
            break;
        }
        contents.append(buffer.data(), static_cast<std::size_t>(count));
        if (contents.size() > 65536) {
            error = sys_error(EFBIG);
            return std::nullopt;
        }
    }
    struct stat after {};
    if (fstat(fd, &after) == -1 || signature(before) != signature(after)) {
        error = sys_error(ESTALE);
        return std::nullopt;
    }

    std::string_view lines(contents);
    const auto next_line = [&] {
        const auto end = lines.find('\n');
        auto line = lines.substr(0, end);
        lines.remove_prefix(end == lines.npos ? lines.size() : end + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        return line;
    };
    if (next_line() != "[Trash Info]") {
        error = sys_error(EINVAL);
        return std::nullopt;
    }
    std::optional<std::string_view> origin;
    std::string date;
    bool has_date = false;
    while (!lines.empty()) {
        const auto line = next_line();
        if (!origin && line.starts_with("Path=")) {
            origin = line.substr(5);
        } else if (!has_date && line.starts_with("DeletionDate=")) {
            date = line.substr(13);
            has_date = true;
        }
    }
    const auto original = origin ? decode_origin(*origin, root) : std::nullopt;
    if (!original) {
        error = sys_error(EINVAL);
        return std::nullopt;
    }
    auto time = parse_date(date);
    if (!time) {
        date.clear();
    }
    return Metadata{*original, std::move(date), time, signature(after)};
}

std::optional<Node> inspect_tree(int parent, const std::string& name, dev_t device,
                                  std::error_code& error, unsigned depth = 0) {
    struct stat status {};
    if (fstatat(parent, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
        error = sys_error(errno);
        return std::nullopt;
    }
    if (status.st_dev != device) {
        error = sys_error(EXDEV);
        return std::nullopt;
    }
    if (status.st_uid != geteuid() ||
        !(S_ISDIR(status.st_mode) || S_ISREG(status.st_mode) || S_ISLNK(status.st_mode))) {
        error = sys_error(EACCES);
        return std::nullopt;
    }

    const bool count_bytes = S_ISDIR(status.st_mode) || status.st_nlink == 1;
    Node node{name, signature(status), count_bytes ? detail::allocated_bytes(status) : 0, {}};
    if (!S_ISDIR(status.st_mode)) {
        return node;
    }
    if (depth == 128) {
        error = sys_error(ELOOP);
        return std::nullopt;
    }
    const auto directory = open_confined_directory(parent, name, error);
    if (!directory) {
        return std::nullopt;
    }
    const int fd = dirfd(directory.get());
    if (fstat(fd, &status) == -1 || signature(status) != node.stamp) {
        error = sys_error(ESTALE);
        return std::nullopt;
    }
    std::vector<ScanIssue> issues;
    auto names = detail::read_names(directory.get(), name, issues);
    if (!issues.empty()) {
        error = issues.front().error;
        return std::nullopt;
    }
    std::ranges::sort(names);
    for (const auto& child : names) {
        auto entry = inspect_tree(fd, child, device, error, depth + 1);
        if (!entry) {
            return std::nullopt;
        }
        node.bytes += entry->bytes;
        node.children.push_back(std::move(*entry));
    }
    if (fstat(fd, &status) == -1 || signature(status) != node.stamp) {
        error = sys_error(ESTALE);
        return std::nullopt;
    }
    return node;
}

bool matches_at(int parent, const std::string& name, const Signature& expected, bool content_only = false) {
    struct stat status {};
    if (fstatat(parent, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1) {
        return false;
    }
    const auto current = signature(status);
    return content_only ? current.same_content(expected) : current == expected;
}

std::error_code erase_tree(int parent, const Node& node, bool& changed) {
    if (!matches_at(parent, node.name, node.stamp, true)) {
        return sys_error(ESTALE);
    }
    if (!S_ISDIR(node.stamp.mode)) {
        if (unlinkat(parent, node.name.c_str(), 0) == -1) {
            return sys_error(errno);
        }
        changed = true;
        return {};
    }

    std::error_code error;
    const auto directory = open_confined_directory(parent, node.name, error);
    if (!directory) {
        return error;
    }
    const int fd = dirfd(directory.get());
    struct stat status {};
    if (fstat(fd, &status) == -1 || signature(status).identity != node.stamp.identity) {
        return sys_error(ESTALE);
    }
    for (const auto& child : node.children) {
        if ((error = erase_tree(fd, child, changed))) {
            return error;
        }
    }
    if (fstatat(parent, node.name.c_str(), &status, AT_SYMLINK_NOFOLLOW) == -1 ||
        signature(status).identity != node.stamp.identity) {
        return sys_error(ESTALE);
    }
    if (unlinkat(parent, node.name.c_str(), AT_REMOVEDIR) == -1) {
        return sys_error(errno);
    }
    changed = true;
    return {};
}

std::error_code move_item(int from, const std::string& source, int to, const std::string& target) {
    return syscall(SYS_renameat2, from, source.c_str(), to, target.c_str(), RENAME_NOREPLACE) == 0
               ? std::error_code{} : sys_error(errno);
}

std::string staging_name(int root, std::error_code& error) {
    static std::atomic<unsigned> sequence{0};
    for (unsigned retry = 0; retry < 64; ++retry) {
        auto name = ".preen-trash-" + std::to_string(getpid()) + "-" + std::to_string(sequence++);
        if (mkdirat(root, name.c_str(), 0700) == 0) {
            return name;
        }
        if (errno != EEXIST) {
            error = sys_error(errno);
            return {};
        }
    }
    error = sys_error(EEXIST);
    return {};
}

TrashOutcome erase_item(const fs::path& root, const Directories& dirs, const Node& expected) {
    TrashOutcome result{expected.name, {}, {}};
    const int root_fd = dirfd(dirs.root.get());
    const int files_fd = dirfd(dirs.files.get());
    const auto stage_name = staging_name(root_fd, result.error);
    if (stage_name.empty()) {
        return result;
    }
    const auto finish_stage = [&] { unlinkat(root_fd, stage_name.c_str(), AT_REMOVEDIR); };
    const auto stage = open_confined_directory(root_fd, stage_name, result.error);
    if (!stage) {
        finish_stage();
        return result;
    }
    const int stage_fd = dirfd(stage.get());
    result.error = move_item(files_fd, expected.name, stage_fd, expected.name);
    if (result.error) {
        finish_stage();
        return result;
    }

    // Rename updates the staged root's ctime. Recheck its identity and contents,
    // including every descendant, before removing anything inside the staging area.
    const auto staged = inspect_tree(stage_fd, expected.name, expected.stamp.identity.device, result.error);
    if (staged && staged->stamp.same_content(expected.stamp) && staged->children == expected.children) {
        result.error = erase_tree(stage_fd, *staged, result.changed);
    } else if (!result.error) {
        result.error = sys_error(ESTALE);
    }

    if (result.error) {
        if (move_item(stage_fd, expected.name, files_fd, expected.name)) {
            result.changed = true;
            result.retained_path = root / stage_name / expected.name;
        } else if (result.changed) {
            result.retained_path = root / "files" / expected.name;
        }
    }
    finish_stage();
    return result;
}

struct PairedEntry {
    TrashItem item;
    Node payload;
    Signature metadata;
};

}  // namespace

namespace detail {
struct TrashSnapshot {
    fs::path root;
    std::array<Identity, 3> identity;
    std::vector<PairedEntry> entries;
};
}  // namespace detail

TrashPlan preview_trash(const fs::path& trash_root) {
    TrashPlan plan;
    const auto& root = trash_root;
    const auto dirs = open_trash(root, plan.issues_);
    if (!dirs) {
        return plan;
    }
    auto snapshot = std::make_shared<detail::TrashSnapshot>();
    snapshot->root = root;
    snapshot->identity = dirs.identity;
    auto names = detail::read_names(dirs.files.get(), root / "files", plan.issues_);
    std::ranges::sort(names);
    constexpr std::string_view suffix = ".trashinfo";
    for (const auto& info : detail::read_names(dirs.info.get(), root / "info", plan.issues_)) {
        const std::string_view filename(info);
        if (filename.ends_with(suffix) &&
            !std::ranges::binary_search(names, filename.substr(0, filename.size() - suffix.size()))) {
            detail::report(plan.issues_, root / "info" / info, ENOENT);
        }
    }
    for (const auto& name : detail::read_names(dirs.root.get(), root, plan.issues_)) {
        if (name.starts_with(".preen-trash-")) {
            detail::report(plan.issues_, root / name, ENOTEMPTY);
        }
    }
    for (const auto& name : names) {
        std::error_code error;
        const auto info_name = name + ".trashinfo";
        auto metadata = read_metadata(dirfd(dirs.info.get()), info_name, root, error);
        if (!metadata) {
            plan.issues_.push_back({root / "info" / info_name, error});
            continue;
        }
        auto node = inspect_tree(dirfd(dirs.files.get()), name, dirs.identity[1].device, error);
        if (!node) {
            plan.issues_.push_back({root / "files" / name, error});
            continue;
        }
        TrashItem item{name, std::move(metadata->original), std::move(metadata->date),
                       metadata->deleted_at, node->bytes};
        snapshot->entries.push_back({std::move(item), std::move(*node), metadata->stamp});
    }
    std::ranges::sort(snapshot->entries, [](const auto& a, const auto& b) {
        if (a.item.deleted_at != b.item.deleted_at) {
            return a.item.deleted_at > b.item.deleted_at;
        }
        return a.item.name.native() < b.item.name.native();
    });
    for (const auto& entry : snapshot->entries) {
        plan.items_.push_back(entry.item);
    }
    plan.snapshot_ = std::move(snapshot);
    return plan;
}

std::vector<std::size_t> trash_older_than(const TrashPlan& plan, unsigned days, std::time_t now) {
    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < plan.items().size(); ++i) {
        const auto deleted = plan.items()[i].deleted_at;
        if (deleted && std::difftime(now, *deleted) >= days * 86400.0) {
            selected.push_back(i);
        }
    }
    return selected;
}

std::vector<TrashOutcome> apply_trash(const TrashPlan& plan, TrashAction action,
                                     std::span<const std::size_t> selected) {
    std::vector<TrashOutcome> report;
    if (selected.empty() || !plan.snapshot_) {
        return report;
    }

    const auto& snapshot = *plan.snapshot_;
    std::vector<ScanIssue> issues;
    const auto dirs = open_trash(snapshot.root, issues);
    const auto root_error = !dirs ? issues.front().error :
        dirs.identity != snapshot.identity ? sys_error(ESTALE) : std::error_code{};
    const std::set<std::size_t> indexes(selected.begin(), selected.end());
    for (const auto index : indexes) {
        if (index >= snapshot.entries.size()) {
            report.push_back({{}, sys_error(EINVAL), {}});
            continue;
        }
        const auto& entry = snapshot.entries[index];
        const auto& name = entry.payload.name;
        if (root_error) {
            report.push_back({name, root_error, {}});
            continue;
        }

        const int info_fd = dirfd(dirs.info.get());
        const int files_fd = dirfd(dirs.files.get());
        const auto info_name = name + ".trashinfo";
        if (!matches_at(info_fd, info_name, entry.metadata)) {
            report.push_back({name, sys_error(ESTALE), {}});
            continue;
        }

        std::error_code error;
        const auto current = inspect_tree(files_fd, name, dirs.identity[1].device, error);
        if (!current || *current != entry.payload) {
            report.push_back({name, error ? error : sys_error(ESTALE), {}});
            continue;
        }

        TrashOutcome outcome{name, {}, {}};
        if (action == TrashAction::restore) {
            issues.clear();
            const auto destination = detail::open_root(entry.item.original.parent_path(), issues);
            if (!destination) {
                outcome.error = issues.front().error;
            } else {
                const int destination_fd = dirfd(destination.get());
                const auto destination_name = entry.item.original.filename().native();
                outcome.error = move_item(files_fd, name, destination_fd, destination_name);
                if (!outcome.error) {
                    outcome.changed = true;
                    if (!matches_at(destination_fd, destination_name, entry.payload.stamp, true)) {
                        outcome.error = sys_error(ESTALE);
                        if (move_item(destination_fd, destination_name, files_fd, name)) {
                            outcome.retained_path = entry.item.original;
                        } else {
                            outcome.changed = false;
                        }
                    }
                }
            }
        } else {
            outcome = erase_item(snapshot.root, dirs, entry.payload);
        }
        if (!outcome.error) {
            if (!matches_at(info_fd, info_name, entry.metadata)) {
                outcome.error = sys_error(ESTALE);
            } else if (unlinkat(info_fd, info_name.c_str(), 0) == -1) {
                outcome.error = sys_error(errno);
            }
            if (outcome.error) {
                outcome.retained_path = snapshot.root / "info" / info_name;
            }
        }
        report.push_back(std::move(outcome));
    }
    return report;
}

}  // namespace preen
