#include "terminal_view.hpp"
#include "trash_filter.hpp"
#include "preen/trash.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <set>

namespace preen::terminal {
namespace {

enum class Page { list, details, issues, confirm, report };

using preen::ui::filtered;

std::optional<std::string> prompt(const std::string& label, int row, int width) {
    // Reserve a line for input even when the prompt is wider than the terminal.
    move(row, 0);
    clrtoeol();
    draw_line(row, width, label);
    move(row + 1, 0);
    clrtoeol();
    refresh();
    std::array<char, 256> input{};
    timeout(-1);
    echo();
    curs_set(1);
    const int result = getnstr(input.data(), std::min<int>(input.size() - 1, width - 1));
    curs_set(0);
    noecho();
    timeout(80);
    if (result == ERR) {
        return std::nullopt;
    }
    return std::string(input.data());
}

using Root = std::filesystem::path;

TrashPlan refresh_trash(const Root& path) {
    erase();
    draw_line(0, COLS, tr("trash.loading"));
    refresh();
    return preview_trash(path);
}

}  // namespace

std::optional<std::filesystem::path> select_trash_root(std::span<const TrashRoot> roots) {
    if (roots.empty()) {
        return std::nullopt;
    }
    std::size_t cursor = 0;
    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        draw_line(0, width, tr("trash.locations_title"), true);
        if (height < 6 || width < 20) {
            draw_line(0, width, tr("common.window_quit"));
        } else {
            draw_line(1, width, trf("trash.locations_summary", roots.size()));
            const auto count = static_cast<std::size_t>(height - 3);
            const auto first = cursor >= count ? cursor + 1 - count : 0;
            for (std::size_t index = first; index < roots.size() && index - first < count; ++index) {
                std::string line = roots[index].home
                    ? std::string(tr("trash.location_home"))
                    : trf("trash.location_volume", roots[index].mount.native());
                line += "  ";
                line += roots[index].root.native();
                draw_line(2 + static_cast<int>(index - first), width, line, index == cursor);
            }
            draw_line(height - 1, width, tr("vim.trash.locations_keys"));
        }
        refresh();

        const int key = getch();
        if (key == 'q' || key == 'h' || key == 27 || key == KEY_BACKSPACE) {
            return std::nullopt;
        }
        if ((key == KEY_UP || key == 'k') && cursor > 0) {
            --cursor;
        } else if ((key == KEY_DOWN || key == 'j') && cursor + 1 < roots.size()) {
            ++cursor;
        } else if (key == KEY_ENTER || key == '\r' || key == '\n' || key == 'l') {
            return roots[cursor].root;
        }
    }
}

