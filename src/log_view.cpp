#include "terminal_view.hpp"
#include "terminal_handoff.hpp"
#include "log_rows.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <optional>

namespace preen::terminal {
namespace {

enum class Page { policy, confirmation, report };

constexpr std::array<unsigned, 9> kRetentionDays{1, 3, 7, 14, 30, 60, 90, 180, 365};

std::size_t retention_index(unsigned days) {
    std::size_t best = 0;
    for (std::size_t index = 0; index < kRetentionDays.size(); ++index) {
        if (kRetentionDays[index] <= days) {
            best = index;
        }
    }
    return best;
}

std::size_t cleanable_count(const LogPlan& plan) {
    return static_cast<std::size_t>(std::ranges::count_if(
        plan.files, [](const auto& file) { return file.reclaimable_bytes != 0; }));
}

}  // namespace

bool show_system_log_cleanup(const std::filesystem::path& journal_root,
                             const JournalRunner& journal_runner,
                             const LogRunner& log_runner) {
    std::size_t choice = 0;
    bool executed = false;
    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        if (height < 8 || width < 30) {
            draw_line(0, width, tr("common.window_back"));
            refresh();
            const int key = getch();
            if (key == 'q' || key == 27) {
                return executed;
            }
            continue;
        }
        draw_line(0, width, tr("logs.menu_title"), true);
        draw_line(1, width, tr("logs.menu_scope"));
        draw_line(3, width, tr("logs.menu_journal"), choice == 0);
        draw_line(4, width, tr("logs.menu_journal_hint"));
        draw_line(5, width, tr("logs.menu_files"), choice == 1);
        draw_line(6, width, tr("logs.menu_files_hint"));
        draw_line(height - 1, width, tr("logs.menu_keys"));
        refresh();

        const int key = getch();
        if (key == 'q' || key == 'h' || key == 27) {
            return executed;
        }
        if (key == 'j' || key == KEY_DOWN) {
            choice = std::min<std::size_t>(1, choice + 1);
        } else if (key == 'k' || key == KEY_UP) {
            choice = choice == 0 ? 0 : choice - 1;
        } else if (key == '\n' || key == '\r' || key == KEY_ENTER || key == 'l') {
            if (choice == 0) {
                executed = show_journal_cleanup(journal_root, journal_runner) || executed;
            } else {
                executed = show_log_cleanup(log_runner) || executed;
            }
            continue;
        }
    }
}

