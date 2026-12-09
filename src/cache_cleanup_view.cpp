#include "terminal_view.hpp"
#include "preen/cache_cleanup.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>

namespace preen::terminal {
namespace {

enum class Page { preview, issues, confirm, report };

std::string_view outcome_label(CleanupState state) {
    switch (state) {
    case CleanupState::removed:
        return tr("cleanup.removed");
    case CleanupState::skipped:
        return tr("cleanup.skipped");
    case CleanupState::failed:
        return tr("cleanup.failed");
    }
    return "";
}

struct CandidateRow {
    std::filesystem::path name;
    bool folder = false;
    std::vector<std::size_t> members;
    std::uint64_t bytes = 0;
};

std::vector<CandidateRow> rows_in(const std::vector<CleanupCandidate>& candidates,
                                  const std::filesystem::path& folder) {
    std::map<std::filesystem::path, CandidateRow> by_name;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto relative = candidates[i].relative_path.lexically_relative(folder);
        if (relative.empty() || *relative.begin() == "..") {
            continue;
        }
        const auto name = *relative.begin();
        auto& row = by_name[name];
        row.folder = std::next(relative.begin()) != relative.end();
        row.members.push_back(i);
        row.bytes += candidates[i].estimated_bytes;
    }
    std::vector<CandidateRow> rows;
    for (auto& [name, row] : by_name) {
        row.name = name;
        rows.push_back(std::move(row));
    }
    return rows;
}

}  // namespace

