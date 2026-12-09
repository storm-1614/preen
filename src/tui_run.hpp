#pragma once

#include <filesystem>
#include <optional>
#include <string_view>

namespace preen::tui {

// The ncurses frontend is the established interface and remains the default.
// The FTXUI frontend is an opt-in preview with the same screens and behaviour,
// plus vim-style motions.
int run_ncurses(const std::optional<std::filesystem::path>& directory);

#ifdef PREEN_HAVE_FTXUI
int run_ftxui(const std::optional<std::filesystem::path>& directory, std::string_view theme);
#endif

}  // namespace preen::tui
