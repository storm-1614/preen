#include "preen/log_cleanup.hpp"
#include "preen/i18n.hpp"
#include "preen/process.hpp"
#include "clipse_images.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <locale.h>
#include <map>
#include <optional>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace preen {
namespace {

namespace fs = std::filesystem;

std::string error_message(int error) {
    return std::error_code(error, std::generic_category()).message();
}

std::string first_line(std::string_view text) {
    return std::string(text.substr(0, text.find('\n')));
}

bool valid_days(unsigned days) {
    return days != 0 && days <= LogFileRule::max_retention_days;
}

bool compressed_log(const fs::path& path) {
    const auto extension = path.extension().string();
    return extension == ".gz" || extension == ".xz" || extension == ".zst" ||
           extension == ".bz2" || extension == ".zip" || extension == ".journal";
}

bool escapes_root(const fs::path& relative) {
    return relative.empty() || *relative.begin() == "..";
}

bool config_rule_matches_folder(const LogFileRule& rule, const fs::path& folder) {
    return rule.user_config && !folder.empty() && rule.root == folder;
}

#if defined(__GLIBC__)
locale_t c_time_locale() {
    static const locale_t locale = newlocale(LC_TIME_MASK, "C", nullptr);
    return locale;
}
#endif

// Parses one captured timestamp. A format without a year is interpreted as the
// current year, with a one-year rollback when that would place the entry in the
// future; this handles December/January log rotation without a year field.
std::optional<std::time_t> parse_timestamp(std::string_view text, const LogFileRule& rule,
                                           std::time_t now) {
    std::tm time{};
#if defined(__GLIBC__)
    char* end = nullptr;
    if (const auto locale = c_time_locale(); locale != static_cast<locale_t>(0)) {
        end = strptime_l(text.data(), rule.timestamp_format.c_str(), &time, locale);
    } else {
        end = strptime(text.data(), rule.timestamp_format.c_str(), &time);
    }
#else
    char* end = strptime(text.data(), rule.timestamp_format.c_str(), &time);
#endif
    if (end == nullptr) {
        return std::nullopt;
    }
    // Some logs add a fractional second after a whole-second format. Ignore
    // it only when it is a pure fraction, not arbitrary trailing text.
    if (*end == '.' || *end == ',') {
        ++end;
        while (*end >= '0' && *end <= '9') {
            ++end;
        }
    }
    if (*end != '\0') {
        return std::nullopt;
    }

    if (rule.yearless) {
        std::tm current{};
        if (localtime_r(&now, &current) == nullptr) {
            return std::nullopt;
        }
        time.tm_year = current.tm_year;
    }
    time.tm_isdst = -1;

    const auto to_epoch = [&]() -> std::time_t {
        if (rule.has_zone) {
#if defined(__GLIBC__)
            const auto epoch = timegm(&time);
            if (epoch == static_cast<std::time_t>(-1)) {
                return epoch;
            }
            return epoch - time.tm_gmtoff;
#else
            return timegm(&time);
#endif
        }
        return mktime(&time);
    };

    auto epoch = to_epoch();
    if (epoch == static_cast<std::time_t>(-1)) {
        return std::nullopt;
    }
    if (rule.yearless && epoch > now + 24 * 60 * 60) {
        --time.tm_year;
        epoch = to_epoch();
        if (epoch == static_cast<std::time_t>(-1)) {
            return std::nullopt;
        }
    }
    return epoch;
}

// Reads a file line by line without assuming the whole log fits in memory.
struct LineReader {
    explicit LineReader(int descriptor) : fd(descriptor) {}

    int fd = -1;
    std::string buffer;
    std::uint64_t buffer_start = 0;
    std::size_t position = 0;
    bool eof = false;
    int error = 0;

