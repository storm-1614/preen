#include "preen/pacman_cleanup.hpp"
#include "preen/cleanup_rules.hpp"
#include "preen/i18n.hpp"
#include "preen/process.hpp"
#include "linux_directory.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <sstream>

namespace preen {
namespace {

namespace fs = std::filesystem;

std::string error_message(int error) {
    return std::error_code(error, std::generic_category()).message();
}

fs::path clean_path(fs::path path) {
    path = path.lexically_normal();
    if (path.has_relative_path() && !path.has_filename()) {
        path = path.parent_path();
    }
    return path;
}

std::string command_failure(std::string tool, const CommandOutput& result) {
    tool = trf("pacman.command_exit", tool, result.status);
    if (!result.output.empty()) {
        tool += " · " + result.output.substr(0, result.output.find('\n'));
    }
    return tool;
}

std::vector<std::string> paccache_arguments(const PacmanPlan& plan, bool interactive) {
    std::vector<std::string> arguments{
        "/usr/bin/paccache", interactive ? "--remove" : "--dryrun", "--keep", std::to_string(plan.policy.keep)
    };
    for (const auto& directory : plan.directories.paths) {
        arguments.emplace_back("--cachedir");
        arguments.push_back(directory.native());
    }
    arguments.emplace_back("--nocolor");
    if (!interactive) {
        arguments.insert(arguments.end(), {"--verbose", "--verbose", "--null"});
    }
    if (!plan.policy.packages.empty()) {
        arguments.emplace_back("--");
        arguments.insert(arguments.end(), plan.policy.packages.begin(), plan.policy.packages.end());
    }
    return arguments;
}

std::string package_name(std::string_view archive) {
    const auto extension = archive.rfind(".pkg.tar");
    if (extension == archive.npos) {
        return {};
    }
    auto end = extension;
    // Pacman names archives <name>-<version>-<release>-<arch>.pkg.tar...
    for (int suffix = 0; suffix < 3; ++suffix) {
        if (end == 0) {
            return {};
        }
        const auto separator = archive.rfind('-', end - 1);
        if (separator == archive.npos || separator + 1 == end) {
            return {};
        }
        end = separator;
    }
    const auto name = archive.substr(0, end);
    return valid_package_name(name) ? std::string(name) : std::string{};
}

}  // namespace

bool valid_package_name(std::string_view name) {
    constexpr std::string_view characters =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789@._+-";
    return !name.empty() && name.front() != '-' && name.front() != '.' &&
           name.find_first_not_of(characters) == std::string_view::npos;
}

CommandOutput run_pacman_command(std::span<const std::string> arguments, bool interactive) {
    if (arguments.empty()) {
        return {-1, tr("pacman.no_command")};
    }
    // Paccache is a Bash script. Pin the tools and locale it uses, and avoid
    // inheriting Bash startup hooks or a custom makepkg library.
    const char* current_term = std::getenv("TERM");
    const std::vector<std::string> environment{
        "PATH=/usr/bin", "LC_ALL=C",
        std::string("TERM=") + (current_term == nullptr ? "dumb" : current_term)
    };
    return run_process(arguments, interactive, environment);
}

PacmanDirectories pacman_directories(const PacmanRunner& run) {
    const std::array<std::string, 2> args{"/usr/bin/pacman-conf", "CacheDir"};
    const auto result = run(args, false);
    if (result.status != 0) {
        return {{}, command_failure("pacman-conf", result)};
    }

    PacmanDirectories directories;
    std::istringstream lines(result.output);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.empty()) {
            continue;
        }
        const auto path = clean_path(line);
        if (!path.is_absolute() || line.find('\0') != std::string::npos) {
            return {{}, tr("pacman.bad_cache_dirs")};
        }
        if (std::ranges::find(directories.paths, path) == directories.paths.end()) {
            directories.paths.push_back(path);
        }
    }
    if (directories.paths.empty()) {
        directories.error = tr("pacman.no_cache_dirs");
    }
    return directories;
}

unsigned configured_pacman_keep() {
    return default_cleanup_rules().pacman_keep;
}

PacmanPlan preview_pacman(const PacmanRunner& run) {
    return preview_pacman(PacmanPolicy{}, run);
}

