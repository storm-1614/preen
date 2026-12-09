#include "terminal_view.hpp"
#include "preen/large_files.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <optional>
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

std::vector<std::string> include_globs(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    if (text.find('*') != std::string::npos || text.find('?') != std::string::npos) {
        return {text};
    }
    return {"*" + text + "*"};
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
    bool issues_visible = false;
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
        issues_visible = false;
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
            draw_line(1, width, trf("large.summary", format_bytes(thresholds[threshold] * 1024ULL * 1024ULL),
                                   result.matched_files, result.files.size()));
            const auto filter_text = filter.empty() ? tr("large.no_filter") : trf("large.filter", filter);
            draw_line(2, width, filter_text);
            const auto rows = issues_visible ? result.issues.size() : result.files.size();
            if (rows == 0 && !issues_visible) {
                draw_line(3, width, trf("large.no_files",
                                        format_bytes(thresholds[threshold] * 1024ULL * 1024ULL)));
            }
            const auto capacity = static_cast<std::size_t>(height - 5);
            const auto first = selection >= capacity ? selection + 1 - capacity : 0;
            for (std::size_t index = first; index < rows && index - first < capacity; ++index) {
                std::string line;
                if (issues_visible) {
                    const auto& issue = result.issues[index];
                    line = issue.path.native() + "  (" + issue.error.message() + ")";
                } else {
                    const auto& file = result.files[index];
                    line = size_column(file.allocated_bytes) + "  " + file.relative_path.native();
                }
                draw_line(3 + static_cast<int>(index - first), width, line, index == selection);
            }
            if (issues_visible) {
                draw_line(height - 1, width, tr("large.issue_keys"));
            } else {
                draw_line(height - 2, width, notice.empty() ? trf("large.issues_count",
                                                                  result.issues.size()) : notice);
                draw_line(height - 1, width, tr("large.keys"));
            }
        }
        refresh();

        const int key = getch();
        if (key == 'q') {
            return;
        }
        if (key == 27) {
            if (scanning()) {
                if (worker.joinable()) {
                    worker.request_stop();
                }
            } else if (issues_visible) {
                issues_visible = false;
                selection = 0;
            } else {
                return;
            }
            continue;
        }
        if (scanning()) {
            continue;
        }
        const auto rows = issues_visible ? result.issues.size() : result.files.size();
        if (key == KEY_UP || key == 'k') {
            if (selection > 0) {
                --selection;
            }
        } else if (key == KEY_DOWN || key == 'j') {
            if (selection + 1 < rows) {
                ++selection;
            }
        } else if (key == 'e') {
            if (issues_visible) {
                issues_visible = false;
            } else if (!result.issues.empty()) {
                issues_visible = true;
            } else {
                notice = tr("large.no_issues");
            }
            selection = 0;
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
        } else if (key == '/' && !issues_visible) {
            const auto value = prompt(tr("large.filter_prompt"), height - 2, width);
            if (value) {
                filter = *value;
                start();
            }
        } else if ((key == KEY_ENTER || key == '\r' || key == '\n' || key == 'l') &&
                   !issues_visible && !result.files.empty()) {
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