    bool next(std::string& line, std::uint64_t& start) {
        for (;;) {
            const auto newline = buffer.find('\n', position);
            if (newline != std::string::npos) {
                start = buffer_start + position;
                line.assign(buffer, position, newline - position);
                position = newline + 1;
                return true;
            }
            if (eof) {
                if (position < buffer.size()) {
                    start = buffer_start + position;
                    line.assign(buffer, position, std::string::npos);
                    position = buffer.size();
                    return true;
                }
                return false;
            }
            if (position > 0) {
                buffer.erase(0, position);
                buffer_start += position;
                position = 0;
            }
            char chunk[64 * 1024];
            ssize_t count = -1;
            do {
                count = read(fd, chunk, sizeof chunk);
            } while (count < 0 && errno == EINTR);
            if (count < 0) {
                error = errno;
                return false;
            }
            if (count == 0) {
                eof = true;
                continue;
            }
            buffer.append(chunk, static_cast<std::size_t>(count));
        }
    }
};

struct Analysis {
    std::uint64_t size = 0;
    std::uint64_t keep_prefix = 0;
    std::uint64_t truncate_offset = 0;
    std::uint64_t removed = 0;
    std::time_t modified_at = 0;
    std::string error;
};

Analysis analyze_fd(int fd, const LogFileRule& rule, unsigned days, std::time_t now) {
    Analysis result;
    struct stat info {};
    if (fstat(fd, &info) == -1) {
        result.error = trf("log.stat_failed", error_message(errno));
        return result;
    }
    if (!S_ISREG(info.st_mode)) {
        result.error = tr("log.not_regular");
        return result;
    }
    if (info.st_nlink != 1) {
        result.error = tr("log.hardlink");
        return result;
    }
    result.size = static_cast<std::uint64_t>(info.st_size);
    result.modified_at = info.st_mtime;
    if (rule.user_config && info.st_uid != geteuid()) {
        result.error = tr("log.user_owner");
        return result;
    }

    const auto retention = rule.retention_days.value_or(days);
    const auto cutoff = now - static_cast<std::time_t>(retention) * 24 * 60 * 60;
    LineReader reader(fd);
    std::string line;
    std::uint64_t start = 0;
    bool header_done = false;
    bool saw_old = false;
    bool saw_new = false;
    bool out_of_order = false;
    bool boundary_found = false;

    while (reader.next(line, start)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::smatch match;
        if (!std::regex_search(line, match, rule.timestamp) || match.size() < 2) {
            continue;
        }
        const auto timestamp = parse_timestamp(match[1].str(), rule, now);
        if (!timestamp) {
            continue;
        }
        if (!header_done) {
            // Anything before the first timestamp is a header and is kept.
            result.keep_prefix = start;
            header_done = true;
        }
        if (*timestamp < cutoff) {
            saw_old = true;
            if (saw_new) {
                out_of_order = true;
            }
        } else {
            saw_new = true;
            if (saw_old) {
                result.truncate_offset = start;
                boundary_found = true;
                break;
            }
        }
    }

    if (reader.error != 0) {
        result.error = trf("log.read_failed", error_message(reader.error));
        return result;
    }
    if (!header_done || out_of_order) {
        result.truncate_offset = 0;
        result.removed = 0;
        return result;
    }
    if (!boundary_found) {
        result.truncate_offset = saw_old ? result.size : 0;
    }
    if (result.truncate_offset > result.keep_prefix) {
        result.removed = result.truncate_offset - result.keep_prefix;
    }
    return result;
}

Analysis analyze_path(const fs::path& path, const LogFileRule& rule, unsigned days,
                      std::time_t now, int& fd) {
    fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd == -1) {
        Analysis result;
        result.error = trf("log.open_failed", path.native(), error_message(errno));
        return result;
    }
    auto result = analyze_fd(fd, rule, days, now);
    close(fd);
    fd = -1;
    return result;
}

