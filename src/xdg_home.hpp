#pragma once

#include <cstdlib>
#include <filesystem>

namespace preen {

inline std::filesystem::path xdg_home(const char* variable, const std::filesystem::path& fallback) {
    if (const auto* value = std::getenv(variable);
        value != nullptr && std::filesystem::path(value).is_absolute()) {
        return value;
    }
    if (const auto* home = std::getenv("HOME");
        home != nullptr && std::filesystem::path(home).is_absolute()) {
        return std::filesystem::path(home) / fallback;
    }
    return {};
}

}  // namespace preen
