#include "terminal_view.hpp"
#include "terminal_handoff.hpp"
#include "preen/system_cache.hpp"

#include <algorithm>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace preen::terminal {
namespace {

enum class Page { list, confirm, report };

std::string entry_text(const SystemCacheEntry& entry) {
    std::string text = system_cache_label(entry.id) + "  " + entry.path.native();
    if (entry.issues != 0) {
        text += "  (" + trf("system_cache.issues", entry.issues) + ")";
    }
    return text;
}

}  // namespace

bool show_system_cache_cleanup(const SystemCacheRunner& runner) {
    auto entries = discover_system_caches();
    std::vector<bool> selected(entries.size());
    std::vector<std::size_t> confirmed;
    std::optional<std::vector<SystemCacheOutcome>> report;
    std::size_t selected_count = 0;
    std::uint64_t estimated = 0;
    std::size_t current = 0;
    std::size_t confirm_cursor = 0;
    std::string notice;
    Page page = Page::list;
    bool executed = false;

    const auto change_selection = [&](std::size_t index, bool marked) {
        if (index >= selected.size() || selected[index] == marked) {
            return;
        }
        selected[index] = marked;
        if (marked) {
            ++selected_count;
            estimated += entries[index].bytes;
        } else {
            --selected_count;
            estimated -= entries[index].bytes;
        }
    };

    const SystemCacheRunner terminal_runner = [&](std::span<const std::string> arguments,
                                                   bool interactive) {
        if (!interactive) {
            return runner(arguments, false);
        }
        executed = true;
        const Handoff native_terminal;
        auto result = runner(arguments, true);
        if (result.status != 0) {
            std::fputs(tr("system_cache.return_after_failure").c_str(), stderr);
            std::fputc('\n', stderr);
            std::fflush(stderr);
            int key;
            do {
                key = std::getchar();
            } while (key != '\n' && key != EOF);
        }
        return result;
    };

    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        const auto rows = page == Page::list ? entries.size() :
                          page == Page::confirm ? confirmed.size() :
                          report ? report->size() : 0;
        if (height < 8 || width < 40) {
            draw_line(0, width, tr("common.window_back"));
        } else {
            draw_line(0, width, tr("system_cache.title"), true);
            if (page == Page::report) {
                const auto cleaned = static_cast<std::size_t>(
                    std::ranges::count_if(*report, [](const auto& outcome) {
                        return outcome.cleaned;
                    }));
                draw_line(1, width, trf("system_cache.result", cleaned, report->size()), true);
                draw_line(2, width, tr("system_cache.report_keys"));
            } else if (page == Page::confirm) {
                draw_line(1, width, trf("system_cache.confirm_summary", selected_count,
                                        format_bytes(estimated)), true);
                draw_line(2, width, tr("system_cache.confirm"));
                draw_line(3, width, tr("system_cache.auth"));
            } else {
                draw_line(1, width, trf("system_cache.summary", selected_count,
                                        format_bytes(estimated)));
                draw_line(2, width, tr("system_cache.columns"));
            }

            const auto first_row = page == Page::list ? 3 : 4;
            const auto reserved = page == Page::confirm ? 5 : 6;
            const auto capacity = static_cast<std::size_t>(std::max(0, height - reserved));
            const auto first = capacity != 0 && current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first; index < rows && index - first < capacity; ++index) {
                std::string line;
                if (page == Page::report) {
                    const auto& outcome = (*report)[index];
                    line = std::string(outcome.cleaned ? tr("system_cache.cleaned") :
                                                        tr("system_cache.failed")) +
                           "  " + system_cache_label(outcome.id);
                    if (!outcome.error.empty()) {
                        line += "  (" + outcome.error + ")";
                    }
                } else if (page == Page::confirm) {
                    const auto& entry = entries[confirmed[index]];
                    line = size_column(entry.bytes) + "  " + entry_text(entry);
                } else {
                    const auto& entry = entries[index];
                    const auto marker = selected[index] ? "[x] " : "[ ] ";
                    line = marker + size_column(entry.bytes) + "  " + entry_text(entry);
                }
                draw_line(first_row + static_cast<int>(index - first), width, line,
                          index == current);
            }

            if (page == Page::list && entries.empty()) {
                draw_line(height - 2, width, tr("system_cache.nothing"));
            }
            if (page == Page::confirm) {
                draw_line(height - 1, width, tr("system_cache.confirm_keys"), true);
            } else if (page == Page::report) {
                draw_line(height - 1, width, tr("system_cache.report_keys"));
            } else {
                draw_line(height - 2, width, notice.empty() ? tr("system_cache.keys") : notice);
                draw_line(height - 1, width, tr("system_cache.back"));
            }
        }
        refresh();

        const int key = getch();
        if (key == 'q') {
            return executed;
        }
        if (key == 27 || key == 'h') {
            if (page == Page::confirm) {
                page = Page::list;
                current = confirm_cursor;
                notice.clear();
            } else {
                return executed;
            }
            continue;
        }
        if (page == Page::report) {
            continue;
        }

        const auto move = [&](int key) -> bool {
            const auto step = static_cast<std::size_t>(std::max(1, height - 7));
            if (key == 'j' || key == KEY_DOWN) {
                if (current + 1 < rows) {
                    ++current;
                }
            } else if (key == 'k' || key == KEY_UP) {
                if (current > 0) {
                    --current;
                }
            } else if (key == 'g' || key == KEY_HOME) {
                current = 0;
            } else if (key == 'G' || key == KEY_END) {
                if (rows != 0) {
                    current = rows - 1;
                }
            } else if (key == KEY_NPAGE) {
                current = std::min(rows == 0 ? 0 : rows - 1, current + step);
            } else if (key == KEY_PPAGE) {
                current = current > step ? current - step : 0;
            } else {
                return false;
            }
            return true;
        };

        if (page == Page::confirm) {
            if (key == 'y' && !confirmed.empty()) {
                std::vector<SystemCacheEntry> chosen;
                for (const auto index : confirmed) {
                    chosen.push_back(entries[index]);
                }
                report = clean_system_caches(chosen, terminal_runner);
                page = Page::report;
                current = 0;
                notice.clear();
            } else {
                (void)move(key);
            }
            continue;
        }
        if (move(key)) {
            continue;
        }
        if (key == ' ') {
            if (!entries.empty()) {
                change_selection(current, !selected[current]);
            }
        } else if (key == 'a') {
            const bool mark = !std::ranges::all_of(selected, [](bool value) { return value; });
            for (std::size_t index = 0; index < selected.size(); ++index) {
                change_selection(index, mark);
            }
        } else if (key == 'd') {
            if (selected_count == 0) {
                notice = tr("system_cache.no_selection");
            } else {
                confirmed.clear();
                for (std::size_t index = 0; index < selected.size(); ++index) {
                    if (selected[index]) {
                        confirmed.push_back(index);
                    }
                }
                page = Page::confirm;
                confirm_cursor = current;
                current = 0;
                notice.clear();
            }
        }
    }
}

}  // namespace preen::terminal