bool write_all(int fd, const char* data, std::size_t size, std::uint64_t offset,
               std::string& error) {
    while (size > 0) {
        ssize_t count = -1;
        do {
            count = pwrite(fd, data, size, static_cast<off_t>(offset));
        } while (count < 0 && errno == EINTR);
        if (count < 0) {
            error = trf("log.write_failed", error_message(errno));
            return false;
        }
        if (count == 0) {
            error = tr("log.write_failed_zero");
            return false;
        }
        data += count;
        size -= static_cast<std::size_t>(count);
        offset += static_cast<std::uint64_t>(count);
    }
    return true;
}

std::uint64_t size_of_file(const fs::path& path) {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    return error ? 0 : static_cast<std::uint64_t>(size);
}

}  // namespace

bool log_file_matches_rule(const LogFileRule& rule, const fs::path& path, std::string& error) {
    if (!path.is_absolute() || path != path.lexically_normal()) {
        error = tr("log.bad_path");
        return false;
    }
    if (!rule.root.is_absolute() || rule.root != rule.root.lexically_normal()) {
        error = tr("log.bad_rule");
        return false;
    }
    const auto relative = path.lexically_relative(rule.root);
    if (escapes_root(relative)) {
        error = tr("log.outside_root");
        return false;
    }
    const auto relative_text = relative.generic_string();
    if (!std::ranges::any_of(rule.files, [&](const auto& pattern) {
            return std::regex_match(relative_text, pattern);
        })) {
        error = tr("log.no_match");
        return false;
    }

    struct stat info {};
    if (lstat(path.c_str(), &info) == -1) {
        error = trf("log.stat_failed", error_message(errno));
        return false;
    }
    if (!S_ISREG(info.st_mode)) {
        error = tr("log.not_regular");
        return false;
    }
    if (info.st_nlink != 1) {
        error = tr("log.hardlink");
        return false;
    }
    if (rule.user_config && info.st_uid != geteuid()) {
        error = tr("log.user_owner");
        return false;
    }

    std::error_code fs_error;
    const auto canonical_root = fs::weakly_canonical(rule.root, fs_error);
    if (fs_error) {
        error = trf("log.root_unreadable", rule.root.native(), fs_error.message());
        return false;
    }
    const auto canonical_parent = fs::weakly_canonical(path.parent_path(), fs_error);
    if (fs_error) {
        error = trf("log.parent_unreadable", path.parent_path().native(), fs_error.message());
        return false;
    }
    if (escapes_root(canonical_parent.lexically_relative(canonical_root))) {
        error = tr("log.outside_root");
        return false;
    }
    return true;
}

bool has_config_log_rules(const fs::path& folder) {
    const auto normalized = folder.lexically_normal();
    return std::ranges::any_of(default_cleanup_rules().logs, [&](const auto& rule) {
        return config_rule_matches_folder(rule, normalized);
    });
}

LogPlan preview_logs(LogPolicy policy, std::time_t now) {
    return preview_logs(default_cleanup_rules(), policy, now);
}

