#include "preen/package_manager.hpp"
#include "preen/scan.hpp"
#include "preen/disk_sources.hpp"
#include "preen/cache_cleanup.hpp"
#include "terminal_view.hpp"
#include "tui_run.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <ncurses.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using preen::ScanResult;
using preen::tr;
using preen::trf;

using preen::DiskCategory;
using preen::DiskSource;
using preen::terminal::show_disk_overview;
using preen::terminal::source_label;

class Terminal {
public:
    Terminal() {
        initscr();
        cbreak();
        noecho();
        keypad(stdscr, true);
        curs_set(0);
        set_escdelay(25);
        timeout(80);
    }
    ~Terminal() { endwin(); }

    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;
};

using preen::terminal::draw_line;
using preen::terminal::size_column;

std::optional<fs::path> choose_trash_root(const fs::path& fallback) {
    const auto roots = preen::discover_trash_roots();
    if (roots.size() <= 1) {
        return roots.empty() ? fallback : roots.front().root;
    }
    return preen::terminal::select_trash_root(roots);
}

class View {
public:
    View(std::span<const DiskSource> sources, std::size_t start, bool overview)
        : sources_(sources), source_(start), can_return_to_overview_(overview) {}

    bool run() {
        start_scan(sources_[source_].root);
        for (;;) {
            if (result_pending() && future_.wait_for(std::chrono::milliseconds(0)) ==
                                    std::future_status::ready) {
                finish_scan();
            }
            draw();
            const int key = getch();
            if (key == 'q') {
                return false;
            }
            if (can_return_to_overview_ && parents_.empty() && (key == 'h' || key == KEY_BACKSPACE)) {
                return true;
            }
            handle_key(key);
        }
    }

private:
    [[nodiscard]] bool result_pending() const { return future_.valid(); }

    void start_scan(fs::path root) {
        root_ = std::move(root);
        result_ = {};
        selection_ = 0;
        issues_visible_ = false;
        notice_.clear();
        visited_.store(0, std::memory_order_relaxed);
        std::packaged_task<ScanResult(std::stop_token)> task(
            [this, root = root_](std::stop_token stop) {
                return preen::scan_directory(root, {
                    stop,
                    [this](std::uint64_t count) { visited_.store(count, std::memory_order_relaxed); }
                });
            });
        future_ = task.get_future();
        worker_ = std::jthread(std::move(task));
    }

    void finish_scan() {
        result_ = future_.get();
        std::stable_sort(result_.entries.begin(), result_.entries.end(),
                         [](const auto& left, const auto& right) {
                             return left.allocated_bytes > right.allocated_bytes;
                         });
    }

    [[nodiscard]] std::size_t row_count() const {
        return issues_visible_ ? result_.issues.size() : result_.entries.size();
    }

    void handle_key(int key) {
        if (result_pending()) {
            if (key == 27) {
                worker_.request_stop();
            }
            return;
        }
        switch (key) {
        case '\t':
            source_ = (source_ + 1) % sources_.size();
            parents_.clear();
            start_scan(sources_[source_].root);
            break;
        case 'c':
            open_cleanup(false);
            break;
        case ' ':
            open_cleanup(true);
            break;
        case 'r':
            start_scan(root_);
            break;
        case 'e':
            issues_visible_ = !issues_visible_;
            selection_ = 0;
            notice_.clear();
            break;
        case KEY_UP:
        case 'k':
            if (selection_ > 0) {
                --selection_;
            }
            break;
        case KEY_DOWN:
        case 'j':
            if (selection_ + 1 < row_count()) {
                ++selection_;
            }
            break;
        case KEY_ENTER:
        case '\r':
        case '\n':
        case 'l':
            open_selected();
            break;
        case KEY_BACKSPACE:
        case 'h':
            if (!parents_.empty()) {
                auto parent = std::move(parents_.back());
                parents_.pop_back();
                start_scan(std::move(parent));
            }
            break;
        }
    }

    [[nodiscard]] fs::path cleanup_path(const fs::path& entry) const {
        if (sources_[source_].category != DiskCategory::application_cache) {
            return {};
        }
        const auto relative = (root_ / entry).lexically_relative(sources_[source_].root);
        return preen::user_cache_path_supported(relative, preen::default_cleanup_rules(),
                                                sources_[source_].cache_base) ?
                   relative :
                   fs::path{};
    }

    [[nodiscard]] bool can_clean_config_logs() const {
        const auto& source = sources_[source_];
        return source.category == DiskCategory::application_cache &&
               source.cache_base == preen::CacheBase::config && preen::has_config_log_rules(root_);
    }

    void open_cleanup(bool select_entry) {
        const auto& source = sources_[source_];
        if (source.category == DiskCategory::application_cache) {
            if (!select_entry && can_clean_config_logs()) {
                if (preen::terminal::show_log_cleanup(preen::run_log_command, root_)) {
                    start_scan(root_);
                }
                return;
            }
            fs::path focus;
            if (!issues_visible_ && !result_.entries.empty()) {
                focus = cleanup_path(result_.entries[selection_].name);
            }
            if (focus.empty() && select_entry) {
                notice_ = tr("scan.select_checkbox");
                return;
            }
            if (focus.empty()) {
                focus = cleanup_path({});
            }
            if (preen::terminal::show_user_cache_cleanup(source.root, focus, select_entry,
                                                         source.cache_base)) {
                start_scan(root_);
            }
        } else if (source.category == DiskCategory::trash && !select_entry) {
            if (const auto root = choose_trash_root(source.root)) {
                preen::terminal::show_trash(*root);
            }
            start_scan(root_);
        } else if (source.category == DiskCategory::package_cache && !select_entry) {
            const bool executed = source.package_backend == preen::PackageBackend::apt
                ? preen::terminal::show_apt_cache_cleanup()
                : preen::terminal::show_pacman_cleanup();
            if (executed) {
                start_scan(root_);
            }
        } else if (source.category == DiskCategory::system_logs && !select_entry &&
                   preen::terminal::show_system_log_cleanup(
                       source.root / "journal", preen::run_journal_command,
                       preen::run_log_command)) {
            start_scan(root_);
        }
    }

