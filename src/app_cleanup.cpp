#include "preen/app_cleanup.hpp"

#include "preen/cleanup_rules.hpp"
#include "preen/disk_sources.hpp"
#include "preen/i18n.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <fnmatch.h>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <sys/stat.h>
#include <toml++/toml.hpp>
#include <unistd.h>

namespace preen {
namespace {

namespace fs = std::filesystem;

[[noreturn]] void invalid(const fs::path& source, const std::string& message) {
    throw std::runtime_error("application rule " + source.native() + ": " + message);
}

void check_keys(const toml::table& table, const fs::path& source,
                std::initializer_list<std::string_view> allowed) {
    for (const auto& [key, value] : table) {
        if (std::ranges::find(allowed, key.str()) == allowed.end()) {
            invalid(source, "unknown field " + std::string(key.str()));
        }
    }
}

std::string string_field(const toml::table& table, const fs::path& source, std::string_view name,
                         bool optional = false) {
    const auto field = table[name];
    if (!field) {
        if (optional) {
            return {};
        }
        invalid(source, "missing string field " + std::string(name));
    }
    const auto text = field.value<std::string>();
    if (!text || text->empty() || text->find('\0') != std::string::npos) {
        invalid(source, "invalid string field " + std::string(name));
    }
    return *text;
}

std::string localized_text(const toml::table& table, const fs::path& source,
                           std::string_view key, bool required) {
    std::string fallback;
    if (const auto field = table[key]) {
        const auto text = field.value<std::string>();
        if (!text || text->empty() || text->find('\0') != std::string::npos) {
            invalid(source, "invalid string field " + std::string(key));
        }
        fallback = *text;
    } else if (required) {
        invalid(source, "missing string field " + std::string(key));
    }

    const auto field = table["labels"];
    if (!field) {
        return fallback;
    }
    const auto* labels = field.as_table();
    if (labels == nullptr) {
        invalid(source, "labels must be a table");
    }
    for (const auto& [tag, node] : *labels) {
        const auto value = node.value_exact<std::string>();
        if (!value || value->empty() || value->find('\0') != std::string::npos) {
            invalid(source, "invalid label for " + std::string(tag.str()));
        }
    }
    auto language = ui_language();
    for (;;) {
        if (const auto translated = (*labels)[language].value_exact<std::string>()) {
            return *translated;
        }
        const auto separator = language.rfind('-');
        if (separator == std::string::npos) {
            return fallback;
        }
        language = language.substr(0, separator);
    }
}

std::vector<std::string> string_array(const toml::table& table, const fs::path& source,
                                      std::string_view name, bool optional = false) {
    const auto field = table[name];
    if (!field) {
        if (optional) {
            return {};
        }
        invalid(source, "missing array field " + std::string(name));
    }
    const auto* values = field.as_array();
    if (values == nullptr || values->empty()) {
        invalid(source, "invalid array field " + std::string(name));
    }
    std::vector<std::string> result;
    result.reserve(values->size());
    for (const auto& value : *values) {
        const auto text = value.value<std::string>();
        if (!text || text->empty() || text->find('\0') != std::string::npos) {
            invalid(source, "invalid item in " + std::string(name));
        }
        result.push_back(*text);
    }
    return result;
}

void validate_path_pattern(const std::string& text, const fs::path& source) {
    if (text.size() < 3 || text[0] != '~' || text[1] != '/' || text.back() == '/' ||
        text.find("//") != std::string::npos || text.find('\0') != std::string::npos) {
        invalid(source, "application paths must start with ~/ and stay below the home directory");
    }
    const fs::path relative(text.substr(2));
    if (relative.is_absolute()) {
        invalid(source, "application paths must be home-relative");
    }
    for (const auto& component : relative) {
        const auto name = component.native();
        if (name.empty() || name == "." || name == "..") {
            invalid(source, "application paths must not contain . or .. components");
        }
    }
}

bool has_glob(std::string_view text) {
    return text.find_first_of("*?[") != std::string_view::npos;
}

std::vector<fs::path> expand_pattern(const fs::path& home, const std::string& pattern,
                                     std::stop_token stop) {
    std::vector<fs::path> current{home};
    const fs::path relative(pattern.substr(2));
    for (const auto& component : relative) {
        if (stop.stop_requested() || current.empty()) {
            return {};
        }
        const auto name = component.native();
        std::vector<fs::path> next;
        if (!has_glob(name)) {
            for (const auto& base : current) {
                next.push_back(base / component);
            }
        } else {
            for (const auto& base : current) {
                std::error_code error;
                fs::directory_iterator entry(base, error);
                if (error) {
                    continue;
                }
                const fs::directory_iterator end;
                for (; entry != end; entry.increment(error)) {
                    if (error) {
                        break;
                    }
                    const auto status = entry->symlink_status(error);
                    if (error) {
                        error.clear();
                        continue;
                    }
                    if (!fs::is_directory(status)) {
                        continue;
                    }
                    const auto child = entry->path().filename().native();
                    if (::fnmatch(name.c_str(), child.c_str(), 0) == 0) {
                        next.push_back(entry->path());
                    }
                }
            }
        }
        current = std::move(next);
    }
    return current;
}

bool inside(const fs::path& parent, const fs::path& child) {
    const auto relative = child.lexically_relative(parent);
    return !relative.empty() && relative != "." && *relative.begin() != "..";
}

std::optional<fs::path> safe_target(const fs::path& home, const fs::path& candidate) {
    const auto normalized = candidate.lexically_normal();
    if (!inside(home, normalized)) {
        return std::nullopt;
    }
    const auto relative = normalized.lexically_relative(home);
    const auto first = (*relative.begin()).native();

    std::error_code error;
    const auto status = fs::symlink_status(normalized, error);
    if (error || fs::is_symlink(status) || !fs::is_directory(status)) {
        return std::nullopt;
    }
    const auto canonical = fs::canonical(normalized, error);
    if (error || !canonical.is_absolute() || canonical == home || !inside(home, canonical)) {
        // A home-relative path may resolve through a redirected user directory
        // such as ~/Documents -> /data/Documents. Allow that only for the
        // standard user directories, and only below the redirected anchor.
        static constexpr std::array<std::string_view, 8> user_dirs{
            "Desktop", "Documents", "Downloads", "Music", "Pictures", "Public", "Templates",
            "Videos",
        };
        if (std::ranges::find(user_dirs, first) == user_dirs.end()) {
            return std::nullopt;
        }
    }
    if (error) {
        return std::nullopt;
    }
    const auto anchor = fs::canonical(home / first, error);
    if (error || anchor == anchor.root_path() ||
        (!inside(anchor, canonical) && canonical != anchor)) {
        return std::nullopt;
    }

    static constexpr std::array<std::string_view, 25> protected_paths{
        "Desktop", "Documents", "Downloads", "Music", "Pictures", "Public", "Templates",
        "Videos", ".cache", ".config", ".local", ".local/bin", ".local/share", ".local/state",
        ".local/share/keyrings", ".ssh", ".gnupg", ".pki", ".password-store", ".var",
        ".var/app", ".wine", ".wine/drive_c", ".wine/drive_c/users", "snap",
    };
    for (const auto path : protected_paths) {
        if (canonical == fs::canonical(home / path, error)) {
            return std::nullopt;
        }
    }
    return canonical;
}

struct Pending {
    std::size_t app = 0;
    std::size_t target = 0;
    fs::path path;
};

}  // namespace

std::string_view app_data_kind_id(AppDataKind kind) {
    switch (kind) {
    case AppDataKind::chat_history:
        return "chat_history";
    case AppDataKind::chat_media:
        return "chat_media";
    case AppDataKind::cache:
        return "cache";
    case AppDataKind::logs:
        return "logs";
    case AppDataKind::other:
        return "other";
    }
    return "other";
}

bool parse_app_data_kind(std::string_view id, AppDataKind& kind) {
    if (id == "chat_history") {
        kind = AppDataKind::chat_history;
    } else if (id == "chat_media") {
        kind = AppDataKind::chat_media;
    } else if (id == "cache") {
        kind = AppDataKind::cache;
    } else if (id == "logs") {
        kind = AppDataKind::logs;
    } else if (id == "other") {
        kind = AppDataKind::other;
    } else {
        return false;
    }
    return true;
}

std::vector<AppRule> load_app_rules(const fs::path& directory) {
    std::vector<fs::path> sources;
    std::error_code error;
    fs::directory_iterator item(directory, error);
    if (error == std::errc::no_such_file_or_directory) {
        return {};
    }
    if (error) {
        throw std::runtime_error("application rules " + directory.native() + ": " + error.message());
    }
    const fs::directory_iterator end;
    for (; item != end; item.increment(error)) {
        if (item->path().extension() != ".toml") {
            continue;
        }
        const auto status = item->symlink_status(error);
        if (error || !fs::is_regular_file(status)) {
            invalid(item->path(), error ? error.message() : "not a regular file");
        }
        sources.push_back(item->path());
    }
    if (error) {
        throw std::runtime_error("application rules " + directory.native() + ": " + error.message());
    }
    std::ranges::sort(sources);

    std::vector<AppRule> rules;
    std::set<std::string> ids;
    for (const auto& source : sources) {
        toml::table table;
        try {
            table = toml::parse_file(source.native());
        } catch (const toml::parse_error& parse_error) {
            invalid(source, std::string(parse_error.description()));
        }
        check_keys(table, source, {"version", "id", "name", "labels", "processes", "targets"});
        if (table["version"].value_exact<std::int64_t>() != 1) {
            invalid(source, "version must be 1");
        }

        AppRule rule;
        rule.id = string_field(table, source, "id");
        if (!ids.insert(rule.id).second) {
            invalid(source, "duplicate application id " + rule.id);
        }
        rule.name = localized_text(table, source, "name", true);
        if (const auto processes = table["processes"]) {
            const auto* values = processes.as_array();
            if (values == nullptr || values->empty()) {
                invalid(source, "processes must be a non-empty array");
            }
            for (const auto& value : *values) {
                const auto text = value.value<std::string>();
                if (!text || text->empty() || text->find('\0') != std::string::npos ||
                    text->find('/') != std::string::npos) {
                    invalid(source, "invalid process name");
                }
                rule.processes.push_back(*text);
            }
        }

        const auto* targets = table["targets"].as_array();
        if (targets == nullptr || targets->empty()) {
            invalid(source, "targets must be a non-empty array of tables");
        }
        for (const auto& node : *targets) {
            const auto* target = node.as_table();
            if (target == nullptr) {
                invalid(source, "targets must be a non-empty array of tables");
            }
            check_keys(*target, source, {"kind", "label", "labels", "paths"});
            AppRuleTarget parsed;
            const auto kind = string_field(*target, source, "kind");
            if (!parse_app_data_kind(kind, parsed.kind)) {
                invalid(source, "unknown target kind " + kind);
            }
            parsed.label = localized_text(*target, source, "label", false);
            parsed.paths = string_array(*target, source, "paths");
            for (const auto& path : parsed.paths) {
                validate_path_pattern(path, source);
            }
            rule.targets.push_back(std::move(parsed));
        }
        rules.push_back(std::move(rule));
    }
    return rules;
}

const std::vector<AppRule>& default_app_rules() {
    static const auto rules = load_app_rules(default_rules_directory() / "apps");
    return rules;
}

bool app_is_running(const std::vector<std::string>& processes) {
    if (processes.empty()) {
        return false;
    }
    std::set<std::string> wanted;
    for (const auto& process : processes) {
        std::string name = process;
        std::ranges::transform(name, name.begin(), [](unsigned char character) {
            return static_cast<char>(std::tolower(character));
        });
        wanted.insert(std::move(name));
    }

    std::error_code error;
    fs::directory_iterator entry("/proc", error);
    if (error) {
        return false;
    }
    const fs::directory_iterator end;
    const auto self = static_cast<long long>(getpid());
    for (; entry != end; entry.increment(error)) {
        if (error) {
            break;
        }
        const auto name = entry->path().filename().native();
        if (name.empty() ||
            !std::ranges::all_of(name, [](unsigned char character) { return std::isdigit(character); })) {
            continue;
        }
        long long pid = 0;
        try {
            pid = std::stoll(name);
        } catch (...) {
            continue;
        }
        if (pid == self) {
            continue;
        }

        std::ifstream comm(entry->path() / "comm");
        std::string command;
        if (std::getline(comm, command) && !command.empty()) {
            std::ranges::transform(command, command.begin(), [](unsigned char character) {
                return static_cast<char>(std::tolower(character));
            });
            if (wanted.contains(command)) {
                return true;
            }
        }

        std::ifstream cmdline(entry->path() / "cmdline", std::ios::binary);
        std::string executable;
        if (std::getline(cmdline, executable, '\0') && !executable.empty()) {
            auto base = fs::path(executable).filename().native();
            std::ranges::transform(base, base.begin(), [](unsigned char character) {
                return static_cast<char>(std::tolower(character));
            });
            if (wanted.contains(base)) {
                return true;
            }
        }
    }
    return false;
}

std::vector<AppDataTarget> scan_app_data(
    const std::vector<AppRule>& rules, const std::filesystem::path& home,
    std::stop_token stop, const std::function<void(std::size_t, std::size_t)>& progress) {
    fs::path root = home;
    if (root.empty()) {
        if (const auto* value = std::getenv("HOME"); value != nullptr) {
            root = value;
        }
    }
    if (root.empty()) {
        return {};
    }
    std::error_code error;
    root = fs::canonical(root, error);
    if (error || !fs::is_directory(root)) {
        return {};
    }

    std::vector<Pending> accepted;
    for (std::size_t app_index = 0; app_index < rules.size(); ++app_index) {
        const auto& app = rules[app_index];
        for (std::size_t target_index = 0; target_index < app.targets.size(); ++target_index) {
            const auto& target = app.targets[target_index];
            for (const auto& pattern : target.paths) {
                for (const auto& expanded : expand_pattern(root, pattern, stop)) {
                    if (stop.stop_requested()) {
                        return {};
                    }
                    const auto safe = safe_target(root, expanded);
                    if (!safe) {
                        continue;
                    }
                    const bool nested = std::ranges::any_of(accepted, [&](const auto& existing) {
                        return existing.path == *safe || inside(existing.path, *safe) ||
                               inside(*safe, existing.path);
                    });
                    if (!nested) {
                        accepted.push_back({app_index, target_index, *safe});
                    }
                }
            }
        }
    }

    const auto total = accepted.size();
    if (progress) {
        progress(0, total);
    }
    std::vector<AppDataTarget> result;
    std::size_t done = 0;
    for (std::size_t app_index = 0; app_index < rules.size(); ++app_index) {
        const auto& app = rules[app_index];
        const bool running = app_is_running(app.processes);
        for (std::size_t target_index = 0; target_index < app.targets.size(); ++target_index) {
            const auto& rule_target = app.targets[target_index];
            AppDataTarget target;
            target.app_id = app.id;
            target.app_name = app.name;
            target.label = rule_target.label;
            target.kind = rule_target.kind;
            target.processes = app.processes;
            target.running = running;
            for (const auto& pending : accepted) {
                if (stop.stop_requested()) {
                    return result;
                }
                if (pending.app != app_index || pending.target != target_index) {
                    continue;
                }
                auto plan = preview_directory_cleanup(pending.path,
                                                      rule_target.label.empty() ? app.name :
                                                                                  rule_target.label);
                if (plan.candidates().empty()) {
                    ++done;
                    if (progress) {
                        progress(done, total);
                    }
                    continue;
                }
                target.directories.push_back(pending.path);
                target.estimated_bytes += plan.candidates().front().estimated_bytes;
                target.issues += plan.issues().size();
                target.plans.push_back(std::move(plan));
                ++done;
                if (progress) {
                    progress(done, total);
                }
            }
            if (!target.plans.empty()) {
                result.push_back(std::move(target));
            }
        }
    }
    // Show the applications with the most local data first while preserving
    // each application's category order (chat history before cache and logs).
    std::map<std::string, std::uint64_t> totals;
    for (const auto& target : result) {
        totals[target.app_id] += target.estimated_bytes;
    }
    std::stable_sort(result.begin(), result.end(), [&](const auto& left, const auto& right) {
        return totals[left.app_id] > totals[right.app_id];
    });
    return result;
}

namespace {

constexpr std::int64_t day_seconds = 24 * 60 * 60;

bool has_suffix(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.ends_with(suffix);
}

bool path_component_is(const fs::path& path, std::string_view wanted) {
    return std::ranges::any_of(path, [&](const auto& component) {
        return component.native() == wanted;
    });
}

}  // namespace

AppTimeBucket app_time_bucket(std::int64_t modified, std::int64_t now) {
    if (modified <= 0) {
        return AppTimeBucket::older;
    }
    if (now <= modified) {
        return AppTimeBucket::within_7_days;
    }
    const auto age = now - modified;
    if (age <= 7 * day_seconds) {
        return AppTimeBucket::within_7_days;
    }
    if (age <= 30 * day_seconds) {
        return AppTimeBucket::within_1_month;
    }
    if (age <= 182 * day_seconds) {
        return AppTimeBucket::within_6_months;
    }
    return AppTimeBucket::older;
}

std::string_view app_time_bucket_id(AppTimeBucket bucket) {
    switch (bucket) {
    case AppTimeBucket::within_7_days:
        return "within_7_days";
    case AppTimeBucket::within_1_month:
        return "within_1_month";
    case AppTimeBucket::within_6_months:
        return "within_6_months";
    case AppTimeBucket::older:
        return "older";
    }
    return "older";
}

bool app_file_protected(const fs::path& path) {
    const auto name = path.filename().native();
    static constexpr std::array<std::string_view, 7> suffixes{
        ".db", ".db-wal", ".db-shm", ".db-journal", ".material", ".sqlite", ".sqlite3",
    };
    if (std::ranges::any_of(suffixes, [&](auto suffix) { return has_suffix(name, suffix); })) {
        return true;
    }
    static constexpr std::array<std::string_view, 6> directories{
        "nt_db", "db_storage", "auth", "security", "global", "Partitions",
    };
    return std::ranges::any_of(directories, [&](auto directory) {
        return path_component_is(path, directory);
    });
}

AppFileListing list_app_files(const AppDataTarget& target, std::stop_token stop,
                              const std::function<void(std::uint64_t)>& progress) {
    AppFileListing listing;
    for (const auto& directory : target.directories) {
        if (stop.stop_requested()) {
            listing.cancelled = true;
            break;
        }
        LargeFileOptions options;
        options.filter.min_bytes = 0;
        options.filter.max_results = 0;
        options.stop = stop;
        std::uint64_t last = 0;
        options.on_progress = [&](std::uint64_t count) {
            if (count > last) {
                listing.visited += count - last;
                last = count;
            }
            if (progress) {
                progress(listing.visited);
            }
        };
        auto result = find_large_files(directory, options);
        listing.cancelled = listing.cancelled || result.cancelled;
        listing.issues.insert(listing.issues.end(), std::make_move_iterator(result.issues.begin()),
                              std::make_move_iterator(result.issues.end()));
        for (auto& file : result.files) {
            AppFile entry;
            entry.path = std::move(file.path);
            entry.relative_path = std::move(file.relative_path);
            entry.scan_root = directory;
            entry.allocated_bytes = file.allocated_bytes;
            entry.size = file.size;
            entry.modified = file.modified_seconds;
            entry.modified_nanoseconds = file.modified_nanoseconds;
            entry.device = file.device;
            entry.inode = file.inode;
            entry.protected_file = app_file_protected(entry.relative_path);
            listing.files.push_back(std::move(entry));
        }
        if (stop.stop_requested()) {
            listing.cancelled = true;
            break;
        }
    }
    std::stable_sort(listing.files.begin(), listing.files.end(), [](const auto& left, const auto& right) {
        return left.modified > right.modified;
    });
    return listing;
}

LargeFileTrashResult trash_app_files(std::span<const AppFile> files,
                                     std::span<const std::string> processes) {
    LargeFileTrashResult result;
    if (files.empty()) {
        return result;
    }
    const std::vector<std::string> process_names(processes.begin(), processes.end());
    if (app_is_running(process_names)) {
        for (const auto& file : files) {
            result.outcomes.push_back({file.path, LargeFileTrashState::skipped,
                                       std::make_error_code(std::errc::device_or_resource_busy), {}});
        }
        return result;
    }

    std::map<fs::path, std::vector<LargeFile>> groups;
    for (const auto& file : files) {
        if (file.protected_file) {
            result.outcomes.push_back({file.path, LargeFileTrashState::skipped,
                                       std::make_error_code(std::errc::permission_denied), {}});
            continue;
        }
        if (file.scan_root.empty() || file.relative_path.empty()) {
            result.outcomes.push_back({file.path, LargeFileTrashState::failed,
                                       std::make_error_code(std::errc::invalid_argument), {}});
            continue;
        }
        LargeFile entry;
        entry.path = file.path;
        entry.relative_path = file.relative_path;
        entry.allocated_bytes = file.allocated_bytes;
        entry.device = file.device;
        entry.inode = file.inode;
        entry.size = file.size;
        entry.modified_seconds = file.modified;
        entry.modified_nanoseconds = file.modified_nanoseconds;
        groups[file.scan_root].push_back(std::move(entry));
    }

    const auto trash_roots = discover_trash_roots();
    for (auto& [root, group] : groups) {
        fs::path trash_root;
        std::size_t best_mount = 0;
        for (const auto& candidate : trash_roots) {
            if (candidate.home || candidate.mount.empty()) {
                continue;
            }
            const bool below = root == candidate.mount || inside(candidate.mount, root);
            const auto length = candidate.mount.native().size();
            if (below && length > best_mount) {
                trash_root = candidate.root;
                best_mount = length;
            }
        }
        auto part = trash_large_files(root, group, trash_root);
        result.moved_bytes += part.moved_bytes;
        result.outcomes.insert(result.outcomes.end(),
                               std::make_move_iterator(part.outcomes.begin()),
                               std::make_move_iterator(part.outcomes.end()));
    }
    return result;
}

CleanupReport clean_app_data(const AppDataTarget& target) {
    CleanupReport report;
    if (app_is_running(target.processes)) {
        for (std::size_t index = 0; index < target.plans.size(); ++index) {
            for (const auto& candidate : target.plans[index].candidates()) {
                const auto path = index < target.directories.size() ?
                                      target.directories[index] :
                                      candidate.relative_path;
                report.push_back({path, CleanupState::skipped,
                                  std::make_error_code(std::errc::device_or_resource_busy)});
            }
        }
        return report;
    }
    const std::array<std::size_t, 1> selected{0};
    for (std::size_t index = 0; index < target.plans.size(); ++index) {
        const auto& plan = target.plans[index];
        if (plan.candidates().empty()) {
            continue;
        }
        auto part = clean_user_cache(plan, selected);
        if (index < target.directories.size()) {
            for (auto& outcome : part) {
                outcome.relative_path = target.directories[index];
            }
        }
        report.insert(report.end(), std::make_move_iterator(part.begin()),
                      std::make_move_iterator(part.end()));
    }
    return report;
}

}  // namespace preen
