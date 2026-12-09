#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace preen {

// User-level preferences stored in the XDG config directory. An empty
// language or frontend means "use the environment or built-in default".
struct UserSettings {
    std::string theme = "dark";
    std::string language;
    std::string frontend;
    std::vector<std::string> rules;
};

// ${PREEN_CONFIG}, or ${XDG_CONFIG_HOME:-$HOME/.config}/preen/config.toml.
[[nodiscard]] std::filesystem::path settings_path();

[[nodiscard]] UserSettings load_settings(const std::filesystem::path& path);
[[nodiscard]] bool save_settings(const UserSettings& settings,
                                 const std::filesystem::path& path);

}  // namespace preen