bool show_log_cleanup(const LogRunner& runner, const std::filesystem::path& config_folder) {
    unsigned days = kRetentionDays[4];
    auto plan = preview_logs({days, config_folder});
    std::optional<LogCleanupReport> report;
    std::string notice;
    Page page = Page::policy;
    std::size_t current = 0;
    bool executed = false;

    const LogRunner terminal_runner = [&](std::span<const std::string> arguments,
                                          bool interactive) {
        if (!interactive) {
            return runner(arguments, false);
        }
        executed = true;
        const Handoff native_terminal;
        auto result = runner(arguments, true);
        if (result.status != 0) {
            std::fputs(tr("log.return_after_failure").c_str(), stderr);
            std::fputc('\n', stderr);
            std::fflush(stderr);
            int key;
            do {
                key = std::getchar();
            } while (key != '\n' && key != EOF);
        }
        return result;
    };

    const auto change_retention = [&](int delta) {
        const auto index = retention_index(days);
        const auto target = delta < 0 ?
            (index == 0 ? index : index - 1) :
            std::min(index + 1, kRetentionDays.size() - 1);
        if (target == index) {
            return;
        }
        days = kRetentionDays[target];
        plan = preview_logs({days, config_folder});
        current = 0;
        notice.clear();
        page = Page::policy;
    };

    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        if (height < 10 || width < 30) {
            draw_line(0, width, tr("common.window_back"));
            refresh();
            const int key = getch();
            if (key == 'q' || key == 27) {
                return executed;
            }
            continue;
        }

        draw_line(0, width, plan.adjustable_retention ? trf("log.title", days) :
                  trf("log.folder_title", config_folder.native()), true);
        if (page == Page::report) {
            const auto& result = *report;
            if (result.state == LogCleanupState::failed && result.removed_bytes == 0) {
                draw_line(1, width, trf("log.error", result.error), true);
            } else {
                draw_line(1, width, trf("log.result", format_bytes(result.before_bytes),
                                        format_bytes(result.after_bytes),
                                        format_bytes(result.removed_bytes)), true);
                if (result.state == LogCleanupState::nothing_to_do) {
                    draw_line(2, width, tr("log.nothing"));
                }
                if (!result.error.empty()) {
                    draw_line(3, width, trf("log.error", result.error));
                } else {
                    draw_line(2, width, tr("log.exited"));
                }
            }
            draw_line(height - 1, width, tr("common.back_h"));
        } else if (!plan.error.empty()) {
            draw_line(1, width, plan.error, true);
            draw_line(height - 1, width, tr("common.back_h"));
        } else {
            const auto cleanable = cleanable_count(plan);
            const auto targets = cleanable + plan.image_count();
            const auto scope = tr(plan.clipse_images ? "log.clipboard_scope" : "log.scope");
            const auto columns = tr(plan.clipse_images ? "log.folder_columns" : "log.columns");
            draw_line(1, width, trf("log.summary", plan.files.size() + plan.image_count(),
                                    format_bytes(plan.total_bytes),
                                    format_bytes(plan.estimated_bytes)));
            if (page == Page::confirmation) {
                const auto summary = plan.image_count() != 0 ?
                    trf("log.mixed_confirm", cleanable, plan.image_count(), format_bytes(plan.estimated_bytes)) :
                    trf("log.confirm_summary", cleanable, format_bytes(plan.estimated_bytes));
                draw_line(2, width, summary, true);
                draw_line(3, width, config_folder.empty() ? tr("log.auth") : scope);
            } else {
                draw_line(2, width, scope);
                draw_line(3, width, targets == 0 ?
                          tr(plan.adjustable_retention ? "log.none_older" : "log.nothing") :
                                                     trf("log.files", targets,
                                                         format_bytes(plan.estimated_bytes)));
            }
            draw_line(4, width, columns);

            const auto rows_begin = 5;
            const auto reserved = page == Page::confirmation ? 6 : 7;
            const auto capacity = static_cast<std::size_t>(std::max(0, height - reserved));
            const auto first = capacity != 0 && current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first;
                 index < ui::log_row_count(plan) && index - first < capacity; ++index) {
                draw_line(rows_begin + static_cast<int>(index - first), width,
                          ui::log_row(plan, index).text,
                          index == current);
            }

            if (page == Page::confirmation) {
                draw_line(height - 1, width, tr("log.confirm_keys"), true);
            } else {
                draw_line(height - 2, width,
                          !notice.empty() ? notice :
                          tr(plan.adjustable_retention ? "log.keys" : "log.fixed_keys"));
                draw_line(height - 1, width, tr("log.back"));
            }
        }
        refresh();

        const int key = getch();
        if (key == 'q') {
            return executed;
        }
        if (key == 27 || key == 'h') {
            if (page == Page::confirmation) {
                page = Page::policy;
                notice.clear();
            } else {
                return executed;
            }
            continue;
        }
        if (page == Page::report || !plan.error.empty()) {
            continue;
        }
        const auto move_cursor = [&](int key) -> bool {
            const auto step = static_cast<std::size_t>(std::max(1, height - 8));
            const auto rows = ui::log_row_count(plan);
            const auto last = rows == 0 ? 0 : rows - 1;
            if (key == 'j' || key == KEY_DOWN) {
                if (current < last) {
                    ++current;
                }
            } else if (key == 'k' || key == KEY_UP) {
                if (current > 0) {
                    --current;
                }
            } else if (key == 'g' || key == KEY_HOME) {
                current = 0;
            } else if (key == 'G' || key == KEY_END) {
                current = last;
            } else if (key == KEY_NPAGE) {
                current = std::min(last, current + step);
            } else if (key == KEY_PPAGE) {
                current = current > step ? current - step : 0;
            } else {
                return false;
            }
            return true;
        };
        if (page == Page::confirmation) {
            if (key == 'y' && cleanable_count(plan) + plan.image_count() != 0) {
                executed = true;
                report = clean_logs(plan, terminal_runner);
                page = Page::report;
                notice.clear();
            } else {
                (void)move_cursor(key);
            }
            continue;
        }
        if (move_cursor(key)) {
            continue;
        }
        if (plan.adjustable_retention && (key == '[' || key == ']')) {
            change_retention(key == '[' ? -1 : 1);
        } else if (key == 'd') {
            if (cleanable_count(plan) + plan.image_count() == 0) {
                notice = tr(plan.adjustable_retention ? "log.none_older" : "log.nothing");
            } else {
                page = Page::confirmation;
                current = 0;
                notice.clear();
            }
        }
    }
}

}  // namespace preen::terminal
