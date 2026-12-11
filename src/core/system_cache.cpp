#include "preen/system_cache.hpp"

#include "preen/i18n.hpp"
#include "preen/process.hpp"
#include "preen/scan.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string_view>

#include <sys/stat.h>
#include <unistd.h>

namespace preen {
namespace {

namespace fs = std::filesystem;

const std::array<SystemCacheEntry, 4> kEntries{{
    {"fontconfig", "/var/cache/fontconfig"},
    {"man", "/var/cache/man"},
    {"ldconfig", "/var/cache/ldconfig"},
    {"swcatalog", "/var/cache/swcatalog"},
}};

bool trusted_helper(const fs::path& path) {
    struct stat status {};
    if (lstat(path.c_str(), &status) == -1 || !S_ISREG(status.st_mode) ||
        (status.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        return false;
    }
    if (status.st_uid == 0) {
        return true;
    }
    // A source build runs the sibling helper from its build tree. It is owned
    // by the invoking user, but never by another account. Installed helpers
    // must be root-owned; the environment override is therefore not accepted
    // for a user-owned path.
    std::error_code error;
    const auto self = fs::read_symlink("/proc/self/exe", error);
    if (error) {
        return false;
    }
    const auto sibling = self.parent_path() / "preen-system-cache-helper";
    std::error_code same_error;
    return fs::equivalent(path, sibling, same_error) && !same_error;
}

std::string first_line(std::string_view text) {
    const auto end = text.find('\n');
    auto line = std::string(text.substr(0, end));
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
    }
    return line;
}

}  // namespace

std::span<const SystemCacheEntry> system_cache_whitelist() {
    return kEntries;
}

SystemCacheEntry measure_system_cache(const SystemCacheEntry& entry) {
    auto measured = entry;
    const auto scan = scan_directory(entry.path, {});
    measured.bytes = scan.allocated_bytes;
    measured.issues = scan.issues.size();
    return measured;
}

std::vector<SystemCacheEntry> discover_system_caches() {
    std::vector<SystemCacheEntry> entries;
    for (const auto& entry : kEntries) {
        std::error_code error;
        const auto status = fs::symlink_status(entry.path, error);
        if (error || !fs::is_directory(status)) {
            continue;
        }
        entries.push_back(measure_system_cache(entry));
    }
    return entries;
}

std::vector<SystemCacheOutcome> clean_system_caches(
    std::span<const SystemCacheEntry> selected, const SystemCacheRunner& run) {
    std::vector<SystemCacheOutcome> results;
    results.reserve(selected.size());
    for (const auto& entry : selected) {
        SystemCacheOutcome outcome;
        outcome.id = entry.id;
        if (!run) {
            outcome.error = tr("system_cache.auth_required");
            results.push_back(std::move(outcome));
            continue;
        }
        const auto output = run(system_cache_helper_arguments(entry), true);
        if (output.status == 0) {
            outcome.cleaned = true;
        } else {
            outcome.error = first_line(output.output);
            if (outcome.error.empty()) {
                outcome.error = tr("system_cache.helper_failed");
            }
        }
        results.push_back(std::move(outcome));
    }
    return results;
}

CommandOutput run_system_cache_command(std::span<const std::string> arguments, bool interactive) {
    if (arguments.empty()) {
        return {-1, tr("system_cache.no_command")};
    }
    std::vector<std::string> command(arguments.begin(), arguments.end());
    if (!trusted_helper(command.front())) {
        return {-1, tr("system_cache.helper_untrusted")};
    }
    if (interactive && geteuid() != 0) {
        if (access("/usr/bin/sudo", X_OK) != 0) {
            return {-1, tr("system_cache.sudo_missing")};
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

fs::path system_cache_helper_path() {
    if (const auto* override_path = std::getenv("PREEN_SYSTEM_CACHE_HELPER");
        override_path != nullptr && *override_path != '\0') {
        return override_path;
    }

    std::error_code error;
    const auto self = fs::read_symlink("/proc/self/exe", error);
    if (!error) {
        const auto sibling = self.parent_path() / "preen-system-cache-helper";
        if (fs::is_regular_file(sibling, error)) {
            return sibling;
        }
    }
#ifdef PREEN_SYSTEM_CACHE_HELPER
    return PREEN_SYSTEM_CACHE_HELPER;
#else
    return "/usr/lib/preen/preen-system-cache-helper";
#endif
}

std::vector<std::string> system_cache_helper_arguments(const SystemCacheEntry& entry) {
    return {system_cache_helper_path().native(), "--clean", entry.id};
}

std::string system_cache_label(std::string_view id) {
    if (id == "fontconfig") {
        return tr("system_cache.entry.fontconfig");
    }
    if (id == "man") {
        return tr("system_cache.entry.man");
    }
    if (id == "ldconfig") {
        return tr("system_cache.entry.ldconfig");
    }
    if (id == "swcatalog") {
        return tr("system_cache.entry.swcatalog");
    }
    return std::string(id);
}

}  // namespace preen
