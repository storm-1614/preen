#include "terminal_view.hpp"
#include "preen/large_files.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace preen::terminal {
namespace {

namespace fs = std::filesystem;

constexpr std::array<std::uint64_t, 8> thresholds = {
    16, 32, 64, 128, 256, 512, 1024, 4096,
};
constexpr std::size_t default_threshold = 2;
constexpr std::size_t max_results = 200;

enum class Page { list, issues, confirm, report };

std::vector<std::string> include_globs(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    if (text.find('*') != std::string::npos || text.find('?') != std::string::npos) {
        return {text};
    }
    return {"*" + text + "*"};
}

const char* outcome_label(LargeFileTrashState state) {
    switch (state) {
    case LargeFileTrashState::moved:
        return "large.moved";
    case LargeFileTrashState::skipped:
        return "cleanup.skipped";
    case LargeFileTrashState::failed:
        return "cleanup.failed";
    }
    return "";
}

std::optional<std::string> prompt(const std::string& label, int row, int width) {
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

}  // namespace

void show_large_files(const fs::path& root) {
    LargeFileResult result;
    // visited must outlive worker: the worker may still be reporting progress
    // when an early return unwinds this function.
    std::atomic<std::uint64_t> visited{0};
    std::future<LargeFileResult> future;
    std::jthread worker;
    std::size_t threshold = default_threshold;
    std::string filter;
    std::size_t selection = 0;
    Page page = Page::list;
    std::set<std::size_t> selected;
    std::vector<std::size_t> pending;
    std::optional<LargeFileTrashResult> report;
    std::string notice;

    const auto scanning = [&] { return future.valid(); };
    const auto finish = [&] {
        if (future.valid() &&
            future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            try {
                result = future.get();
            } catch (const std::exception& error) {
                result = {};
                notice = error.what();
            }
            if (worker.joinable()) {
                worker.join();
            }
            selection = 0;
            selected.clear();
            page = Page::list;
        }
    };
    const auto start = [&] {
        if (worker.joinable()) {
            worker.request_stop();
            worker.join();
        }
        result = {};
        future = {};
        selection = 0;
        selected.clear();
        pending.clear();
        report.reset();
        page = Page::list;
        notice.clear();
        visited.store(0, std::memory_order_relaxed);
        const auto min_bytes = thresholds[threshold] * 1024ULL * 1024ULL;
        const auto globs = include_globs(filter);
        std::packaged_task<LargeFileResult(std::stop_token)> task(
            [root, min_bytes, globs, &visited](std::stop_token stop) {
                LargeFileOptions options;
                options.filter.min_bytes = min_bytes;
                options.filter.max_results = max_results;
                options.filter.include_globs = globs;
                options.stop = stop;
                options.on_progress = [&visited](std::uint64_t count) {
                    visited.store(count, std::memory_order_relaxed);
                };
                return find_large_files(root, options);
            });
        future = task.get_future();
        worker = std::jthread(std::move(task));
    };

    const auto toggle_all = [&] {
        if (selected.size() == result.files.size()) {
            selected.clear();
            return;
        }
        for (std::size_t index = 0; index < result.files.size(); ++index) {
            selected.insert(index);
        }
    };

    start();
    for (;;) {
        finish();
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        if (height < 7 || width < 20) {
            draw_line(0, width, tr("common.window_back"));
            refresh();
            const int key = getch();
            if (key == 'q' || key == 27) {
                return;
            }
            continue;
        }

        draw_line(0, width, trf("large.title", root.native()), true);
        if (scanning()) {
            draw_line(1, width, trf("large.progress", visited.load(std::memory_order_relaxed)));
            draw_line(height - 1, width, tr("large.cancel_keys"));
        } else {
            std::size_t rows = 0;
            if (page == Page::list) {
                draw_line(1, width, trf("large.summary",
                                        format_bytes(thresholds[threshold] * 1024ULL * 1024ULL),
                                        result.matched_files, result.files.size()));
                draw_line(2, width, filter.empty() ? tr("large.no_filter") :
                                                      trf("large.filter", filter));
                rows = result.files.size();
            } else if (page == Page::issues) {
                draw_line(1, width, trf("large.issues_count", result.issues.size()));
                rows = result.issues.size();
            } else if (page == Page::confirm) {
                std::uint64_t total = 0;
                for (const auto index : pending) {
                    total += result.files[index].allocated_bytes;
                }
                draw_line(1, width, trf("large.confirm_summary", pending.size(), format_bytes(total)));
                rows = pending.size();
            } else if (page == Page::report && report) {
                std::size_t moved = 0;
                for (const auto& outcome : report->outcomes) {
                    if (outcome.state == LargeFileTrashState::moved) {
                        ++moved;
                    }
                }
                draw_line(1, width, trf("large.result", moved, report->outcomes.size(),
                                        format_bytes(report->moved_bytes)));
                rows = report->outcomes.size();
            }

            const auto capacity = static_cast<std::size_t>(height - (page == Page::list ? 5 : 4));
            const auto first = selection >= capacity ? selection + 1 - capacity : 0;
            for (std::size_t index = first; index < rows && index - first < capacity; ++index) {
                std::string line;
                if (page == Page::list) {
                    const auto& file = result.files[index];
                    line = std::string(selected.contains(index) ? "[x] " : "[ ] ") +
                           size_column(file.allocated_bytes) + "  " + file.relative_path.native();
                } else if (page == Page::issues) {
                    const auto& issue = result.issues[index];
                    line = issue.path.native() + "  (" + issue.error.message() + ")";
                } else if (page == Page::confirm) {
                    const auto& file = result.files[pending[index]];
                    line = size_column(file.allocated_bytes) + "  " + file.relative_path.native();
                } else if (page == Page::report && report) {
                    const auto& outcome = report->outcomes[index];
                    line = std::string(tr(outcome_label(outcome.state))) + "  " + outcome.path.native();
                    if (outcome.error) {
                        line += "  (" + outcome.error.message() + ")";
                    }
                }
                draw_line(3 + static_cast<int>(index - first), width, line, index == selection);
            }
            if (page == Page::list && rows == 0) {
                draw_line(3, width, trf("large.no_files",
                                        format_bytes(thresholds[threshold] * 1024ULL * 1024ULL)));
            }

            if (page == Page::list) {
                const auto selected_total = [&] {
                    std::uint64_t bytes = 0;
                    for (const auto index : selected) {
                        if (index < result.files.size()) {
                            bytes += result.files[index].allocated_bytes;
                        }
                    }
                    return bytes;
                }();
                draw_line(height - 2, width, notice.empty()
                              ? (selected.empty()
                                     ? trf("large.issues_count", result.issues.size())
                                     : trf("large.selected", selected.size(),
                                           format_bytes(selected_total)))
                              : notice);
                draw_line(height - 1, width, tr("large.keys"));
            } else if (page == Page::issues) {
                draw_line(height - 1, width, tr("large.issue_keys"));
            } else if (page == Page::confirm) {
                draw_line(height - 1, width, tr("large.confirm_keys"));
            } else {
                draw_line(height - 1, width, tr("large.back_keys"));
            }
        }
        refresh();

        const int key = getch();
        if (key == 'q') {
            return;
        }
        if (key == 27 || key == 'h') {
            if (scanning()) {
                if (worker.joinable()) {
                    worker.request_stop();
                }
            } else if (page == Page::list) {
                return;
            } else if (page == Page::report) {
                start();
            } else {
                page = Page::list;
                selection = 0;
            }
            continue;
        }
        if (scanning()) {
            continue;
        }
        const auto rows = page == Page::issues ? result.issues.size() :
                          page == Page::confirm ? pending.size() :
                          page == Page::report ? (report ? report->outcomes.size() : 0) :
                                                 result.files.size();
        if (key == KEY_UP || key == 'k') {
            if (selection > 0) {
                --selection;
            }
        } else if (key == KEY_DOWN || key == 'j') {
            if (selection + 1 < rows) {
                ++selection;
            }
        } else if (page == Page::confirm) {
            if (key == 'y') {
                std::vector<LargeFile> files;
                files.reserve(pending.size());
                for (const auto index : pending) {
                    if (index < result.files.size()) {
                        files.push_back(result.files[index]);
                    }
                }
                report = trash_large_files(root, files);
                selected.clear();
                pending.clear();
                page = Page::report;
                selection = 0;
            }
        } else if (page == Page::report) {
            // Handled by h/Esc above.
        } else if (page == Page::issues) {
            if (key == 'e') {
                page = Page::list;
                selection = 0;
            }
        } else if (key == ' ') {
            if (!result.files.empty()) {
                if (selected.erase(selection) == 0) {
                    selected.insert(selection);
                }
            }
        } else if (key == 'a') {
            toggle_all();
        } else if (key == 'd') {
            if (selected.empty()) {
                notice = tr("large.no_selection");
            } else {
                pending.assign(selected.begin(), selected.end());
                page = Page::confirm;
                selection = 0;
            }
        } else if (key == 'e') {
            if (!result.issues.empty()) {
                page = Page::issues;
                selection = 0;
            } else {
                notice = tr("large.no_issues");
            }
        } else if (key == 'r') {
            start();
        } else if (key == '[') {
            if (threshold > 0) {
                --threshold;
                start();
            }
        } else if (key == ']') {
            if (threshold + 1 < thresholds.size()) {
                ++threshold;
                start();
            }
        } else if (key == '/') {
            const auto value = prompt(tr("large.filter_prompt"), height - 2, width);
            if (value) {
                filter = *value;
                start();
            }
        } else if ((key == KEY_ENTER || key == '\r' || key == '\n' || key == 'l') &&
                   !result.files.empty()) {
            const auto& file = result.files[selection];
            std::error_code error;
            const auto status = fs::symlink_status(file.path, error);
            if (error) {
                notice = tr("scan.open_failed");
            } else {
                show_file_details(file.path, status, file.allocated_bytes);
            }
        }
    }
}

}  // namespace preen::terminal