LogPlan preview_logs(const CleanupRules& rules, LogPolicy policy, std::time_t now) {
    LogPlan plan;
    plan.policy = policy;
    if (!valid_days(policy.days)) {
        plan.error = tr("log.bad_days");
        return plan;
    }

    const auto folder = policy.config_folder.lexically_normal();
    const bool system_logs = folder.empty();
    plan.adjustable_retention = system_logs;
    std::map<fs::path, std::vector<const LogFileRule*>> by_root;
    for (const auto& rule : rules.logs) {
        if (system_logs ? !rule.user_config : config_rule_matches_folder(rule, folder)) {
            by_root[rule.root].push_back(&rule);
            plan.adjustable_retention |= !rule.retention_days.has_value();
            if (rule.clipse_orphan_images && rule.user_config && rule.retention_days &&
                !plan.clipse_images) {
                plan.clipse_images = preview_clipse_images(rule.root, *rule.retention_days, now);
                plan.total_bytes += plan.clipse_images->bytes;
                plan.estimated_bytes += plan.clipse_images->bytes;
            }
        }
    }
    if (by_root.empty()) {
        plan.error = tr("log.no_rules");
        return plan;
    }

    std::map<fs::path, LogFile> found;
    for (const auto& [root, root_rules] : by_root) {
        std::error_code error;
        if (!fs::is_directory(root, error)) {
            continue;
        }
        fs::recursive_directory_iterator iterator(
            root, fs::directory_options::skip_permission_denied, error);
        const fs::recursive_directory_iterator end;
        while (!error && iterator != end) {
            const auto& entry = *iterator;
            std::error_code entry_error;
            const auto status = entry.symlink_status(entry_error);
            if (entry_error) {
                iterator.increment(error);
                continue;
            }
            if (fs::is_directory(status)) {
                const auto name = entry.path().filename();
                if (name == "journal" || name == "private") {
                    iterator.disable_recursion_pending();
                }
            } else if (fs::is_regular_file(status) && !compressed_log(entry.path())) {
                const auto relative = entry.path().lexically_relative(root);
                if (!escapes_root(relative)) {
                    const auto relative_text = relative.generic_string();
                    const LogFileRule* matched = nullptr;
                    for (const auto* rule : root_rules) {
                        if (std::ranges::any_of(rule->files, [&](const auto& pattern) {
                                return std::regex_match(relative_text, pattern);
                            })) {
                            matched = rule;
                            break;
                        }
                    }
                    if (matched != nullptr && !found.contains(entry.path())) {
                        LogFile file;
                        file.rule = *matched;
                        file.path = entry.path();
                        std::string match_error;
                        if (!log_file_matches_rule(*matched, entry.path(), match_error)) {
                            file.error = std::move(match_error);
                            file.bytes = size_of_file(entry.path());
                        } else {
                            int fd = -1;
                            auto analysis = analyze_path(entry.path(), *matched, policy.days, now, fd);
                            file.bytes = analysis.size;
                            file.reclaimable_bytes = analysis.removed;
                            file.modified_at = analysis.modified_at;
                            file.error = std::move(analysis.error);
                        }
                        found.emplace(file.path, std::move(file));
                    }
                }
            }
            iterator.increment(error);
        }
    }

    for (auto& entry : found) {
        auto& file = entry.second;
        plan.total_bytes += file.bytes;
        plan.estimated_bytes += file.reclaimable_bytes;
        plan.files.push_back(std::move(file));
    }
    return plan;
}

