#include "clipse_images.hpp"
#include "linux_directory.hpp"
#include "preen/app_cleanup.hpp"
#include "preen/i18n.hpp"

#include <cstdio>
#include <memory>
#include <set>
#include <sqlite3.h>

namespace preen {
namespace {

namespace fs = std::filesystem;

std::optional<std::string> read_json(int directory, const char* name) {
    const int fd = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd == -1) {
        return std::nullopt;
    }
    const auto close_file = [](std::FILE* file) { std::fclose(file); };
    const std::unique_ptr<std::FILE, decltype(close_file)> file(fdopen(fd, "rb"), close_file);
    if (!file) {
        close(fd);
        return std::nullopt;
    }
    struct stat before {}, after {};
    constexpr off_t max_json_bytes = 64 * 1024 * 1024;
    if (fstat(fd, &before) != 0 || !S_ISREG(before.st_mode) || before.st_uid != geteuid() ||
        before.st_size <= 0 || before.st_size > max_json_bytes) {
        return std::nullopt;
    }
    std::string data(static_cast<std::size_t>(before.st_size), '\0');
    if (std::fread(data.data(), 1, data.size(), file.get()) != data.size() ||
        fstatat(directory, name, &after, AT_SYMLINK_NOFOLLOW) != 0 ||
        before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
        before.st_size != after.st_size || before.st_ctim.tv_sec != after.st_ctim.tv_sec ||
        before.st_ctim.tv_nsec != after.st_ctim.tv_nsec || data.find('\0') != data.npos) {
        return std::nullopt;
    }
    return data;
}

// SQL text is fixed; JSON is always bound as input data. SQL NULL denotes an
// invalid document or malformed entry, distinct from the Clipse string "null".
std::optional<std::vector<std::string>> json_rows(sqlite3* db, const char* sql,
                                                 const std::string& input) {
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(raw, sqlite3_finalize);
    if (sqlite3_bind_text(stmt.get(), 1, input.data(), static_cast<int>(input.size()),
                          SQLITE_STATIC) != SQLITE_OK) {
        return std::nullopt;
    }
    std::vector<std::string> result;
    int status;
    while ((status = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        if (sqlite3_column_type(stmt.get(), 0) != SQLITE_TEXT) {
            return std::nullopt;
        }
        const auto* value = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
        if (value == nullptr) {
            return std::nullopt;
        }
        result.emplace_back(value, static_cast<std::size_t>(sqlite3_column_bytes(stmt.get(), 0)));
        if (result.back().find('\0') != std::string::npos) {
            return std::nullopt;
        }
    }
    return status == SQLITE_DONE ? std::make_optional(std::move(result)) : std::nullopt;
}

std::optional<std::set<fs::path>> clipboard_images(const fs::path& folder) {
    std::vector<ScanIssue> issues;
    const auto dir = detail::open_root(folder, issues);
    if (!dir) {
        return std::nullopt;
    }
    const auto config = read_json(dirfd(dir.get()), "config.json");
    const auto history = read_json(dirfd(dir.get()), "clipboard_history.json");
    if (!config || !history) {
        return std::nullopt;
    }
    sqlite3* raw = nullptr;
    const int opened = sqlite3_open(":memory:", &raw);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    if (opened != SQLITE_OK) {
        return std::nullopt;
    }
    const auto locations = json_rows(db.get(), R"sql(
        SELECT NULL WHERE json_type(?1) <> 'object'
        UNION ALL
        SELECT CASE WHEN type = 'text' THEN lower(key) || ':' || value END
        FROM json_each(?1) WHERE lower(key) IN ('historyfile', 'tempdir')
    )sql", *config);
    if (!locations) {
        return std::nullopt;
    }
    for (const auto& location : *locations) {
        const auto separator = location.find(':');
        const fs::path path = location.substr(separator + 1);
        const auto expected = location.starts_with("historyfile:") ? "clipboard_history.json" : "tmp_files";
        if (path.empty() || (folder / path).lexically_normal() != folder / expected) {
            return std::nullopt;
        }
    }

    const auto paths = json_rows(db.get(), R"sql(
        SELECT NULL WHERE json_type(?1) <> 'object'
            OR json_type(?1, '$.clipboardHistory') IS NOT 'array'
            OR (SELECT count(*) FROM json_each(?1) WHERE lower(key) = 'clipboardhistory') <> 1
        UNION ALL
        SELECT CASE WHEN item.type = 'object' THEN (
            SELECT CASE WHEN count(*) = 1 AND max(field.type) = 'text' THEN max(field.value) END
            FROM json_each(item.value) AS field WHERE lower(field.key) = 'filepath'
        ) END FROM json_each(?1, '$.clipboardHistory') AS item
    )sql", *history);
    if (!paths) {
        return std::nullopt;
    }
    std::set<fs::path> referenced;
    for (const auto& path : *paths) {
        // Match by basename to also protect history written with relative paths
        // or before the Clipse configuration directory moved.
        if (path != "null" && !path.empty()) {
            referenced.insert(fs::path(path).filename());
        }
    }
    return referenced;
}

bool old_unreferenced_image(const fs::path& folder, const fs::path& name,
                            const std::set<fs::path>& referenced, std::time_t cutoff) {
    struct stat info {};
    return !referenced.contains(name) && lstat((folder / name).c_str(), &info) == 0 &&
           S_ISREG(info.st_mode) && info.st_uid == geteuid() && info.st_nlink == 1 &&
           info.st_mtim.tv_sec < cutoff;
}

std::time_t cutoff_time(std::time_t now, unsigned retention_days) {
    return now - static_cast<std::time_t>(retention_days) * 24 * 60 * 60;
}

}  // namespace

ClipseImagePlan preview_clipse_images(const fs::path& folder, unsigned retention_days,
                                     std::time_t now) {
    ClipseImagePlan plan;
    plan.retention_days = retention_days;
    const auto images = folder / "tmp_files";
    CleanupRules rules{};
    CacheFileRule rule;
    rule.root = ".";
    rule.directories = {DirectoryPattern{}};
    rule.file_pattern = std::regex(R"(.+\.(png|jpe?g|gif|webp|bmp|tiff?))", std::regex::icase);
    rules.files.push_back(std::move(rule));
    plan.files = preview_user_cache(images, rules);
    if (!plan.files.issues().empty() &&
        plan.files.issues().front().error != std::errc::no_such_file_or_directory) {
        plan.error = tr("log.clipboard_images_unreadable");
        return plan;
    }
    if (plan.files.candidates().empty()) {
        return plan;
    }
    const auto referenced = clipboard_images(folder);
    if (!referenced) {
        plan.error = tr("log.clipboard_history_unreadable");
        return plan;
    }
    const auto cutoff = cutoff_time(now, retention_days);
    const auto& candidates = plan.files.candidates();
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        if (old_unreferenced_image(images, candidates[index].relative_path, *referenced, cutoff)) {
            plan.eligible.push_back(index);
            plan.bytes += candidates[index].estimated_bytes;
        }
    }
    return plan;
}

CleanupReport clean_clipse_images(const fs::path& folder, const ClipseImagePlan& plan,
                                  std::time_t now, std::string& error) {
    if (plan.eligible.empty()) {
        return {};
    }
    if (app_is_running({"clipse"})) {
        error = tr("log.clipboard_running");
        return {};
    }
    const auto referenced = clipboard_images(folder);
    if (!referenced) {
        error = tr("log.clipboard_history_unreadable");
        return {};
    }
    const auto cutoff = cutoff_time(now, plan.retention_days);
    const auto images = folder / "tmp_files";
    auto eligible = plan.eligible;
    std::erase_if(eligible, [&](std::size_t index) {
        return !old_unreferenced_image(images, plan.files.candidates()[index].relative_path,
                                       *referenced, cutoff);
    });
    if (app_is_running({"clipse"})) {
        error = tr("log.clipboard_running");
        return {};
    }
    return clean_user_cache(plan.files, eligible);
}

}  // namespace preen
