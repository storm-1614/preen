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
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <sqlite3.h>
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

bool same_index_entry(const LargeFile& left, const LargeFile& right) {
    return left.allocated_bytes == right.allocated_bytes && left.device == right.device &&
           left.inode == right.inode && left.size == right.size &&
           left.modified_seconds == right.modified_seconds &&
           left.modified_nanoseconds == right.modified_nanoseconds;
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


LargeFileResult filter_large_files(const LargeFileResult& source, const LargeFileFilter& filter) {
    LargeFileResult result = source;
    result.files.clear();
    result.matched_files = 0;
    const auto limit = filter.max_results == 0
                           ? std::numeric_limits<std::size_t>::max()
                           : filter.max_results;
    for (const auto& file : source.files) {
        if (file.allocated_bytes < filter.min_bytes || !accepted(filter, file.relative_path)) {
            continue;
        }
        ++result.matched_files;
        if (result.files.size() < limit) {
            result.files.push_back(file);
        }
    }
    return result;
}

namespace {

fs::path default_index_path() {
    if (const auto* value = std::getenv("XDG_CACHE_HOME"); value != nullptr) {
        const fs::path path(value);
        if (path.is_absolute()) {
            return path / "preen" / "large-files.sqlite3";
        }
    }
    if (const auto* home = std::getenv("HOME"); home != nullptr) {
        const fs::path path(home);
        if (path.is_absolute()) {
            return path / ".cache" / "preen" / "large-files.sqlite3";
        }
    }
    return {};
}

struct Database {
    sqlite3* handle = nullptr;
    ~Database() {
        if (handle != nullptr) {
            sqlite3_close(handle);
        }
    }
};

struct Statement {
    sqlite3_stmt* handle = nullptr;
    ~Statement() {
        if (handle != nullptr) {
            sqlite3_finalize(handle);
        }
    }
};

std::error_code database_error(sqlite3* db) {
    return {sqlite3_errcode(db), std::system_category()};
}

bool exec(sqlite3* db, const char* sql, std::error_code& error) {
    char* message = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &message) != SQLITE_OK) {
        error = database_error(db);
        sqlite3_free(message);
        return false;
    }
    return true;
}

bool open_database(const fs::path& path, bool writable, Database& database, std::error_code& error) {
    const int flags = writable ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE : SQLITE_OPEN_READONLY;
    if (sqlite3_open_v2(path.c_str(), &database.handle, flags, nullptr) != SQLITE_OK) {
        error = database_error(database.handle);
        return false;
    }
    sqlite3_busy_timeout(database.handle, 5000);
    return true;
}

bool create_schema(sqlite3* db, std::error_code& error) {
    return exec(db, R"SQL(
CREATE TABLE IF NOT EXISTS roots (
    root TEXT PRIMARY KEY,
    indexed_at INTEGER NOT NULL,
    visited INTEGER NOT NULL,
    files INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS files (
    root TEXT NOT NULL,
    relative_path TEXT NOT NULL,
    allocated_bytes INTEGER NOT NULL,
    device INTEGER NOT NULL,
    inode INTEGER NOT NULL,
    size INTEGER NOT NULL,
    modified_seconds INTEGER NOT NULL,
    modified_nanoseconds INTEGER NOT NULL,
    PRIMARY KEY (root, relative_path)
);
CREATE INDEX IF NOT EXISTS files_by_size
    ON files(root, allocated_bytes DESC, relative_path);
)SQL", error);
}

bool prepare(sqlite3* db, const char* sql, Statement& statement, std::error_code& error) {
    if (sqlite3_prepare_v2(db, sql, -1, &statement.handle, nullptr) != SQLITE_OK) {
        error = database_error(db);
        return false;
    }
    return true;
}

}  // namespace

LargeFileIndex::LargeFileIndex(fs::path database)
    : database_(database.empty() ? default_index_path() : std::move(database)) {}

