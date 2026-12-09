#include "terminal_view.hpp"
#include "terminal_handoff.hpp"
#include "preen/journal_cleanup.hpp"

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

}  // namespace

bool show_journal_cleanup(const std::filesystem::path& journal_root,
                          const JournalRunner& runner) {
    unsigned days = kRetentionDays[4];
    auto plan = preview_journal(journal_root, {days}, runner);
    std::optional<JournalCleanupReport> report;
    std::string notice;
    Page page = Page::policy;
    std::size_t current = 0;
    bool executed = false;

    const JournalRunner terminal_runner = [&](std::span<const std::string> arguments,
                                              bool interactive) {
        if (!interactive) {
            return runner(arguments, false);
        }
        executed = true;
        const Handoff native_terminal;
        auto result = runner(arguments, true);
        if (result.status != 0) {
            std::fputs(tr("journal.return_after_failure").c_str(), stderr);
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
        plan = preview_journal(journal_root, {days}, runner);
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

        draw_line(0, width, trf("journal.title", days), true);
        if (page == Page::report) {
            const auto& result = *report;
            if (result.state == JournalCleanupState::failed) {
                draw_line(1, width, trf("journal.error", result.error), true);
            } else {
                const auto freed = result.before_bytes > result.after_bytes ?
                                       result.before_bytes - result.after_bytes : 0;
                draw_line(1, width, trf("journal.result", format_bytes(result.before_bytes),
                                        format_bytes(result.after_bytes), format_bytes(freed)), true);
                if (result.state == JournalCleanupState::nothing_to_do) {
                    draw_line(2, width, tr("journal.nothing"));
                }
                if (!result.error.empty()) {
                    draw_line(3, width, trf("journal.error", result.error));
                } else {
                    draw_line(2, width, tr("journal.exited"));
                }
            }
            draw_line(height - 1, width, tr("common.back_h"));
        } else if (!plan.error.empty()) {
            draw_line(1, width, plan.error, true);
            draw_line(height - 1, width, tr("common.back_h"));
        } else {
            draw_line(1, width, trf("journal.usage", format_bytes(plan.usage_bytes),
                                    format_bytes(plan.estimated_bytes)));
            draw_line(2, width, trf("journal.policy", days));
            if (page == Page::confirmation) {
                draw_line(3, width, trf("journal.confirm_summary", plan.files.size(),
                                        format_bytes(plan.estimated_bytes), days), true);
                draw_line(4, width, tr("journal.auth"));
                draw_line(5, width, tr("journal.columns"));
            } else {
                draw_line(3, width, tr("journal.scope"));
                draw_line(4, width, plan.files.empty() ? trf("journal.none_older", days) :
                                                         trf("journal.files", plan.files.size(),
                                                             days, format_bytes(plan.estimated_bytes)));
                draw_line(5, width, tr("journal.columns"));
            }

            const auto rows_begin = 6;
            const auto reserved = page == Page::confirmation ? 7 : 8;
            const auto capacity = static_cast<std::size_t>(std::max(0, height - reserved));
            const auto first = capacity != 0 && current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first;
                 index < plan.files.size() && index - first < capacity; ++index) {
                const auto& file = plan.files[index];
                const auto line = preen::ui::time_column(file.modified_at) + "  " +
                                  size_column(file.bytes) + "  " + file.path.filename().native();
                draw_line(rows_begin + static_cast<int>(index - first), width, line,
                          index == current);
            }

            if (page == Page::confirmation) {
                draw_line(height - 1, width, tr("journal.confirm_keys"), true);
            } else {
                draw_line(height - 2, width,
                          !notice.empty() ? notice : tr("journal.keys"));
                draw_line(height - 1, width, tr("journal.back"));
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
            if (key == 'j' || key == KEY_DOWN) {
                if (current + 1 < plan.files.size()) {
                    ++current;
                }
            } else if (key == 'k' || key == KEY_UP) {
                if (current > 0) {
                    --current;
                }
            } else if (key == 'g' || key == KEY_HOME) {
                current = 0;
            } else if (key == 'G' || key == KEY_END) {
                if (!plan.files.empty()) {
                    current = plan.files.size() - 1;
                }
            } else if (key == KEY_NPAGE) {
                current = std::min(plan.files.empty() ? 0 : plan.files.size() - 1,
                                   current + step);
            } else if (key == KEY_PPAGE) {
                current = current > step ? current - step : 0;
            } else {
                return false;
            }
            return true;
        };
        if (page == Page::confirmation) {
            if (key == 'y' && !plan.files.empty()) {
                report = clean_journal(plan, terminal_runner);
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
        if (key == '[' || key == ']') {
            change_retention(key == '[' ? -1 : 1);
        } else if (key == 'd') {
            if (plan.files.empty()) {
                notice = tr("journal.nothing");
            } else {
                page = Page::confirmation;
                current = 0;
                notice.clear();
            }
        }
    }
}

}  // namespace preen::terminal
