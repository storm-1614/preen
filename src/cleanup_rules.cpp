#include "preen/cleanup_rules.hpp"
#include "preen/i18n.hpp"
#include "xdg_home.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <set>
#include <stdexcept>
#include <toml++/toml.hpp>

namespace preen {
namespace {

namespace fs = std::filesystem;

[[noreturn]] void invalid(const fs::path& path, const std::string& message) {
    throw std::runtime_error(trf("rules.error", path.native(), message));
}

void check_keys(const toml::table& table, const fs::path& path,
                std::initializer_list<std::string_view> allowed) {
    for (const auto& [key, value] : table) {
        if (std::ranges::find(allowed, key.str()) == allowed.end()) {
            invalid(path, trf("rules.unknown_field", key.str()));
        }
    }
}

std::string string_field(const toml::table& table, const fs::path& path, const std::string& name,
                         bool optional = false) {
    const auto field = table[name];
    if (!field && optional) {
        return {};
    }
    const auto text = field.value<std::string>();
    if (!text || text->empty() || text->find('\0') != text->npos) {
        invalid(path, trf("rules.string_required", name));
    }
    return *text;
}

fs::path relative_path(const std::string& text, const fs::path& source, const std::string& field) {
    const fs::path path(text);
    if (path.is_absolute() || text.ends_with('/') || text.find("//") != text.npos ||
        std::ranges::any_of(path, [](const auto& component) {
            return component.empty() || component == "." || component == "..";
        })) {
        invalid(source, trf("rules.relative_path", field));
    }
    return path;
}

fs::path rule_root(const std::string& text, const fs::path& source) {
    // "." means the base itself, for rules such as Flatpak's per-application
    // cache directories below ~/.var/app.
    return text == "." ? fs::path(".") : relative_path(text, source, "root");
}

std::regex checked_regex(const std::string& pattern, const fs::path& source, const std::string& field) {
    try {
        return std::regex(pattern, std::regex::ECMAScript | std::regex::optimize);
    } catch (const std::regex_error& error) {
        invalid(source, trf("rules.regex_error", field, error.what()));
    }
}

std::string localized_label(const toml::table& table, const fs::path& source) {
    auto label = string_field(table, source, "label");
    const auto field = table["labels"];
    if (!field) {
        return label;
    }
    const auto* labels = field.as_table();
    if (labels == nullptr) {
        invalid(source, tr("rules.labels"));
    }
    for (const auto& [tag, node] : *labels) {
        const auto value = node.value_exact<std::string>();
        if (!value || value->empty() || value->find('\0') != value->npos) {
            invalid(source, tr("rules.labels"));
        }
    }

    auto language = ui_language();
    for (;;) {
        if (const auto translated = (*labels)[language].value_exact<std::string>()) {
            return *translated;
        }
        const auto separator = language.rfind('-');
        if (separator == language.npos) {
            return label;
        }
        language = language.substr(0, separator);
    }
}

CacheBase parse_cache_base(const toml::table& table, const fs::path& source) {
    const auto text = string_field(table, source, "base", true);
    if (text.empty() || text == "cache") {
        return CacheBase::cache;
    }
    if (text == "data") {
        return CacheBase::data;
    }
    if (text == "config") {
        return CacheBase::config;
    }
    if (text == "state") {
        return CacheBase::state;
    }
    if (text == "flatpak") {
        return CacheBase::flatpak;
    }
    invalid(source, trf("rules.base", text));
}

std::vector<DirectoryPattern> parse_directories(const toml::table& table, const fs::path& source) {
    const auto* patterns = table["directories"].as_array();
    if (!patterns || patterns->empty()) {
        invalid(source, tr("rules.directories"));
    }
    std::vector<DirectoryPattern> directories;
    for (const auto& pattern : *patterns) {
        const auto text = pattern.value<std::string>();
        if (!text || text->empty() || text->find('\0') != text->npos) {
            invalid(source, tr("rules.directory_item"));
        }
        DirectoryPattern components;
        // "." denotes the rule's root itself. Other entries are finite paths
        // whose components are matched independently against real names.
        if (*text != ".") {
            for (const auto& component : relative_path(*text, source, "directories")) {
                components.push_back(checked_regex(component.native(), source, "directories"));
            }
        }
        directories.push_back(std::move(components));
    }
    return directories;
}

std::string checked_required_file(const toml::table& table, const fs::path& source) {
    auto required_file = string_field(table, source, "required_file", true);
    if (!required_file.empty() &&
        (fs::path(required_file).has_parent_path() || required_file == "." || required_file == "..")) {
        invalid(source, tr("rules.required_file"));
    }
    return required_file;
}

fs::path parse_log_root(const toml::table& table, const fs::path& source) {
    const auto text = string_field(table, source, "root");
    const fs::path path(text);
    if (!path.is_absolute() || path == path.root_path() || text.ends_with('/') ||
        text.find("//") != text.npos ||
        std::ranges::any_of(path, [](const auto& component) {
            return component.empty() || component == "." || component == "..";
        })) {
        invalid(source, tr("rules.log_root"));
    }
    return path.lexically_normal();
}

std::vector<std::regex> parse_log_files(const toml::table& table, const fs::path& source) {
    const auto* patterns = table["files"].as_array();
    if (!patterns || patterns->empty()) {
        invalid(source, tr("rules.log_files"));
    }
    std::vector<std::regex> files;
    for (const auto& pattern : *patterns) {
        const auto text = pattern.value<std::string>();
        if (!text || text->empty() || text->find('\0') != std::string::npos) {
            invalid(source, tr("rules.log_files"));
        }
        (void)relative_path(*text, source, "files");
        files.push_back(checked_regex(*text, source, "files"));
    }
    return files;
}

bool supported_timestamp_format(std::string_view format) {
    if (format.empty() || format.size() > 64 || format.find('\0') != std::string_view::npos ||
        format.find('%') == std::string_view::npos) {
        return false;
    }
    for (std::size_t index = 0; index < format.size(); ++index) {
        if (format[index] != '%') {
            continue;
        }
        if (++index >= format.size()) {
            return false;
        }
        switch (format[index]) {
        case '%':
        case 'Y':
        case 'y':
        case 'm':
        case 'd':
        case 'e':
        case 'H':
        case 'M':
        case 'S':
        case 'a':
        case 'b':
        case 'B':
        case 'z':
        case 'F':
        case 'T':
        case 'R':
            break;
        default:
            return false;
        }
    }
    return true;
}

LogFileRule parse_log_rule(const toml::table& table, const fs::path& source) {
    check_keys(table, source, {"version", "type", "id", "label", "root", "files", "timestamp",
                               "timestamp_format", "labels", "base", "retention_days",
                               "clipse_orphan_images"});
    LogFileRule rule;
    rule.id = string_field(table, source, "id");
    rule.label = localized_label(table, source);
    if (const auto base = string_field(table, source, "base", true); !base.empty()) {
        if (base != "config") {
            invalid(source, tr("rules.log_base"));
        }
        rule.user_config = true;
        const auto relative = relative_path(string_field(table, source, "root"), source, "root");
        if (const auto config = xdg_home("XDG_CONFIG_HOME", ".config"); !config.empty()) {
            rule.root = (config / relative).lexically_normal();
        }
    } else {
        rule.root = parse_log_root(table, source);
    }
    if (const auto field = table["retention_days"]; field) {
        const auto days = field.value_exact<std::int64_t>();
        if (!days || *days < 1 || *days > LogFileRule::max_retention_days) {
            invalid(source, trf("rules.log_retention", LogFileRule::max_retention_days));
        }
        rule.retention_days = static_cast<unsigned>(*days);
    }
    if (const auto field = table["clipse_orphan_images"]; field) {
        const auto enabled = field.value_exact<bool>();
        if (!enabled || (*enabled && (!rule.user_config || !rule.retention_days))) {
            invalid(source, tr("rules.clipse_orphan_images"));
        }
        rule.clipse_orphan_images = *enabled;
    }
    rule.files = parse_log_files(table, source);
    rule.timestamp = checked_regex(string_field(table, source, "timestamp"), source, "timestamp");
    if (rule.timestamp.mark_count() != 1) {
        invalid(source, tr("rules.log_timestamp"));
    }
    rule.timestamp_format = string_field(table, source, "timestamp_format");
    if (!supported_timestamp_format(rule.timestamp_format)) {
        invalid(source, tr("rules.log_format"));
    }
    rule.yearless = rule.timestamp_format.find("%Y") == std::string::npos &&
                    rule.timestamp_format.find("%y") == std::string::npos &&
                    rule.timestamp_format.find("%F") == std::string::npos;
    rule.has_zone = rule.timestamp_format.find("%z") != std::string::npos;
    return rule;
}

std::vector<std::string> parse_keep(const toml::table& table, const fs::path& source) {
    const auto field = table["keep"];
    if (!field) {
        return {};
    }
    const auto* names = field.as_array();
    if (names == nullptr) {
        invalid(source, tr("rules.keep"));
    }
    std::vector<std::string> keep;
    std::set<std::string> seen;
    for (const auto& item : *names) {
        const auto name = item.value<std::string>();
        if (!name || name->empty() || name->find('\0') != name->npos ||
            name->find('/') != std::string::npos || *name == "." || *name == ".." ||
            !seen.insert(*name).second) {
            invalid(source, tr("rules.keep"));
        }
        keep.push_back(*name);
    }
    return keep;
}

CacheFileRule parse_file_rule(const toml::table& table, const fs::path& source) {
    check_keys(table, source, {"version", "type", "id", "label", "base", "root", "directories",
                               "file_pattern", "required_file", "companion_suffix", "labels"});
    CacheFileRule rule;
    rule.id = string_field(table, source, "id");
    rule.label = localized_label(table, source);
    rule.base = parse_cache_base(table, source);
    rule.root = rule_root(string_field(table, source, "root"), source);
    rule.file_pattern = checked_regex(string_field(table, source, "file_pattern"), source, "file_pattern");
    rule.required_file = checked_required_file(table, source);
    rule.companion_suffix = string_field(table, source, "companion_suffix", true);
    if (!rule.companion_suffix.empty() &&
        (rule.companion_suffix.size() < 2 || rule.companion_suffix.front() != '.' ||
         rule.companion_suffix.find('/') != std::string::npos)) {
        invalid(source, tr("rules.companion"));
    }
    rule.directories = parse_directories(table, source);
    return rule;
}

CacheDirectoryRule parse_directory_rule(const toml::table& table, const fs::path& source) {
    check_keys(table, source, {"version", "type", "id", "label", "base", "root", "directories",
                               "required_file", "keep", "labels"});
    CacheDirectoryRule rule;
    rule.id = string_field(table, source, "id");
    rule.label = localized_label(table, source);
    rule.base = parse_cache_base(table, source);
    rule.root = rule_root(string_field(table, source, "root"), source);
    rule.required_file = checked_required_file(table, source);
    rule.keep = parse_keep(table, source);
    rule.directories = parse_directories(table, source);
    return rule;
}

}  // namespace

CleanupRules load_cleanup_rules(const fs::path& directory) {
    std::vector<fs::path> sources;
    std::error_code error;
    fs::directory_iterator item(directory, error);
    const fs::directory_iterator end;
    if (error) {
        invalid(directory, error.message());
    }
    for (; item != end; item.increment(error)) {
        if (item->path().extension() == ".toml") {
            const auto status = item->symlink_status(error);
            if (error || !fs::is_regular_file(status)) {
                invalid(item->path(), error ? error.message() : tr("rules.not_regular"));
            }
            sources.push_back(item->path());
        }
    }
    if (error) {
        invalid(directory, error.message());
    }
    std::ranges::sort(sources);

    CleanupRules result{};
    bool found_pacman = false;
    std::set<std::string> ids;
    for (const auto& source : sources) {
        toml::table table;
        try {
            table = toml::parse_file(source.native());
        } catch (const toml::parse_error& error) {
            invalid(source, std::string(error.description()));
        }
        if (table["version"].value_exact<std::int64_t>() != 1) {
            invalid(source, tr("rules.version"));
        }
        const auto type = string_field(table, source, "type");
        if (type == "files") {
            auto rule = parse_file_rule(table, source);
            if (!ids.insert(rule.id).second) {
                invalid(source, trf("rules.duplicate_id", rule.id));
            }
            result.files.push_back(std::move(rule));
        } else if (type == "directories") {
            auto rule = parse_directory_rule(table, source);
            if (!ids.insert(rule.id).second) {
                invalid(source, trf("rules.duplicate_id", rule.id));
            }
            result.directories.push_back(std::move(rule));
        } else if (type == "log_files") {
            auto rule = parse_log_rule(table, source);
            if (!ids.insert(rule.id).second) {
                invalid(source, trf("rules.duplicate_id", rule.id));
            }
            result.logs.push_back(std::move(rule));
        } else if (type == "pacman") {
            check_keys(table, source, {"version", "type", "keep"});
            const auto keep = table["keep"].value_exact<std::int64_t>();
            if (found_pacman || !keep || *keep < 0 ||
                static_cast<std::uint64_t>(*keep) > std::numeric_limits<unsigned>::max()) {
                invalid(source, tr("rules.pacman"));
            }
            result.pacman_keep = static_cast<unsigned>(*keep);
            found_pacman = true;
        } else {
            invalid(source, trf("rules.unknown_type", type));
        }
    }
    if (!found_pacman) {
        invalid(directory, tr("rules.missing_pacman"));
    }
    return result;
}

fs::path default_rules_directory() {
    if (const auto* override_dir = std::getenv("PREEN_RULES_DIR");
        override_dir != nullptr && *override_dir != '\0') {
        std::error_code error;
        auto path = fs::absolute(override_dir, error);
        if (!error) {
            return path;
        }
    }
#ifdef PREEN_SOURCE_RULES_DIR
    // A build-tree binary prefers the checked-out rules; an installed binary
    // normally finds no source tree and falls back to the packaged data.
    std::error_code source_error;
    if (fs::is_directory(PREEN_SOURCE_RULES_DIR, source_error)) {
        return PREEN_SOURCE_RULES_DIR;
    }
#endif
    return PREEN_RULES_DIR;
}

std::vector<std::string> enabled_rule_ids;

void set_enabled_rule_ids(std::vector<std::string> ids) {
    enabled_rule_ids = std::move(ids);
}

const CleanupRules& default_cleanup_rules() {
    static const auto rules = [] {
        auto loaded = load_cleanup_rules(default_rules_directory());
        if (enabled_rule_ids.empty()) {
            return loaded;
        }
        const auto enabled = [](const std::string& id) {
            return std::ranges::find(enabled_rule_ids, id) != enabled_rule_ids.end();
        };
        std::erase_if(loaded.files, [&](const auto& rule) { return !enabled(rule.id); });
        std::erase_if(loaded.directories, [&](const auto& rule) { return !enabled(rule.id); });
        std::erase_if(loaded.logs, [&](const auto& rule) { return !enabled(rule.id); });
        return loaded;
    }();
    return rules;
}

}  // namespace preen
