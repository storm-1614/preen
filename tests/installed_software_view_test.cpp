#include "terminal_view.hpp"

#include <array>
#include <clocale>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <termios.h>
#include <unistd.h>

#include <fcntl.h>
#include <sys/stat.h>

namespace {

namespace fs = std::filesystem;
using preen::CommandOutput;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void write_package(const fs::path& database, const fs::path& file, std::int64_t installed_at,
                   std::uint64_t size) {
    const auto package = database / "old-app-1.0-1";
    fs::create_directories(package);
    std::ofstream desc(package / "desc");
    desc << "%NAME%\nold-app\n\n";
    desc << "%VERSION%\n1.0-1\n\n";
    desc << "%INSTALLDATE%\n" << installed_at << "\n\n";
    desc << "%SIZE%\n" << size << "\n\n";
    desc << "%REASON%\n1\n\n";
    desc << "%REQUIREDBY%\n\n";

    std::ofstream list(package / "files");
    list << "%FILES%\n" << file.native() << "\n\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    const fs::path root = argv[1];
    const fs::path database = root / "db";
    const fs::path file = root / "old-app";
    const fs::path mountinfo = root / "mountinfo";
    const std::int64_t now = 1'700'000'000;
    const std::int64_t day = 24 * 60 * 60;

    fs::create_directories(database);
    std::ofstream(file) << "package file";
    struct timespec times[2]{};
    times[0].tv_sec = now - 400 * day;
    times[1].tv_sec = now - 400 * day;
    require(utimensat(AT_FDCWD, file.c_str(), times, 0) == 0, "utimensat failed");
    write_package(database, file, now - 800 * day, 4096);
    std::ofstream(mountinfo) << "1 0 0:1 / / rw,relatime shared:1 - ext4 /dev/root rw,relatime\n";

    const auto runner = [&](std::span<const std::string> args, bool interactive) -> CommandOutput {
        if (args.size() == 2 && args[0] == "/usr/bin/pacman" && args[1] == "-Qeq") {
            require(!interactive, "explicit query must not use the terminal");
            return {0, "old-app\n"};
        }
        const std::vector<std::string> expected{"/usr/bin/sudo", "--", "/usr/bin/pacman", "-R",
                                                "--noconfirm", "--", "old-app"};
        require(std::vector<std::string>(args.begin(), args.end()) == expected,
                "removal must use the exact fixed sudo pacman -R command");
        require(interactive, "removal must hand the terminal to sudo");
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
            std::error_code ignored;
            fs::remove_all(database / "old-app-1.0-1", ignored);
            fs::remove(file, ignored);
        }
        return result;
    };

    std::setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, true);
    const bool attempted =
        preen::terminal::show_installed_software(runner, database, mountinfo, now);
    endwin();
    return attempted ? 0 : 1;
}
