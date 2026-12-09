#pragma once

#include <ncurses.h>
#include <signal.h>

namespace preen::terminal {

// Leaves curses mode for an interactive native command and restores it after.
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

}  // namespace preen::terminal