LogTruncateResult truncate_log_file(const fs::path& path, const LogFileRule& rule, unsigned days,
                                    std::time_t now) {
    LogTruncateResult result;
    if (!valid_days(days)) {
        result.error = tr("log.bad_days");
        return result;
    }

    if (rule.user_config && !log_file_matches_rule(rule, path, result.error)) {
        return result;
    }
    int fd = open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd == -1) {
        result.error = trf("log.open_failed", path.native(), error_message(errno));
        return result;
    }
    const auto close_fd = [&] {
        close(fd);
        fd = -1;
    };

    if (flock(fd, LOCK_EX | LOCK_NB) == -1) {
        result.error = trf("log.busy", path.native(), error_message(errno));
        close_fd();
        return result;
    }

    auto analysis = analyze_fd(fd, rule, days, now);
    result.before_bytes = analysis.size;
    result.after_bytes = analysis.size;
    if (!analysis.error.empty()) {
        result.error = std::move(analysis.error);
        flock(fd, LOCK_UN);
        close_fd();
        return result;
    }
    if (analysis.removed == 0 || analysis.keep_prefix > analysis.truncate_offset ||
        analysis.truncate_offset > analysis.size) {
        flock(fd, LOCK_UN);
        close_fd();
        return result;
    }

    std::vector<char> buffer(64 * 1024);
    std::uint64_t source = analysis.truncate_offset;
    std::uint64_t destination = analysis.keep_prefix;
    std::uint64_t source_end = analysis.size;
    std::string write_error;
    for (int pass = 0; pass < 8; ++pass) {
        while (source < source_end) {
            const auto chunk = static_cast<std::size_t>(
                std::min<std::uint64_t>(buffer.size(), source_end - source));
            ssize_t count = -1;
            do {
                count = pread(fd, buffer.data(), chunk, static_cast<off_t>(source));
            } while (count < 0 && errno == EINTR);
            if (count < 0) {
                write_error = trf("log.read_failed", error_message(errno));
                break;
            }
            if (count == 0) {
                break;
            }
            if (!write_all(fd, buffer.data(), static_cast<std::size_t>(count), destination,
                           write_error)) {
                break;
            }
            source += static_cast<std::uint64_t>(count);
            destination += static_cast<std::uint64_t>(count);
        }
        if (!write_error.empty()) {
            break;
        }
        struct stat current {};
        if (fstat(fd, &current) == -1) {
            write_error = trf("log.stat_failed", error_message(errno));
            break;
        }
        if (static_cast<std::uint64_t>(current.st_size) <= source_end) {
            break;
        }
        // A writer appended while we were copying. Keep that tail too instead
        // of letting ftruncate discard it.
        source_end = static_cast<std::uint64_t>(current.st_size);
    }

    if (!write_error.empty()) {
        result.error = std::move(write_error);
        flock(fd, LOCK_UN);
        close_fd();
        return result;
    }
    if (ftruncate(fd, static_cast<off_t>(destination)) == -1) {
        result.error = trf("log.truncate_failed", error_message(errno));
        flock(fd, LOCK_UN);
        close_fd();
        return result;
    }
    if (fsync(fd) == -1) {
        result.error = trf("log.sync_failed", error_message(errno));
        flock(fd, LOCK_UN);
        close_fd();
        return result;
    }

    result.changed = true;
    result.after_bytes = destination;
    result.removed_bytes = analysis.removed;
    flock(fd, LOCK_UN);
    close_fd();
    return result;
}

std::vector<std::string> log_helper_arguments(const LogFile& file, unsigned days) {
    return {
        log_helper_path().native(), "--truncate", "--rule", file.rule.id,
        "--file", file.path.native(), "--days", std::to_string(days),
        "--rules-dir", default_rules_directory().native()
    };
}

