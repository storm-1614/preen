#include "preen/journal_cleanup.hpp"
#include "preen/i18n.hpp"
#include "preen/process.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace preen {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kJournalctl = "/usr/bin/journalctl";
constexpr std::string_view kSudo = "/usr/bin/sudo";
constexpr unsigned kMaximumDays = 3650;

std::string first_line(std::string_view text) {
    return std::string(text.substr(0, text.find('\n')));
}

std::string command_failure(std::string_view tool, const CommandOutput& result) {
    auto text = trf("journal.command_exit", tool, result.status);
    const auto detail = first_line(result.output);
    if (!detail.empty()) {
        text += " · " + detail;
    }
    return text;
}

std::optional<std::uint64_t> parse_usage(std::string_view output) {
    constexpr std::string_view marker = "take up ";
    const auto marker_at = output.find(marker);
    if (marker_at == std::string_view::npos) {
        return std::nullopt;
    }
    auto begin = marker_at + marker.size();
    while (begin < output.size() && output[begin] == ' ') {
        ++begin;
    }
    auto end = begin;
    while (end < output.size() &&
           ((output[end] >= '0' && output[end] <= '9') || output[end] == '.')) {
        ++end;
    }
    if (end == begin) {
        return std::nullopt;
    }

    const std::string number(output.substr(begin, end - begin));
    char* tail = nullptr;
    errno = 0;
    const long double value = std::strtold(number.c_str(), &tail);
    if (errno == ERANGE || tail == number.c_str() || *tail != '\0' ||
        !std::isfinite(value) || value < 0) {
        return std::nullopt;
    }
    while (end < output.size() && output[end] == ' ') {
        ++end;
    }

    std::uint64_t multiplier = 1;
    if (end < output.size()) {
        switch (output[end]) {
        case 'B':
        case 'b':
            break;
        case 'K':
        case 'k':
            multiplier = 1024ULL;
            break;
        case 'M':
        case 'm':
            multiplier = 1024ULL * 1024;
            break;
        case 'G':
        case 'g':
            multiplier = 1024ULL * 1024 * 1024;
            break;
        case 'T':
        case 't':
            multiplier = 1024ULL * 1024 * 1024 * 1024;
            break;
        case 'P':
        case 'p':
            multiplier = 1024ULL * 1024 * 1024 * 1024 * 1024;
            break;
        default:
            return std::nullopt;
        }
    }

    const long double bytes = value * static_cast<long double>(multiplier);
    if (bytes > static_cast<long double>(std::numeric_limits<std::uint64_t>::max())) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(bytes + 0.5L);
}

std::time_t to_time_t(fs::file_time_type time) {
    return std::chrono::system_clock::to_time_t(std::chrono::file_clock::to_sys(time));
}

std::vector<JournalFile> archived_files(const fs::path& journal_root, unsigned days) {
    std::vector<JournalFile> files;
    std::error_code error;
    if (!fs::is_directory(journal_root, error)) {
        return files;
    }
    const auto cutoff = fs::file_time_type::clock::now() -
                        std::chrono::hours(static_cast<std::int64_t>(days) * 24);
    fs::recursive_directory_iterator iterator(
        journal_root, fs::directory_options::skip_permission_denied, error);
    const fs::recursive_directory_iterator end;
    while (!error && iterator != end) {
        const auto& entry = *iterator;
        std::error_code entry_error;
        const auto status = entry.symlink_status(entry_error);
        if (!entry_error && fs::is_regular_file(status) &&
            entry.path().extension() == ".journal") {
            const auto modified = fs::last_write_time(entry.path(), entry_error);
            if (!entry_error && modified < cutoff) {
                const auto size = fs::file_size(entry.path(), entry_error);
                if (!entry_error) {
                    files.push_back({entry.path(), size, to_time_t(modified)});
                }
            }
        }
        iterator.increment(error);
    }
    std::ranges::sort(files, [](const JournalFile& left, const JournalFile& right) {
        if (left.modified_at != right.modified_at) {
            return left.modified_at < right.modified_at;
        }
        return left.path < right.path;
    });
    return files;
}

std::uint64_t total_bytes(const std::vector<JournalFile>& files) {
    std::uint64_t total = 0;
    for (const auto& file : files) {
        total = file.bytes > std::numeric_limits<std::uint64_t>::max() - total ?
                    std::numeric_limits<std::uint64_t>::max() : total + file.bytes;
    }
    return total;
}

struct Usage {
    std::uint64_t bytes = 0;
    std::string error;
};

Usage journal_usage(const JournalRunner& run) {
    const std::vector<std::string> arguments{std::string(kJournalctl), "--disk-usage"};
    const auto result = run(arguments, false);
    if (result.status != 0) {
        return {0, command_failure("journalctl", result)};
    }
    const auto bytes = parse_usage(result.output);
    if (!bytes) {
        return {0, tr("journal.bad_usage")};
    }
    return {*bytes, {}};
}

}  // namespace

CommandOutput run_journal_command(std::span<const std::string> arguments, bool interactive) {
    if (arguments.empty()) {
        return {-1, tr("journal.no_command")};
    }
    std::vector<std::string> command(arguments.begin(), arguments.end());
    if (interactive && geteuid() != 0) {
        if (access(kSudo.data(), X_OK) != 0) {
            return {-1, tr("journal.sudo_missing")};
        }
        command.insert(command.begin(), {std::string(kSudo), "--"});
    }

    const char* current_term = std::getenv("TERM");
    const std::vector<std::string> environment{
        "PATH=/usr/bin", "LC_ALL=C",
        std::string("TERM=") + (current_term == nullptr ? "dumb" : current_term)
    };
    return run_process(command, interactive, environment);
}

JournalPlan preview_journal(const fs::path& journal_root, JournalPolicy policy,
                            const JournalRunner& run) {
    JournalPlan plan;
    plan.policy = policy;
    if (policy.days == 0 || policy.days > kMaximumDays) {
        plan.error = tr("journal.bad_days");
        return plan;
    }

    auto usage = journal_usage(run);
    if (!usage.error.empty()) {
        plan.error = std::move(usage.error);
        return plan;
    }
    plan.usage_bytes = usage.bytes;
    plan.files = archived_files(journal_root, policy.days);
    plan.estimated_bytes = total_bytes(plan.files);
    return plan;
}

JournalCleanupReport clean_journal(const JournalPlan& confirmed, const JournalRunner& run) {
    if (!confirmed.error.empty()) {
        return {JournalCleanupState::failed, confirmed.usage_bytes, 0, confirmed.error};
    }
    if (confirmed.policy.days == 0 || confirmed.policy.days > kMaximumDays) {
        return {JournalCleanupState::failed, confirmed.usage_bytes, 0, tr("journal.bad_days")};
    }
    if (confirmed.usage_bytes == 0) {
        return {JournalCleanupState::nothing_to_do, 0, 0, {}};
    }

    const auto before = confirmed.usage_bytes;
    const std::vector<std::string> arguments{
        std::string(kJournalctl), "--vacuum-time=" + std::to_string(confirmed.policy.days) + "d"
    };
    const auto result = run(arguments, true);
    if (result.status != 0) {
        return {JournalCleanupState::failed, before, 0, command_failure("journalctl", result)};
    }

    auto after = journal_usage(run);
    if (!after.error.empty()) {
        return {JournalCleanupState::completed, before, before, std::move(after.error)};
    }
    return {after.bytes < before ? JournalCleanupState::completed
                                 : JournalCleanupState::nothing_to_do,
            before, after.bytes, {}};
}

}  // namespace preen