std::optional<LargeFileResult> LargeFileIndex::load(const fs::path& root,
                                                    const LargeFileFilter& filter) const {
    if (database_.empty() || root.empty()) {
        return std::nullopt;
    }
    const auto root_key = root.lexically_normal();

    if (!cache_.loaded || cache_.root != root_key) {
        Database database;
        std::error_code error;
        if (!open_database(database_, false, database, error)) {
            return std::nullopt;
        }

        Statement roots;
        if (!prepare(database.handle,
                     "SELECT indexed_at, visited, files FROM roots WHERE root = ?", roots, error)) {
            return std::nullopt;
        }
        const auto key = root_key.native();
        sqlite3_bind_text(roots.handle, 1, key.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(roots.handle) != SQLITE_ROW) {
            return std::nullopt;
        }

        CachedIndex loaded;
        loaded.root = root_key;
        loaded.indexed_at = sqlite3_column_int64(roots.handle, 0);
        loaded.visited = static_cast<std::uint64_t>(sqlite3_column_int64(roots.handle, 1));
        loaded.indexed_files = static_cast<std::uint64_t>(sqlite3_column_int64(roots.handle, 2));

        Statement files;
        if (!prepare(database.handle,
                     "SELECT relative_path, allocated_bytes, device, inode, size, "
                     "modified_seconds, modified_nanoseconds "
                     "FROM files WHERE root = ? "
                     "ORDER BY allocated_bytes DESC, relative_path ASC",
                     files, error)) {
            return std::nullopt;
        }
        sqlite3_bind_text(files.handle, 1, key.c_str(), -1, SQLITE_TRANSIENT);
        for (;;) {
            const int step = sqlite3_step(files.handle);
            if (step == SQLITE_DONE) {
                break;
            }
            if (step != SQLITE_ROW) {
                return std::nullopt;
            }
            const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(files.handle, 0));
            if (text == nullptr) {
                continue;
            }
            LargeFile file;
            file.relative_path = text;
            file.path = root / file.relative_path;
            file.allocated_bytes = static_cast<std::uint64_t>(sqlite3_column_int64(files.handle, 1));
            file.device = static_cast<std::uintmax_t>(sqlite3_column_int64(files.handle, 2));
            file.inode = static_cast<std::uintmax_t>(sqlite3_column_int64(files.handle, 3));
            file.size = sqlite3_column_int64(files.handle, 4);
            file.modified_seconds = sqlite3_column_int64(files.handle, 5);
            file.modified_nanoseconds = sqlite3_column_int64(files.handle, 6);
            loaded.files.push_back(std::move(file));
        }
        loaded.indexed_files = loaded.files.size();
        loaded.loaded = true;
        cache_ = std::move(loaded);
    }

    LargeFileResult all;
    all.files = cache_.files;
    all.visited = cache_.visited;
    all.from_index = true;
    all.indexed_at = cache_.indexed_at;
    all.indexed_files = cache_.indexed_files;
    return filter_large_files(all, filter);
}

