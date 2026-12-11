#include "preen/settings.hpp"

#include <cstdlib>
#include <fstream>
#include <system_error>
#include <toml++/toml.hpp>

namespace preen {
namespace {

namespace fs = std::filesystem;

std::string string_value(const toml::table& table, std::string_view key) {
    const auto value = table[key].value<std::string>();
    if (!value || value->empty() || value->find('\0') != std::string::npos) {
        return {};
    }
    return *value;
}

std::string escape_toml(std::string_view text) {
    std::string result;
    result.reserve(text.size() + 2);
    for (const char character : text) {
        switch (character) {
        case '\\':
            result += "\\\\";
            break;
        case '"':
            result += "\\\"";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            result += character;
            break;
        }
    }
    return result;
}

}  // namespace

fs::path settings_path() {
    if (const auto* override = std::getenv("PREEN_CONFIG");
        override != nullptr && *override != '\0') {
        return override;
    }
    fs::path config_home;
    if (const auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
        config_home = xdg;
    } else if (const auto* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        config_home = fs::path(home) / ".config";
    }
    if (config_home.empty()) {
        return {};
    }
    return config_home / "preen" / "config.toml";
}

UserSettings load_settings(const fs::path& path) {
    UserSettings settings;
    if (path.empty()) {
        return settings;
    }
    std::error_code error;
    if (!fs::is_regular_file(path, error)) {
        return settings;
    }
    try {
        const auto table = toml::parse_file(path.native());
        if (const auto theme = string_value(table, "theme"); !theme.empty()) {
            settings.theme = theme;
        }
        settings.language = string_value(table, "language");
        settings.frontend = string_value(table, "frontend");
        if (const auto* rules = table["rules"].as_array()) {
            for (const auto& node : *rules) {
                if (const auto value = node.value<std::string>();
                    value && !value->empty() && value->find('\0') == std::string::npos) {
                    settings.rules.push_back(*value);
                }
            }
        }
    } catch (const toml::parse_error&) {
        return UserSettings{};
    }
    return settings;
}

bool save_settings(const UserSettings& settings, const fs::path& path) {
    if (path.empty()) {
        return false;
    }
    std::error_code error;
    if (!path.parent_path().empty()) {
        fs::create_directories(path.parent_path(), error);
        if (error) {
            return false;
        }
    }
    const auto temporary = path.string() + ".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            return false;
        }
        output << "theme = \"" << escape_toml(settings.theme) << "\"\n";
        if (!settings.language.empty()) {
            output << "language = \"" << escape_toml(settings.language) << "\"\n";
        }
        if (!settings.frontend.empty()) {
            output << "frontend = \"" << escape_toml(settings.frontend) << "\"\n";
        }
        if (!settings.rules.empty()) {
            output << "rules = [";
            for (std::size_t index = 0; index < settings.rules.size(); ++index) {
                if (index != 0) {
                    output << ", ";
                }
                output << '"' << escape_toml(settings.rules[index]) << '"';
            }
            output << "]\n";
        }
        if (!output) {
            return false;
        }
    }
    fs::rename(temporary, path, error);
    if (error) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        return false;
    }
    return true;
}

}  // namespace preen
