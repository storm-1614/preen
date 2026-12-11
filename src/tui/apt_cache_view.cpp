#include "preen/package_manager.hpp"
#include "terminal_handoff.hpp"
#include "terminal_view.hpp"

namespace preen::terminal {

bool show_apt_cache_cleanup() {
    const auto& manager = package_manager(PackageBackend::apt);
    const auto runner = manager.runner();
    auto plan = manager.preview_cache({}, runner);
    std::string notice;
    std::size_t first = 0;
    bool executed = false;
    bool finished = false;
    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        draw_line(0, width, tr("apt.cache_title"), true);
        draw_line(1, width, trf("apt.cache_summary", plan.candidates.size(), format_bytes(plan.estimated_bytes())));
        draw_line(2, width, tr("apt.cache_scope"));
        if (plan.partial_unreadable) {
            draw_line(3, width, tr("apt.cache_partial"));
        }
        const auto& message = plan.error.empty() ? notice : plan.error;
        if (!message.empty()) {
            draw_line(4, width, message, true);
        }
        for (int row = 5; row < height - 1 && first + row - 5 < plan.candidates.size(); ++row) {
            draw_line(row, width, plan.candidates[first + row - 5].path.native());
        }
        const bool can_clean = height >= 7 && !finished && plan.error.empty() &&
                               (!plan.candidates.empty() || plan.partial_unreadable);
        if (height >= 7) {
            draw_line(height - 1, width, tr(can_clean ? "apt.cache_confirm" : "common.back"));
        }
        refresh();
        const int key = getch();
        if (key == 'q' || key == 'h' || key == 27) {
            return executed;
        }
        if ((key == 'j' || key == KEY_DOWN) && first + 1 < plan.candidates.size()) {
            ++first;
        } else if ((key == 'k' || key == KEY_UP) && first > 0) {
            --first;
        } else if (key == 'y' && can_clean) {
            const auto result = manager.clean_cache(plan, [&](auto args, bool interactive) {
                executed = true;
                const Handoff terminal;
                return runner(args, interactive);
            });
            plan = result.refreshed;
            first = 0;
            finished = result.state != PackageCacheCleanupState::changed;
            notice = !result.error.empty() ? result.error :
                std::string(tr(finished ? "apt.cache_done" : "apt.cache_changed"));
        }
    }
}

}  // namespace preen::terminal