void show_trash(const Root& root) {
    auto plan = refresh_trash(root);
    std::vector<std::size_t> visible = filtered(plan, {});
    std::set<std::size_t> selected;
    std::vector<std::size_t> pending;
    std::vector<TrashOutcome> report;
    std::string query;
    std::string notice;
    auto page = Page::list;
    auto action = TrashAction::erase;
    std::optional<unsigned> age;
    std::size_t cursor = 0;
    std::size_t detail = 0;

    const auto open_confirmation = [&](std::vector<std::size_t> selection, TrashAction operation) {
        if (selection.empty()) {
            notice = tr("trash.no_selection");
            return;
        }
        pending = std::move(selection);
        action = operation;
        page = Page::confirm;
        cursor = 0;
    };

    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        draw_line(0, width, std::string(tr("trash.title")) + "  " + root.native(), true);
        const auto rows = page == Page::list ? visible.size() :
                          page == Page::confirm ? pending.size() :
                          page == Page::issues ? plan.issues().size() :
                          page == Page::report ? report.size() : 0;
        if (height < 8 || width < 20) {
            draw_line(0, width, tr("common.window_back"));
        } else if (page == Page::details) {
            const auto& item = plan.items()[detail];
            draw_line(1, width, trf("file.name", item.name.native()));
            draw_line(2, width, trf("trash.original", item.original.native()));
            draw_line(3, width, trf("trash.deleted_at", item.deletion_date.empty()
                                               ? tr("trash.unknown_date") : item.deletion_date));
            draw_line(4, width, trf("trash.allocated", format_bytes(item.allocated_bytes)));
            draw_line(height - 1, width, tr("common.back_h"));
        } else {
            if (page == Page::list) {
                draw_line(1, width, trf("trash.summary", visible.size(), selected.size(), plan.issues().size()));
                draw_line(2, width, !notice.empty() ? notice :
                          query.empty() ? tr("trash.order") : trf("trash.filtered", query));
            } else if (page == Page::confirm) {
                std::uint64_t total = 0;
                for (const auto index : pending) {
                    total += plan.items()[index].allocated_bytes;
                }
                draw_line(1, width, action == TrashAction::erase
                          ? trf("trash.erase_summary", pending.size(), format_bytes(total))
                          : trf("trash.restore_summary", pending.size()));
                if (age) {
                    draw_line(2, width, trf("trash.age_scope", *age));
                }
            } else if (page == Page::issues) {
                draw_line(1, width, tr("trash.issues"));
            } else {
                draw_line(1, width, tr("trash.results"));
            }

            const auto count = static_cast<std::size_t>(height - 5);
            const auto first = cursor >= count ? cursor + 1 - count : 0;
            for (std::size_t row = first; row < rows && row - first < count; ++row) {
                std::string line;
                if (page == Page::list || page == Page::confirm) {
                    const auto index = page == Page::list ? visible[row] : pending[row];
                    const auto& item = plan.items()[index];
                    line = (page == Page::list ? (selected.contains(index) ? "[x] " : "[ ] ") : "") +
                           size_column(item.allocated_bytes) + "  " +
                           (item.deletion_date.empty() ? tr("trash.unknown_date") : item.deletion_date) +
                           "  " + item.original.native();
                } else if (page == Page::issues) {
                    const auto& issue = plan.issues()[row];
                    line = issue.path.native() + "  (" + issue.error.message() + ")";
                } else {
                    const auto& result = report[row];
                    line = (result.error ? (result.changed ? tr("trash.partial") : tr("cleanup.failed"))
                                         : action == TrashAction::erase ? tr("cleanup.removed") : tr("trash.restored"))
                           + "  " + result.name.native();
                    if (result.error) {
                        line += "  (" + result.error.message() + ")";
                    }
                    if (!result.retained_path.empty()) {
                        line += "  " + trf("trash.retained", result.retained_path.native());
                    }
                }
                draw_line(3 + static_cast<int>(row - first), width, line, row == cursor);
            }

            if (page == Page::list) {
                draw_line(height - 2, width, tr("trash.list_keys"));
                draw_line(height - 1, width, tr("trash.action_keys"));
            } else if (page == Page::confirm) {
                draw_line(height - 1, width, action == TrashAction::erase
                          ? tr("trash.confirm_erase") : tr("trash.confirm_restore"), true);
            } else {
                draw_line(height - 1, width, tr("common.back_h"));
            }
        }
        refresh();

        const int key = getch();
        if (key == 'q' || ((key == 'h' || key == 27) && page == Page::list)) {
            return;
        }
        if (key == 'h' || key == 27) {
            if (page != Page::list) {
                if (page == Page::report) {
                    plan = refresh_trash(root);
                    visible = filtered(plan, query);
                    selected.clear();
                }
                page = Page::list;
                cursor = 0;
                notice.clear();
                age.reset();
            }
            continue;
        }
        if ((key == KEY_UP || key == 'k') && cursor > 0) {
            --cursor;
        } else if ((key == KEY_DOWN || key == 'j') && cursor + 1 < rows) {
            ++cursor;
        } else if (page == Page::confirm && key == 'y' && height >= 8 && width >= 20) {
            erase();
            draw_line(0, width, tr("trash.working"));
            refresh();
            report = apply_trash(plan, action, pending);
            page = Page::report;
            cursor = 0;
        } else if (page == Page::list && height >= 8 && width >= 20) {
            if (key == '/' || key == 'D') {
                const auto value = prompt(tr(key == '/' ? "trash.search_prompt" : "trash.age_prompt"),
                                          height - 2, width);
                if (!value) {
                    continue;
                }
                if (key == '/') {
                    query = *value;
                    visible = filtered(plan, query);
                    selected.clear();
                    cursor = 0;
                    notice.clear();
                } else {
                    unsigned days;
                    const auto parsed = std::from_chars(value->data(), value->data() + value->size(), days);
                    if (parsed.ec != std::errc{} || parsed.ptr != value->data() + value->size()) {
                        notice = tr("trash.invalid_days");
                        continue;
                    }
                    age = days;
                    open_confirmation(trash_older_than(plan, days), TrashAction::erase);
                }
            } else if (key == 'e') {
                page = Page::issues;
                cursor = 0;
            } else if (key == 'E') {
                age.reset();
                open_confirmation(filtered(plan, {}), TrashAction::erase);
            } else if (key == 'r' || key == 'd') {
                age.reset();
                open_confirmation({selected.begin(), selected.end()},
                                  key == 'r' ? TrashAction::restore : TrashAction::erase);
            } else if (key == 'a') {
                const auto all = std::ranges::all_of(visible, [&](auto index) { return selected.contains(index); });
                selected.clear();
                if (!all) {
                    selected.insert(visible.begin(), visible.end());
                }
            } else if (key == ' ' && !visible.empty()) {
                const auto index = visible[cursor];
                if (!selected.erase(index)) {
                    selected.insert(index);
                }
            } else if ((key == KEY_ENTER || key == '\r' || key == '\n') && !visible.empty()) {
                detail = visible[cursor];
                page = Page::details;
            }
        }
    }
}

}  // namespace preen::terminal
