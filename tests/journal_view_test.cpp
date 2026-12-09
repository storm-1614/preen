#include "terminal_view.hpp"

#include <chrono>
#include <clocale>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <termios.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    namespace fs = std::filesystem;
    using preen::CommandOutput;

    const fs::path root = argv[1];
    const auto journal_root = root / "journal";
    const auto machine = journal_root / "machine-id";
    fs::create_directories(machine);
    const auto archived = machine / "old.journal";
    std::ofstream(archived, std::ios::binary) << std::string(4096, 'x');
    fs::last_write_time(archived, fs::file_time_type::clock::now() - std::chrono::hours(24 * 120));

    std::uint64_t usage = 1024ULL * 1024 * 1024;
    const auto runner = [&](std::span<const std::string> args, bool interactive) -> CommandOutput {
        if (args.size() == 2 && args[1] == "--disk-usage") {
            return {0, "Archived and active journals take up " +
                           std::string(usage == 1024ULL * 1024 * 1024 ? "1.0G" : "256M") +
                           " in the file system.\n"};
        }
        if (args.size() != 2 || !args[1].starts_with("--vacuum-time=")) {
            return {1, "unexpected command"};
        }
        if (!interactive) {
            return {1, "vacuum must be interactive"};
        }
        struct termios settings {};
        if (!isendwin() || tcgetattr(STDIN_FILENO, &settings) == -1 ||
            !(settings.c_lflag & ICANON)) {
            return {1, "terminal was not restored before authorization"};
        }

        std::cerr << "mock-authentication>";
        std::cerr.flush();
        std::string answer;
        std::getline(std::cin, answer);
        if (answer != "approve") {
            return {1, "denied"};
        }
        usage = 256ULL * 1024 * 1024;
        return {0, "Vacuuming done, freed 768M\n"};
    };

    std::setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, true);
    const bool attempted = preen::terminal::show_journal_cleanup(journal_root, runner);
    endwin();
    return attempted ? 0 : 1;
}
