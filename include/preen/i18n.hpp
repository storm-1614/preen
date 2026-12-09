#pragma once

#include <format>
#include <string>
#include <string_view>

namespace preen {

// Must be called before the first translation lookup.
void set_ui_language(std::string_view language);

[[nodiscard]] std::string_view ui_language();
[[nodiscard]] const std::string& tr(std::string_view key);

template <typename... Args>
[[nodiscard]] std::string trf(std::string_view key, Args&&... args) {
    return std::vformat(tr(key), std::make_format_args(args...));
}

}  // namespace preen