bool show_user_cache_cleanup(const std::filesystem::path& cache_home,
                             const std::filesystem::path& focus, bool select_focus) {
    const auto plan = preview_user_cache(cache_home);
    const auto& candidates = plan.candidates();
    const auto& issues = plan.issues();
    std::vector<bool> selected(candidates.size());
    std::size_t selected_count = 0;
    std::uint64_t estimated = 0;
    std::optional<CleanupReport> report;
    std::size_t current = 0;
    std::size_t preview_cursor = 0;
    std::filesystem::path folder = ".";
    std::vector<std::size_t> confirmed;
    Page page = Page::preview;

    const auto is_selected = [&](std::size_t index) { return selected[index]; };
    const auto change_selection = [&](std::size_t index, bool marked) {
        if (marked == selected[index]) {
            return;
        }
        selected[index] = marked;
        if (marked) {
            ++selected_count;
            estimated += candidates[index].estimated_bytes;
        } else {
            --selected_count;
            estimated -= candidates[index].estimated_bytes;
        }
    };

    if (!focus.empty()) {
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const auto relative = candidates[i].relative_path.lexically_relative(focus);
            if (!relative.empty() && *relative.begin() != "..") {
                folder = select_focus || relative == "." ? focus.parent_path() : focus;
                if (select_focus) {
                    change_selection(i, true);
                }
            }
        }
        if (folder.empty()) {
            folder = ".";
        }
    }
    auto entries = rows_in(candidates, folder);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].name == focus.filename()) {
            current = i;
            break;
        }
    }

    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        const auto rows = page == Page::preview ? entries.size() :
                          page == Page::confirm ? confirmed.size() :
                          page == Page::issues ? issues.size() : report->size();
        if (height < 7) {
            draw_line(0, width, tr("common.window_back"));
        } else {
            auto display_root = cache_home;
            if (folder != "." && page == Page::preview) {
                display_root /= folder;
            }
            draw_line(0, width, trf("cleanup.title", display_root.native()), true);
            if (page == Page::report) {
                const auto removed = std::count_if(report->begin(), report->end(), [](const auto& result) {
                    return result.state == CleanupState::removed;
                });
                draw_line(1, width, trf("cleanup.result", removed, report->size()));
            } else {
                draw_line(1, width, trf("cleanup.selected", selected_count, candidates.size(), format_bytes(estimated)));
                draw_line(2, width, trf("cleanup.read_errors", issues.size()));
            }

            const auto capacity = static_cast<std::size_t>(height - (page == Page::preview ? 5 : 4));
            const auto first = current >= capacity ? current - capacity + 1 : 0;
            for (std::size_t index = first; index < rows && index - first < capacity; ++index) {
                std::string line;
                if (page == Page::report) {
                    const auto& entry = (*report)[index];
                    line = std::string(outcome_label(entry.state)) + "  " + entry.relative_path.native();
                    if (entry.error) {
                        line += "  (" + entry.error.message() + ")";
                    }
                } else if (page == Page::issues) {
                    line = issues[index].path.native() + "  (" + issues[index].error.message() + ")";
                } else if (page == Page::confirm) {
                    const auto& entry = candidates[confirmed[index]];
                    line = size_column(entry.estimated_bytes) + "  " + entry.relative_path.native() +
                           "  [" + entry.rule_label + "]";
                } else {
                    const auto& entry = entries[index];
                    const auto count = static_cast<std::size_t>(std::ranges::count_if(entry.members, is_selected));
                    line = count == entry.members.size() ? "[x] " : count == 0 ? "[ ] " : "[-] ";
                    line += size_column(entry.bytes) + "  " + entry.name.native();
                    if (entry.folder) {
                        line += "/  (" + trf("common.item_count", entry.members.size()) + ")";
                    }
                }
                draw_line(3 + static_cast<int>(index - first), width, line, index == current);
            }

            if (page == Page::confirm) {
                draw_line(height - 1, width, tr("cleanup.confirm"), true);
            } else if (page == Page::preview) {
                draw_line(height - 2, width, tr("cleanup.keys"));
                draw_line(height - 1, width, tr("cleanup.confirm_keys"));
            } else if (page == Page::issues) {
                draw_line(height - 1, width, tr("cleanup.issue_keys"));
            } else {
                draw_line(height - 1, width, tr("common.move_back"));
            }
        }
        refresh();

        const int key = getch();
        if (key == 'q') {
            return report.has_value();
        }
        if ((key == KEY_UP || key == 'k') && current > 0) {
            --current;
        } else if ((key == KEY_DOWN || key == 'j') && current + 1 < rows) {
            ++current;
        } else if (page == Page::confirm) {
            if (key == 'y' && height >= 7) {
                report = clean_user_cache(plan, confirmed);
                current = 0;
                page = Page::report;
            } else if (key == 27) {
                current = preview_cursor;
                page = Page::preview;
            }
        } else if (key == 27) {
            return report.has_value();
        } else if (key == 'e' && page != Page::report) {
            if (page == Page::preview) {
                preview_cursor = current;
                page = Page::issues;
                current = 0;
            } else {
                current = preview_cursor;
                page = Page::preview;
            }
        } else if (page == Page::preview) {
            if (key == ' ' && !entries.empty()) {
                const auto& members = entries[current].members;
                const bool mark = !std::ranges::all_of(members, is_selected);
                for (const auto index : members) {
                    change_selection(index, mark);
                }
            } else if (key == 'a') {
                const bool mark = !std::ranges::all_of(entries, [&](const auto& entry) {
                    return std::ranges::all_of(entry.members, is_selected);
                });
                for (const auto& entry : entries) {
                    for (const auto index : entry.members) {
                        change_selection(index, mark);
                    }
                }
            } else if ((key == 'l' || key == KEY_ENTER || key == '\n' || key == '\r') &&
                       !entries.empty() && entries[current].folder) {
                folder = (folder / entries[current].name).lexically_normal();
                entries = rows_in(candidates, folder);
                current = 0;
            } else if (key == 'h' && folder != ".") {
                folder = folder.parent_path();
                if (folder.empty()) {
                    folder = ".";
                }
                entries = rows_in(candidates, folder);
                current = 0;
            } else if (key == 'd' && selected_count != 0 && height >= 7) {
                confirmed.clear();
                for (std::size_t index = 0; index < selected.size(); ++index) {
                    if (selected[index]) {
                        confirmed.push_back(index);
                    }
                }
                preview_cursor = current;
                current = 0;
                page = Page::confirm;
            }
        }
    }
}

}  // namespace preen::terminal
