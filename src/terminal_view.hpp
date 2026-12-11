#pragma once

#include "preen/app_cleanup.hpp"
#include "preen/disk_sources.hpp"
#include "preen/i18n.hpp"
#include "preen/installed_packages.hpp"
#include "preen/journal_cleanup.hpp"
#include "preen/log_cleanup.hpp"
#include "preen/system_cache.hpp"
#include "preen/byte_size.hpp"
#include "ui_text.hpp"

#include <cwchar>
#include <filesystem>
#include <ncurses.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace preen::terminal {

using preen::ui::size_column;

inline void draw_line(int row, int width, std::string_view text, bool selected = false) {
    if (width <= 1) {
        return;
    }
    std::wstring display;
    std::mbstate_t decoder{};
    int columns = 0;
    while (!text.empty()) {
        wchar_t character = 0;
        const auto read = std::mbrtowc(&character, text.data(), text.size(), &decoder);
        if (read == 0 || read == static_cast<std::size_t>(-1) ||
            read == static_cast<std::size_t>(-2)) {
            character = L'?';
            decoder = {};
            text.remove_prefix(1);
        } else {
            text.remove_prefix(read);
        }
        int cells = wcwidth(character);
        if (cells < 0) {
            character = L'?';
            cells = 1;
        }
        if (columns + cells >= width) {
            break;
        }
        columns += cells;
        display.push_back(character);
    }
    if (selected) {
        attron(A_REVERSE);
    }
    mvaddwstr(row, 0, display.c_str());
    if (selected) {
        attroff(A_REVERSE);
    }
}

[[nodiscard]] std::string_view source_label(DiskCategory category);
[[nodiscard]] std::string_view source_label(const DiskSource& source);

struct OverviewChoice {
    enum class Kind { source, large_files, installed_software, app_data, quit };
    Kind kind = Kind::quit;
    std::size_t source = 0;
};

[[nodiscard]] std::optional<OverviewChoice> show_disk_overview(std::span<const DiskSource> sources);
void show_about();
void show_file_details(const std::filesystem::path& path, const std::filesystem::file_status& status,
                       std::uint64_t allocated);

void show_large_files(const std::filesystem::path& root);

void show_app_cleanup();

[[nodiscard]] bool show_app_files(const AppDataTarget& target);

[[nodiscard]] bool show_user_cache_cleanup(const std::filesystem::path& cache_home,
                                           const std::filesystem::path& focus, bool select_focus,
                                           CacheBase base = CacheBase::cache);

[[nodiscard]] bool show_apt_cache_cleanup();

[[nodiscard]] bool show_pacman_cleanup(const PacmanRunner& runner = run_pacman_command);

[[nodiscard]] bool show_system_cache_cleanup(
    const SystemCacheRunner& runner = run_system_cache_command);

[[nodiscard]] bool show_installed_software(
    const PacmanRunner& runner = run_pacman_command,
    const std::filesystem::path& database = "/var/lib/pacman/local",
    const std::filesystem::path& mountinfo = "/proc/self/mountinfo",
    std::int64_t now = 0, PackageBackend backend = PackageBackend::pacman);

[[nodiscard]] bool show_journal_cleanup(const std::filesystem::path& journal_root,
                                        const JournalRunner& runner = run_journal_command);

[[nodiscard]] bool show_system_log_cleanup(
    const std::filesystem::path& journal_root,
    const JournalRunner& journal_runner = run_journal_command,
    const LogRunner& log_runner = run_log_command);

[[nodiscard]] bool show_log_cleanup(const LogRunner& runner = run_log_command,
                                    const std::filesystem::path& config_folder = {});

[[nodiscard]] std::optional<std::filesystem::path> select_trash_root(
    std::span<const TrashRoot> roots);

void show_trash(const std::filesystem::path& root);

}  // namespace preen::terminal
