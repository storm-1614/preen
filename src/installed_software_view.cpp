#include "preen/package_manager.hpp"
#include "terminal_view.hpp"
#include "terminal_handoff.hpp"

#include <algorithm>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace preen::terminal {
namespace {

enum class Page { list, confirmation, report };

constexpr std::array<unsigned, 4> kThresholds{90, 180, 365, 730};

std::string usage_text(const InstalledPackage& package) {
    if (!package.access_time_evidence) {
        return std::string(tr("installed.unknown_used"));
    }
    return trf("installed.last_used",
               ui::time_column(static_cast<std::time_t>(package.last_used_at)));
}

}  // namespace

bool show_installed_software(const PacmanRunner& runner,
                             const std::filesystem::path& database,
                             const std::filesystem::path& mountinfo, std::int64_t now,
                             PackageBackend backend) {
    const bool apt = backend == PackageBackend::apt;
    const auto& manager = package_manager(backend);
    const PackageScanOptions options{mountinfo, "/proc", now, database, {}, {}};
    const auto read_packages = [&] { return manager.scan_installed(options, runner); };
    erase();
    int height, width;
    getmaxyx(stdscr, height, width);
    draw_line(0, width, tr(apt ? "apt.loading" : "installed.loading"));
    refresh();

    auto scan = read_packages();
    std::size_t threshold = 1;
    auto rows = classify_installed_software(scan, kThresholds[threshold]);
    std::set<std::string> selected;
    PackageRemovalPlan confirmed;
    std::optional<PackageRemovalReport> report;
    std::size_t current = 0;
    std::size_t preview_cursor = 0;
    bool executed = false;
    std::string notice;
    Page page = Page::list;

    const auto refresh_rows = [&] {
        rows = classify_installed_software(scan, kThresholds[threshold]);
        std::erase_if(selected, [&](const std::string& name) {
            return std::ranges::none_of(rows, [&](const auto& row) {
                return row.package.name == name && row.state == PackageDisuseState::unused;
            });
        });
        if (current >= rows.size()) {
            current = rows.empty() ? 0 : rows.size() - 1;
        }
    };

    const auto rescan = [&] {
        scan = read_packages();
        refresh_rows();
        selected.clear();
        report.reset();
        page = Page::list;
        current = 0;
    };

    const PacmanRunner terminal_runner = [&](auto arguments, bool interactive) {
        if (!interactive) {
            return runner(arguments, false);
        }
        executed = true;
        const Handoff native_terminal;
        std::fputs(tr(apt ? "apt.running" : "installed.running").c_str(), stderr);
        std::fputc('\n', stderr);
        std::fflush(stderr);
        auto result = runner(arguments, true);
        if (result.status != 0) {
            std::fputs(tr("installed.return_after_failure").c_str(), stderr);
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
        getmaxyx(stdscr, height, width);
        erase();
        const auto rows_count = page == Page::confirmation ? confirmed.packages.size() :
                                page == Page::report ? 0 : rows.size();
        if (height < 7) {
            draw_line(0, width, tr("common.window_back"));
        } else {
            draw_line(0, width, trf("installed.title", kThresholds[threshold]), true);
            if (!scan.error.empty()) {
                draw_line(1, width, scan.error);
                draw_line(height - 1, width, tr("common.back"));
            } else if (page == Page::report) {
                draw_line(1, width, trf("installed.result", report ? report->removed : 0,
                                        confirmed.packages.size()));
                draw_line(2, width, report && !report->error.empty() ? report->error :
                                                                       tr(apt ? "apt.exited" : "installed.exited"));
                draw_line(3, width, tr(apt ? "apt.result_note" : "installed.result_note"));
                draw_line(height - 1, width, tr("installed.back"));
            } else {
                if (page == Page::confirmation) {
                    draw_line(1, width, trf("installed.confirm_summary",
                                            confirmed.packages.size(),
                                            format_bytes(confirmed.estimated_bytes)));
                    draw_line(2, width, tr("installed.confirm_warning"));
                } else {
                    std::uint64_t estimate = 0;
                    std::size_t unused = 0;
                    for (const auto& row : rows) {
                        if (row.state == PackageDisuseState::unused) {
                            ++unused;
                        }
                        if (selected.contains(row.package.name)) {
                            estimate += row.package.installed_bytes;
                        }
                    }
                    draw_line(1, width, trf("installed.summary", unused, rows.size(),
                                            format_bytes(estimate)));
                    draw_line(2, width, trf("installed.threshold", kThresholds[threshold]));
                }

                const auto capacity = static_cast<std::size_t>(height - 5);
                const auto first = current >= capacity ? current + 1 - capacity : 0;
                for (std::size_t index = first; index < rows_count && index - first < capacity;
                     ++index) {
                    std::string line;
                    if (page == Page::confirmation) {
                        const auto& package = confirmed.packages[index];
                        line = size_column(package.installed_bytes) + "  " + package.name + "  " +
                               package.version;
                    } else {
                        const auto& row = rows[index];
                        const bool selectable = row.state == PackageDisuseState::unused;
                        line = selected.contains(row.package.name) ? "[x] " :
                               selectable ? "[ ] " : "    ";
                        line += size_column(row.package.installed_bytes) + "  " +
                                usage_text(row.package) + "  " + row.package.name;
                        if (!selectable && row.state != PackageDisuseState::no_evidence) {
                            line += "  [" + std::string(tr(package_disuse_state_key(row.state))) + "]";
                        }
                    }
                    draw_line(3 + static_cast<int>(index - first), width, line, index == current);
                }

                if (page == Page::confirmation) {
                    draw_line(height - 1, width, tr("installed.confirm_keys"), true);
                } else {
                    if (!notice.empty()) {
                        draw_line(height - 2, width, notice);
                    } else if (!scan.access_time_tracking) {
                        draw_line(height - 2, width, tr("installed.no_evidence"));
                    } else if (!scan.issues.empty()) {
                        draw_line(height - 2, width, trf("installed.issues", scan.issues.size()));
                    } else if (rows.empty()) {
                        draw_line(height - 2, width, tr("installed.empty"));
                    }
                    draw_line(height - 1, width, tr("installed.keys"));
                }
            }
        }
        refresh();

        const int key = getch();
        if (key == 'q') {
            return executed;
        }
        if (key == 27 || key == 'h') {
            if (page == Page::confirmation) {
                page = Page::list;
                current = preview_cursor;
                notice.clear();
            } else if (page == Page::report) {
                rescan();
            } else {
                return executed;
            }
            continue;
        }
        if (!scan.error.empty()) {
            continue;
        }
        if (page == Page::report) {
            continue;
        }
        if ((key == KEY_UP || key == 'k') && current > 0) {
            --current;
        } else if ((key == KEY_DOWN || key == 'j') && current + 1 < rows_count) {
            ++current;
        } else if (page == Page::confirmation && key == 'y' && height >= 7 &&
                   !confirmed.packages.empty()) {
            auto result = remove_packages(confirmed, terminal_runner, database, mountinfo, now);
            if (result.state == PackageRemovalState::changed) {
                const auto detail = result.refreshed.error.empty()
                                        ? std::string(tr("installed.changed"))
                                        : result.refreshed.error;
                scan = read_packages();
                refresh_rows();
                selected.clear();
                page = Page::list;
                current = 0;
                notice = detail;
            } else {
                report = std::move(result);
                page = Page::report;
                current = 0;
            }
        } else if (page == Page::list) {
            if (key == ' ' && !rows.empty()) {
                const auto& row = rows[current];
                if (row.state != PackageDisuseState::unused) {
                    notice = trf("installed.select_blocked", row.package.name,
                                 tr(package_disuse_state_key(row.state)));
                } else if (!selected.erase(row.package.name)) {
                    selected.insert(row.package.name);
                    notice.clear();
                }
            } else if (key == 'a') {
                const bool all = std::ranges::all_of(rows, [&](const auto& row) {
                    return row.state != PackageDisuseState::unused ||
                           selected.contains(row.package.name);
                });
                selected.clear();
                if (!all) {
                    for (const auto& row : rows) {
                        if (row.state == PackageDisuseState::unused) {
                            selected.insert(row.package.name);
                        }
                    }
                }
                notice.clear();
            } else if (key == '[' && threshold > 0) {
                --threshold;
                refresh_rows();
                notice.clear();
            } else if (key == ']' && threshold + 1 < kThresholds.size()) {
                ++threshold;
                refresh_rows();
                notice.clear();
            } else if (key == 'r') {
                rescan();
            } else if (key == 'd' && height >= 7) {
                if (selected.empty()) {
                    notice = tr("installed.select_first");
                    continue;
                }
                std::vector<std::string> names(selected.begin(), selected.end());
                auto plan = preview_package_removal(scan, names, kThresholds[threshold]);
                if (!plan.error.empty()) {
                    notice = std::move(plan.error);
                } else {
                    confirmed = std::move(plan);
                    preview_cursor = current;
                    current = 0;
                    page = Page::confirmation;
                    notice.clear();
                }
            }
        }
    }
}

}  // namespace preen::terminal
