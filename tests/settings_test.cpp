#include "preen/cleanup_rules.hpp"
#include "preen/settings.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

namespace fs = std::filesystem;
using preen::UserSettings;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

}  // namespace

int main() {
    try {
        auto pattern = (fs::temp_directory_path() / "preen-settings-test-XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        const fs::path directory(pattern);
        const auto path = directory / "config.toml";

        const auto missing = preen::load_settings(path);
        require(missing.theme == "dark" && missing.language.empty() &&
                    missing.frontend.empty() && missing.rules.empty(),
                "missing config should return defaults");
        require(!preen::save_settings(missing, {}), "empty config path should fail");

        UserSettings expected;
        expected.theme = "light";
        expected.language = "zh-CN";
        expected.frontend = "ncurses";
        expected.rules = {"thumbnails", "yay-build-dirs"};
        require(preen::save_settings(expected, path), "save should succeed");
        const auto loaded = preen::load_settings(path);
        require(loaded.theme == expected.theme, "theme should round-trip");
        require(loaded.language == expected.language, "language should round-trip");
        require(loaded.frontend == expected.frontend, "frontend should round-trip");
        require(loaded.rules == expected.rules, "rules should round-trip");

        {
            std::ofstream extra(path, std::ios::app);
            extra << "future_field = \"ignored\"\n";
        }
        const auto extra = preen::load_settings(path);
        require(extra.theme == "light" && extra.rules == expected.rules,
                "unknown fields should be ignored");

        {
            std::ofstream broken(path, std::ios::trunc);
            broken << "theme = [\n";
        }
        const auto broken = preen::load_settings(path);
        require(broken.theme == "dark" && broken.language.empty(),
                "invalid config should fall back to defaults");

        preen::set_enabled_rule_ids({"desktop-thumbnails", "yay-build-dirs"});
        const auto& rules = preen::default_cleanup_rules();
        require(rules.files.size() == 1 && rules.files.front().id == "desktop-thumbnails",
                "enabled file rules should be filtered");
        require(rules.directories.size() == 1 &&
                    rules.directories.front().id == "yay-build-dirs",
                "enabled directory rules should be filtered");
        require(rules.logs.empty(), "disabled log rules should be filtered");

        std::error_code ignored;
        fs::remove_all(directory, ignored);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