    void open_selected() {
        if (issues_visible_ || result_.entries.empty()) {
            return;
        }
        auto child = root_ / result_.entries[selection_].name;
        std::error_code error;
        const auto status = fs::symlink_status(child, error);
        if (error) {
            notice_ = tr("scan.open_failed");
        } else if (!fs::is_directory(status)) {
            preen::terminal::show_file_details(child, status,
                                                       result_.entries[selection_].allocated_bytes);
        } else {
            parents_.push_back(root_);
            start_scan(std::move(child));
        }
    }

    void draw() const {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        if (height < 7) {
            draw_line(0, width, tr("common.window_quit"));
            refresh();
            return;
        }
        draw_line(0, width, std::string(source_label(sources_[source_])) + "  " + root_.native(), true);
        if (result_pending()) {
            draw_line(1, width, trf("scan.visited", visited_.load(std::memory_order_relaxed)));
            draw_line(height - 1, width, tr("scan.cancel_keys"));
        } else {
            const std::string_view status = result_.cancelled ? std::string_view(tr("scan.partial")) : std::string_view{};
            draw_line(1, width, trf("scan.summary", status, preen::format_bytes(result_.allocated_bytes),
                                   result_.issues.size()));
            draw_line(2, width, issues_visible_ ? tr("scan.errors") : tr("scan.columns"));
            const auto capacity = static_cast<std::size_t>(height - 5);
            const auto first = selection_ >= capacity ? selection_ - capacity + 1 : 0;
            for (std::size_t index = first; index < row_count() && index - first < capacity; ++index) {
                std::string line;
                if (issues_visible_) {
                    const auto& issue = result_.issues[index];
                    line = issue.path.native() + "  (" + issue.error.message() + ")";
                } else {
                    const auto& entry = result_.entries[index];
                    const auto marker = cleanup_path(entry.name).empty() ? "    " : "[ ] ";
                    line = marker + size_column(entry.allocated_bytes) + "   " + entry.name.native();
                }
                draw_line(3 + static_cast<int>(index - first), width, line, index == selection_);
            }
            std::string hint;
            if (sources_[source_].category == DiskCategory::application_cache) {
                hint = tr(can_clean_config_logs() ? "scan.config_log_hint" : "scan.cache_hint");
            } else if (sources_[source_].category == DiskCategory::trash) {
                hint = tr("trash.open_hint");
            } else if (sources_[source_].category == DiskCategory::package_cache) {
                hint = tr(sources_[source_].package_backend == preen::PackageBackend::apt
                              ? "apt.cache_hint" : "scan.pacman_hint");
            } else if (sources_[source_].category == DiskCategory::system_cache) {
                hint = tr("scan.system_cache_hint");
            } else if (sources_[source_].category == DiskCategory::system_logs) {
                hint = tr("journal.open_hint");
            }
            draw_line(height - 2, width, notice_.empty() ? hint : notice_);
            draw_line(height - 1, width, tr("scan.keys"));
        }
        refresh();
    }

    std::span<const DiskSource> sources_;
    std::size_t source_;
    bool can_return_to_overview_;
    fs::path root_;
    std::vector<fs::path> parents_;
    ScanResult result_;
    std::size_t selection_ = 0;
    bool issues_visible_ = false;
    std::string notice_;
    std::atomic<std::uint64_t> visited_{0};
    std::future<ScanResult> future_;
    std::jthread worker_;
};

}  // namespace

namespace preen::tui {

int run_ncurses(const std::optional<std::filesystem::path>& directory) {
    const Terminal terminal;
    if (directory) {
        const std::vector<DiskSource> sources{{DiskCategory::directory, *directory}};
        View(sources, 0, false).run();
        return 0;
    }
    const auto sources = preen::discover_disk_sources();
    const auto home = [] {
        if (const auto* value = std::getenv("HOME"); value != nullptr) {
            return fs::path(value);
        }
        return fs::path(".");
    }();
    while (const auto choice = show_disk_overview(sources)) {
        if (choice->kind == preen::terminal::OverviewChoice::Kind::large_files) {
            preen::terminal::show_large_files(home);
            continue;
        }
        if (choice->kind == preen::terminal::OverviewChoice::Kind::app_data) {
            preen::terminal::show_app_cleanup();
            continue;
        }
        if (choice->kind == preen::terminal::OverviewChoice::Kind::installed_software) {
            const auto backend = preen::system_package_backend();
            (void)preen::terminal::show_installed_software(
                preen::package_manager(backend).runner(), {}, "/proc/self/mountinfo", 0, backend);
            continue;
        }
        const auto selected = choice->source;
        if (sources[selected].category == DiskCategory::system_cache) {
            (void)preen::terminal::show_system_cache_cleanup();
            continue;
        }
        if (sources[selected].category == DiskCategory::trash) {
            const auto roots = preen::discover_trash_roots();
            if (roots.size() > 1) {
                while (const auto root = preen::terminal::select_trash_root(roots)) {
                    preen::terminal::show_trash(*root);
                }
            } else if (roots.empty()) {
                preen::terminal::show_trash(sources[selected].root);
            } else {
                preen::terminal::show_trash(roots.front().root);
            }
            continue;
        }
        if (!View(sources, selected, true).run()) {
            break;
        }
    }
    return 0;
}

}  // namespace preen::tui