PacmanPlan preview_pacman(PacmanPolicy policy, const PacmanRunner& run) {
    PacmanPlan plan;
    if (!std::ranges::all_of(policy.packages, valid_package_name)) {
        plan.error = tr("pacman.bad_package_name");
        return plan;
    }
    std::ranges::sort(policy.packages);
    const auto duplicate_packages = std::ranges::unique(policy.packages);
    policy.packages.erase(duplicate_packages.begin(), duplicate_packages.end());
    plan.policy = std::move(policy);
    plan.directories = pacman_directories(run);
    if (!plan.directories.error.empty()) {
        plan.error = plan.directories.error;
        return plan;
    }

    const auto result = run(paccache_arguments(plan, false), false);
    if (result.status != 0) {
        plan.error = command_failure("paccache", result);
        return plan;
    }
    if (result.output == "==> no candidate packages found for pruning\n") {
        return plan;
    }

    constexpr std::string_view header = "==> Candidate packages:\n";
    constexpr std::string_view footer = "\n==> finished dry run: ";
    std::string_view text = result.output;
    const auto last_separator = text.rfind('\0');
    if (!text.starts_with(header) || last_separator == text.npos || last_separator < header.size() ||
        !text.substr(last_separator + 1).starts_with(footer)) {
        plan.error = tr("pacman.bad_preview");
        return plan;
    }
    text = text.substr(header.size(), last_separator + 1 - header.size());
    while (!text.empty()) {
        const auto separator = text.find('\0');
        const fs::path path = clean_path(text.substr(0, separator));
        text.remove_prefix(separator + 1);
        auto name = package_name(path.filename().native());
        if (name.empty() ||
            (!plan.policy.packages.empty() && !std::ranges::binary_search(plan.policy.packages, name)) ||
            std::ranges::find(plan.directories.paths, path.parent_path()) == plan.directories.paths.end()) {
            plan.error = tr("pacman.bad_candidate");
            return plan;
        }

        struct stat info {};
        if (lstat(path.c_str(), &info) == -1) {
            plan.error = trf("pacman.stat_failed", path.native(), error_message(errno));
            return plan;
        }
        if (!S_ISREG(info.st_mode)) {
            plan.error = trf("pacman.not_regular", path.native());
            return plan;
        }
        plan.candidates.push_back({
            path, info.st_nlink == 1 ? detail::allocated_bytes(info) : 0,
            info.st_dev, info.st_ino, info.st_ctim.tv_sec, info.st_ctim.tv_nsec, std::move(name)
        });
    }
    std::ranges::sort(plan.candidates, {}, &PacmanCandidate::path);
    const auto duplicates = std::ranges::unique(plan.candidates, {}, &PacmanCandidate::path);
    plan.candidates.erase(duplicates.begin(), duplicates.end());
    return plan;
}

PacmanCleanupReport clean_pacman(const PacmanPlan& confirmed, const PacmanRunner& run) {
    if (!confirmed.error.empty()) {
        return {PacmanCleanupState::failed, {}, 0, confirmed.error};
    }
    if (confirmed.policy.packages.empty() || confirmed.candidates.empty()) {
        return {PacmanCleanupState::nothing_to_do, {}, 0, {}};
    }

    auto current = preview_pacman({confirmed.policy.keep, confirmed.policy.packages}, run);
    if (!current.error.empty()) {
        return {PacmanCleanupState::failed, {}, 0, std::move(current.error)};
    }
    if (current.directories.paths != confirmed.directories.paths || current.candidates != confirmed.candidates) {
        return {PacmanCleanupState::changed, std::move(current), 0, {}};
    }

    const auto result = run(paccache_arguments(current, true), true);
    std::size_t missing = 0;
    bool recheck_failed = false;
    for (const auto& candidate : current.candidates) {
        struct stat info {};
        if (lstat(candidate.path.c_str(), &info) == -1) {
            if (errno == ENOENT) {
                ++missing;
            } else {
                recheck_failed = true;
            }
        }
    }
    if (result.status != 0) {
        return {PacmanCleanupState::failed, {}, missing, command_failure("paccache", result)};
    }
    if (recheck_failed) {
        return {PacmanCleanupState::failed, {}, missing, tr("pacman.recheck_error")};
    }
    return {PacmanCleanupState::completed, {}, missing, {}};
}

}  // namespace preen
