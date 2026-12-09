#include "terminal_view.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <optional>
#include <signal.h>

namespace preen::terminal {
namespace {

class Handoff {
public:
    Handoff() {
        struct sigaction ignore {};
        ignore.sa_handler = SIG_IGN;
        sigemptyset(&ignore.sa_mask);
        restore_int_ = sigaction(SIGINT, &ignore, &interrupt_) == 0;
        restore_quit_ = sigaction(SIGQUIT, &ignore, &quit_) == 0;
        def_prog_mode();
        endwin();
    }

    ~Handoff() {
        reset_prog_mode();
        clearok(stdscr, true);
        if (restore_int_) {
            sigaction(SIGINT, &interrupt_, nullptr);
        }
        if (restore_quit_) {
            sigaction(SIGQUIT, &quit_, nullptr);
        }
    }

    Handoff(const Handoff&) = delete;
    Handoff& operator=(const Handoff&) = delete;

private:
    struct sigaction interrupt_ {};
    struct sigaction quit_ {};
    bool restore_int_ = false;
    bool restore_quit_ = false;
};

struct PackageGroup {
    std::string name;
    std::uint64_t estimated_bytes = 0;
    std::vector<std::size_t> archives;
};

std::vector<PackageGroup> package_groups(const PacmanPlan& plan) {
    std::map<std::string, PackageGroup> by_name;
    for (std::size_t i = 0; i < plan.candidates.size(); ++i) {
        const auto& candidate = plan.candidates[i];
        auto& group = by_name[candidate.package];
        group.estimated_bytes += candidate.estimated_bytes;
        group.archives.push_back(i);
    }
    std::vector<PackageGroup> groups;
    for (auto& [name, group] : by_name) {
        group.name = name;
        groups.push_back(std::move(group));
    }
    return groups;
}

enum class Page { packages, archives, confirmation, report };

}  // namespace

bool show_pacman_cleanup(const PacmanRunner& runner) {
    unsigned keep = configured_pacman_keep();
    auto catalog = preview_pacman(PacmanPolicy{keep, {}}, runner);
    auto groups = package_groups(catalog);
    std::set<std::string> selected;
    PacmanPlan confirmed;
    std::size_t current = 0;
    std::size_t focused_group = 0;
    bool executed = false;
    std::string notice;
    std::optional<PacmanCleanupReport> report;
    Page page = Page::packages;

    const PacmanRunner terminal_runner = [&](auto arguments, bool interactive) {
        if (!interactive) {
            return runner(arguments, false);
        }
        executed = true;
        const Handoff native_terminal;
        std::fputs(tr("pacman.running").c_str(), stderr);
        std::fputc('\n', stderr);
        std::fflush(stderr);
        auto result = runner(arguments, true);
        if (result.status != 0) {
            std::fputs(tr("pacman.return_after_failure").c_str(), stderr);
            std::fputc('\n', stderr);
            std::fflush(stderr);
            int key;
            do {
                key = std::getchar();
            } while (key != '\n' && key != EOF);
        }
        return result;
    };

    const auto refresh_catalog = [&] {
        catalog = preview_pacman(PacmanPolicy{keep, {}}, runner);
        groups = package_groups(catalog);
        std::erase_if(selected, [&](const auto& name) {
            return std::ranges::none_of(groups, [&](const auto& group) { return group.name == name; });
        });
        current = 0;
        notice.clear();
    };

    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        const auto rows = page == Page::packages ? groups.size() :
                          page == Page::archives ? groups[focused_group].archives.size() :
                          page == Page::confirmation ? confirmed.candidates.size() : 0;
        if (height < 7) {
            draw_line(0, width, tr("common.window_back"));
        } else {
            draw_line(0, width, trf("pacman.title", keep), true);
            if (page == Page::report) {
                draw_line(1, width, trf("pacman.result", report->missing_after, confirmed.candidates.size()));
                draw_line(2, width, report->error.empty() ? tr("pacman.exited") : report->error);
                draw_line(height - 1, width, tr("common.back"));
            } else if (!catalog.error.empty()) {
                draw_line(1, width, catalog.error);
                draw_line(height - 1, width, tr("common.back"));
            } else {
                std::uint64_t estimate = 0;
                if (page == Page::confirmation) {
                    for (const auto& candidate : confirmed.candidates) {
                        estimate += candidate.estimated_bytes;
                    }
                    draw_line(1, width, trf("pacman.confirm_summary", confirmed.policy.packages.size(), rows, format_bytes(estimate)));
                    draw_line(2, width, notice.empty() ?
                              (keep == 0 ? tr("pacman.keep_zero") :
                               tr("pacman.recompute")) : notice);
                } else if (page == Page::archives) {
                    draw_line(1, width, trf("pacman.archives", groups[focused_group].name, rows));
                    draw_line(2, width, tr("pacman.package_policy"));
                } else {
                    for (const auto& group : groups) {
                        if (selected.contains(group.name)) {
                            estimate += group.estimated_bytes;
                        }
                    }
                    draw_line(1, width, trf("pacman.selection", selected.size(), groups.size(), format_bytes(estimate)));
                    draw_line(2, width, notice.empty() ?
                              (groups.empty() ? tr("pacman.empty") :
                               tr("pacman.scope")) : notice);
                }

                const auto capacity = static_cast<std::size_t>(height - (page == Page::packages ? 5 : 4));
                const auto first = current >= capacity ? current - capacity + 1 : 0;
                for (std::size_t i = first; i < rows && i - first < capacity; ++i) {
                    std::string line;
                    if (page == Page::packages) {
                        const auto& group = groups[i];
                        line = selected.contains(group.name) ? "[x] " : "[ ] ";
                        line += size_column(group.estimated_bytes) + "  " + group.name + "  (" +
                                trf("common.item_count", group.archives.size()) + ")";
                    } else {
                        const auto& candidate = page == Page::archives ?
                            catalog.candidates[groups[focused_group].archives[i]] : confirmed.candidates[i];
                        line = size_column(candidate.estimated_bytes) + "  " + candidate.path.native();
                    }
                    draw_line(3 + static_cast<int>(i - first), width, line, i == current);
                }
                if (page == Page::confirmation) {
                    if (confirmed.candidates.empty()) {
                        draw_line(height - 1, width, tr("pacman.no_candidates"));
                    } else {
                        draw_line(height - 1, width, tr("pacman.confirm"), true);
                    }
                } else if (page == Page::archives) {
                    draw_line(height - 1, width, tr("pacman.archive_keys"));
                } else {
                    draw_line(height - 2, width, tr("pacman.keys"));
                    draw_line(height - 1, width, tr("pacman.confirm_keys"));
                }
            }
        }
        refresh();

        const int key = getch();
        if (key == 'q') {
            return executed;
        }
        if (key == 27 || key == 'h') {
            if (page == Page::confirmation || page == Page::archives) {
                page = Page::packages;
                current = focused_group;
                notice.clear();
            } else if (key == 27) {
                return executed;
            }
        } else if ((key == KEY_UP || key == 'k') && current > 0) {
            --current;
        } else if ((key == KEY_DOWN || key == 'j') && current + 1 < rows) {
            ++current;
        } else if (page == Page::confirmation && key == 'y' && height >= 7 &&
                   !confirmed.candidates.empty()) {
            auto result = clean_pacman(confirmed, terminal_runner);
            if (result.state == PacmanCleanupState::changed) {
                confirmed = std::move(result.refreshed);
                current = 0;
                notice = tr("pacman.changed");
            } else {
                report = std::move(result);
                page = Page::report;
                current = 0;
            }
        } else if (page == Page::packages && catalog.error.empty()) {
            if (key == ' ' && !groups.empty()) {
                const auto& name = groups[current].name;
                if (!selected.erase(name)) {
                    selected.insert(name);
                }
            } else if (key == 'a') {
                const bool all = selected.size() == groups.size();
                selected.clear();
                if (!all) {
                    for (const auto& group : groups) {
                        selected.insert(group.name);
                    }
                }
            } else if ((key == 'l' || key == KEY_ENTER || key == '\n' || key == '\r') && !groups.empty()) {
                focused_group = current;
                current = 0;
                page = Page::archives;
            } else if (key == '[' && keep > 0) {
                --keep;
                refresh_catalog();
            } else if (key == ']' && keep < std::numeric_limits<unsigned>::max()) {
                ++keep;
                refresh_catalog();
            } else if (key == 'd' && height >= 7) {
                if (selected.empty()) {
                    notice = tr("pacman.select_first");
                    continue;
                }
                PacmanPolicy policy{keep, {selected.begin(), selected.end()}};
                auto preview = preview_pacman(std::move(policy), runner);
                if (!preview.error.empty()) {
                    notice = std::move(preview.error);
                } else {
                    confirmed = std::move(preview);
                    focused_group = current;
                    current = 0;
                    page = Page::confirmation;
                    notice.clear();
                }
            }
        }
    }
}

}  // namespace preen::terminal