LogCleanupReport clean_logs(const LogPlan& confirmed, const LogRunner& run, std::time_t now) {
    LogCleanupReport report;
    if (!confirmed.error.empty()) {
        report.error = confirmed.error;
        return report;
    }
    if (!valid_days(confirmed.policy.days)) {
        report.error = tr("log.bad_days");
        return report;
    }

    for (const auto& file : confirmed.files) {
        report.before_bytes += file.bytes;
    }
    if (confirmed.estimated_bytes == 0 && confirmed.image_count() == 0) {
        report.after_bytes = report.before_bytes;
        report.state = LogCleanupState::nothing_to_do;
        return report;
    }

    std::string first_error;
    for (const auto& file : confirmed.files) {
        if (file.reclaimable_bytes == 0) {
            ++report.skipped_files;
            continue;
        }
        if (!file.error.empty()) {
            if (first_error.empty()) {
                first_error = trf("log.file_error", file.path.native(), file.error);
            }
            ++report.skipped_files;
            continue;
        }

        if (access(file.path.c_str(), W_OK) == 0) {
            const auto result = truncate_log_file(file.path, file.rule, confirmed.policy.days, now);
            if (!result.error.empty()) {
                if (first_error.empty()) {
                    first_error = trf("log.file_error", file.path.native(), result.error);
                }
                ++report.skipped_files;
            } else if (result.changed) {
                ++report.truncated_files;
            } else {
                ++report.skipped_files;
            }
            continue;
        }

        if (file.rule.user_config || !run) {
            if (first_error.empty()) {
                first_error = file.rule.user_config ? trf("log.user_unwritable", file.path.native()) :
                                                     tr("log.auth_required");
            }
            ++report.skipped_files;
            continue;
        }

        const auto arguments = log_helper_arguments(file, confirmed.policy.days);
        const auto output = run(arguments, true);
        if (output.status != 0) {
            if (first_error.empty()) {
                auto detail = first_line(output.output);
                first_error = trf("log.helper_failed", file.path.native(), detail);
            }
            ++report.skipped_files;
            continue;
        }
        std::error_code error;
        const auto after = fs::file_size(file.path, error);
        if (!error && after < file.bytes) {
            ++report.truncated_files;
        } else {
            ++report.skipped_files;
        }
    }

    std::uint64_t after_bytes = 0;
    for (const auto& file : confirmed.files) {
        after_bytes += size_of_file(file.path);
    }
    if (confirmed.image_count() != 0) {
        const auto& images = *confirmed.clipse_images;
        std::string image_error;
        const auto outcomes = clean_clipse_images(confirmed.policy.config_folder, images, now, image_error);
        std::map<fs::path, std::uint64_t> bytes_by_name;
        for (const auto index : images.eligible) {
            const auto& candidate = images.files.candidates()[index];
            bytes_by_name.emplace(candidate.relative_path, candidate.estimated_bytes);
        }
        std::uint64_t freed = 0;
        for (const auto& outcome : outcomes) {
            if (outcome.state == CleanupState::removed) {
                ++report.removed_images;
                freed += bytes_by_name.at(outcome.relative_path);
            } else if (outcome.state == CleanupState::failed && image_error.empty()) {
                image_error = trf("log.clipboard_image_failed", outcome.relative_path.native(),
                                  outcome.error.message());
            }
        }
        if (first_error.empty()) {
            first_error = std::move(image_error);
        }
        report.skipped_files += images.eligible.size() - report.removed_images;
        report.before_bytes += images.bytes;
        after_bytes += images.bytes - freed;
    }
    report.after_bytes = after_bytes;
    report.removed_bytes = report.before_bytes > report.after_bytes ?
                               report.before_bytes - report.after_bytes : 0;
    report.error = std::move(first_error);
    if (!report.error.empty()) {
        report.state = LogCleanupState::failed;
    } else if (report.truncated_files != 0 || report.removed_images != 0) {
        report.state = LogCleanupState::completed;
    } else {
        report.state = LogCleanupState::nothing_to_do;
    }
    return report;
}

CommandOutput run_log_command(std::span<const std::string> arguments, bool interactive) {
    if (arguments.empty()) {
        return {-1, tr("log.no_command")};
    }
    std::vector<std::string> command(arguments.begin(), arguments.end());
    if (interactive && geteuid() != 0) {
        if (access("/usr/bin/sudo", X_OK) != 0) {
            return {-1, tr("log.sudo_missing")};
        }
        command.insert(command.begin(), {"/usr/bin/sudo", "--"});
    }

    const char* current_term = std::getenv("TERM");
    const std::vector<std::string> environment{
        "PATH=/usr/bin", "LC_ALL=C",
        std::string("TERM=") + (current_term == nullptr ? "dumb" : current_term)
    };
    return run_process(command, interactive, environment);
}

fs::path log_helper_path() {
    if (const auto* override_path = std::getenv("PREEN_LOG_HELPER");
        override_path != nullptr && *override_path != '\0') {
        return override_path;
    }

    std::error_code error;
    const auto self = fs::read_symlink("/proc/self/exe", error);
    if (!error) {
        const auto sibling = self.parent_path() / "preen-log-helper";
        if (fs::is_regular_file(sibling, error)) {
            return sibling;
        }
    }
    return "/usr/lib/preen/preen-log-helper";
}

}  // namespace preen