bool LargeFileIndex::save(const fs::path& root, const LargeFileResult& result,
                          std::error_code& error) const {
    error.clear();
    last_changes_ = {};
    if (database_.empty() || root.empty()) {
        error = error_code_from(EINVAL);
        return false;
    }
    const auto root_key_path = root.lexically_normal();
    const auto indexed_at = static_cast<std::int64_t>(std::time(nullptr));

    // Update the in-memory cache with a delta, keeping unchanged entries as-is.
    if (!cache_.loaded || cache_.root != root_key_path) {
        cache_.files = result.files;
        cache_.loaded = true;
    } else {
        std::map<std::string, std::size_t> positions;
        std::set<fs::path> incoming;
        cache_.files.reserve(std::max(cache_.files.size(), result.files.size()));
        for (std::size_t i = 0; i < cache_.files.size(); ++i) {
            positions[cache_.files[i].relative_path.native()] = i;
        }
        for (const auto& file : result.files) {
            const auto key = file.relative_path.native();
            incoming.insert(file.relative_path);
            const auto found = positions.find(key);
            if (found == positions.end()) {
                cache_.files.push_back(file);
            } else if (!same_index_entry(cache_.files[found->second], file)) {
                cache_.files[found->second] = file;
            }
        }
        std::erase_if(cache_.files, [&](const auto& file) {
            return !incoming.contains(file.relative_path);
        });
        std::ranges::sort(cache_.files, [](const auto& left, const auto& right) {
            if (left.allocated_bytes != right.allocated_bytes) {
                return left.allocated_bytes > right.allocated_bytes;
            }
            return left.relative_path < right.relative_path;
        });
    }
    cache_.root = root_key_path;
    cache_.visited = result.visited;
    cache_.indexed_files = result.files.size();
    cache_.indexed_at = indexed_at;

    if (database_.has_parent_path()) {
        std::error_code directory_error;
        fs::create_directories(database_.parent_path(), directory_error);
        if (directory_error) {
            error = directory_error;
            return false;
        }
    }

    Database database;
    if (!open_database(database_, true, database, error) || !create_schema(database.handle, error)) {
        return false;
    }
    if (!exec(database.handle, "BEGIN IMMEDIATE", error)) {
        return false;
    }
    const auto rollback = [&] {
        std::error_code ignored;
        exec(database.handle, "ROLLBACK", ignored);
    };

    const auto root_key = root_key_path.native();
    std::map<std::string, LargeFile> existing;
    {
        Statement rows;
        if (!prepare(database.handle,
                     "SELECT relative_path, allocated_bytes, device, inode, size, "
                     "modified_seconds, modified_nanoseconds FROM files WHERE root = ?",
                     rows, error)) {
            rollback();
            return false;
        }
        sqlite3_bind_text(rows.handle, 1, root_key.c_str(), -1, SQLITE_TRANSIENT);
        for (;;) {
            const int step = sqlite3_step(rows.handle);
            if (step == SQLITE_DONE) {
                break;
            }
            if (step != SQLITE_ROW) {
                error = database_error(database.handle);
                rollback();
                return false;
            }
            const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(rows.handle, 0));
            if (text == nullptr) {
                continue;
            }
            LargeFile file;
            file.relative_path = text;
            file.path = root / file.relative_path;
            file.allocated_bytes = static_cast<std::uint64_t>(sqlite3_column_int64(rows.handle, 1));
            file.device = static_cast<std::uintmax_t>(sqlite3_column_int64(rows.handle, 2));
            file.inode = static_cast<std::uintmax_t>(sqlite3_column_int64(rows.handle, 3));
            file.size = sqlite3_column_int64(rows.handle, 4);
            file.modified_seconds = sqlite3_column_int64(rows.handle, 5);
            file.modified_nanoseconds = sqlite3_column_int64(rows.handle, 6);
            existing[file.relative_path.native()] = std::move(file);
        }
    }

    Statement upsert;
    if (!prepare(database.handle,
                 "INSERT INTO files(root, relative_path, allocated_bytes, device, inode, size, "
                 "modified_seconds, modified_nanoseconds) VALUES(?, ?, ?, ?, ?, ?, ?, ?) "
                 "ON CONFLICT(root, relative_path) DO UPDATE SET "
                 "allocated_bytes = excluded.allocated_bytes, device = excluded.device, "
                 "inode = excluded.inode, size = excluded.size, "
                 "modified_seconds = excluded.modified_seconds, "
                 "modified_nanoseconds = excluded.modified_nanoseconds",
                 upsert, error)) {
        rollback();
        return false;
    }
    std::set<std::string> seen;
    for (const auto& file : result.files) {
        const auto relative = file.relative_path.native();
        seen.insert(relative);
        const auto found = existing.find(relative);
        if (found != existing.end() && same_index_entry(found->second, file)) {
            continue;
        }
        if (found == existing.end()) {
            ++last_changes_.added;
        } else {
            ++last_changes_.updated;
        }
        sqlite3_bind_text(upsert.handle, 1, root_key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(upsert.handle, 2, relative.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(upsert.handle, 3, static_cast<sqlite3_int64>(file.allocated_bytes));
        sqlite3_bind_int64(upsert.handle, 4, static_cast<sqlite3_int64>(file.device));
        sqlite3_bind_int64(upsert.handle, 5, static_cast<sqlite3_int64>(file.inode));
        sqlite3_bind_int64(upsert.handle, 6, static_cast<sqlite3_int64>(file.size));
        sqlite3_bind_int64(upsert.handle, 7, static_cast<sqlite3_int64>(file.modified_seconds));
        sqlite3_bind_int64(upsert.handle, 8, static_cast<sqlite3_int64>(file.modified_nanoseconds));
        if (sqlite3_step(upsert.handle) != SQLITE_DONE) {
            error = database_error(database.handle);
            rollback();
            return false;
        }
        sqlite3_reset(upsert.handle);
        sqlite3_clear_bindings(upsert.handle);
    }

    Statement erase;
    if (!prepare(database.handle, "DELETE FROM files WHERE root = ? AND relative_path = ?",
                 erase, error)) {
        rollback();
        return false;
    }
    for (const auto& [relative, file] : existing) {
        if (seen.contains(relative)) {
            continue;
        }
        ++last_changes_.removed;
        sqlite3_bind_text(erase.handle, 1, root_key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(erase.handle, 2, relative.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(erase.handle) != SQLITE_DONE) {
            error = database_error(database.handle);
            rollback();
            return false;
        }
        sqlite3_reset(erase.handle);
        sqlite3_clear_bindings(erase.handle);
    }

    Statement roots;
    if (!prepare(database.handle,
                 "INSERT INTO roots(root, indexed_at, visited, files) VALUES(?, ?, ?, ?) "
                 "ON CONFLICT(root) DO UPDATE SET indexed_at = excluded.indexed_at, "
                 "visited = excluded.visited, files = excluded.files",
                 roots, error)) {
        rollback();
        return false;
    }
    sqlite3_bind_text(roots.handle, 1, root_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(roots.handle, 2, static_cast<sqlite3_int64>(indexed_at));
    sqlite3_bind_int64(roots.handle, 3, static_cast<sqlite3_int64>(result.visited));
    sqlite3_bind_int64(roots.handle, 4, static_cast<sqlite3_int64>(result.files.size()));
    if (sqlite3_step(roots.handle) != SQLITE_DONE) {
        error = database_error(database.handle);
        rollback();
        return false;
    }

    if (!exec(database.handle, "COMMIT", error)) {
        rollback();
        return false;
    }
    return true;
}

bool LargeFileIndex::remove(const fs::path& root, std::span<const fs::path> relative_paths,
                            std::error_code& error) const {
    error.clear();
    if (database_.empty() || root.empty() || relative_paths.empty()) {
        return true;
    }
    if (cache_.loaded && cache_.root == root.lexically_normal()) {
        const std::set<fs::path> removed(relative_paths.begin(), relative_paths.end());
        std::erase_if(cache_.files, [&](const auto& file) {
            return removed.contains(file.relative_path);
        });
        cache_.indexed_files = cache_.files.size();
    }
    Database database;
    if (!open_database(database_, true, database, error)) {
        return false;
    }
    if (!exec(database.handle, "BEGIN IMMEDIATE", error)) {
        return false;
    }
    const auto rollback = [&] {
        std::error_code ignored;
        exec(database.handle, "ROLLBACK", ignored);
    };
    Statement remove;
    if (!prepare(database.handle, "DELETE FROM files WHERE root = ? AND relative_path = ?",
                 remove, error)) {
        rollback();
        return false;
    }
    const auto root_key = root.lexically_normal().native();
    for (const auto& relative : relative_paths) {
        sqlite3_bind_text(remove.handle, 1, root_key.c_str(), -1, SQLITE_TRANSIENT);
        const auto text = relative.native();
        sqlite3_bind_text(remove.handle, 2, text.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(remove.handle) != SQLITE_DONE) {
            error = database_error(database.handle);
            rollback();
            return false;
        }
        sqlite3_reset(remove.handle);
        sqlite3_clear_bindings(remove.handle);
    }
    Statement update;
    if (!prepare(database.handle,
                 "UPDATE roots SET files = (SELECT COUNT(*) FROM files WHERE root = ?) "
                 "WHERE root = ?", update, error)) {
        rollback();
        return false;
    }
    sqlite3_bind_text(update.handle, 1, root_key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(update.handle, 2, root_key.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(update.handle) != SQLITE_DONE) {
        error = database_error(database.handle);
        rollback();
        return false;
    }
    if (!exec(database.handle, "COMMIT", error)) {
        rollback();
        return false;
    }
    return true;
}


LargeFileIndex& shared_large_file_index() {
    static LargeFileIndex index;
    return index;
}

}  // namespace preen
