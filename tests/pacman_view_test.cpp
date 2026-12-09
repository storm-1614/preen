#include "terminal_view.hpp"

#include <algorithm>
#include <array>
#include <clocale>
#include <fstream>
#include <termios.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    namespace fs = std::filesystem;
    using preen::CommandOutput;

    const fs::path root = argv[1];
    const auto archive = root / "package-1-1-x86_64.pkg.tar.zst";
    std::ofstream(archive) << "test";
    const auto runner = [&](std::span<const std::string> args, bool interactive) -> CommandOutput {
        if (args.front() == "/usr/bin/pacman-conf") {
            return {0, root.native() + "\n"};
        }
        const auto keep = std::ranges::find(args, "--keep");
        const auto targets = std::ranges::find(args, "--");
        if (interactive && (keep == args.end() || keep + 1 == args.end() || *(keep + 1) != "2" ||
                            targets == args.end() || targets + 1 == args.end() ||
                            *(targets + 1) != "package" || targets + 2 != args.end())) {
            return {1, "removal must use the chosen retention and package"};
        }
        if (!interactive) {
            std::string output = "==> Candidate packages:\n" + archive.native();
            output += '\0';
            output += "\n==> finished dry run: 1 candidates (disk space saved: 4 B)\n";
            return {0, output};
        }

        struct termios settings {};
        if (!isendwin() || tcgetattr(STDIN_FILENO, &settings) == -1 ||
            !(settings.c_lflag & ICANON)) {
            return {1, "terminal was not restored before authorization"};
        }

        const std::array<std::string, 3> fake_auth{
            "/usr/bin/bash", "-c",
            "printf 'mock-authentication>' >&2; read -rs answer; test \"$answer\" = approve"
        };
        const auto result = preen::run_pacman_command(fake_auth, true);
        if (result.status == 0) {
            fs::remove(archive);
        }
        return result;
    };

    std::setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, true);
    const bool attempted = preen::terminal::show_pacman_cleanup(runner);
    endwin();
    return attempted ? 0 : 1;
}
