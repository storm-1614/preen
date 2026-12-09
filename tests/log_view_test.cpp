#include "terminal_view.hpp"

#include <algorithm>
#include <ctime>

#include <chrono>
#include <clocale>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
using namespace preen;

std::string timestamp_days_ago(int days) {
    const auto now = std::time(nullptr) - static_cast<std::time_t>(days) * 24 * 60 * 60;
    std::tm value{};
    gmtime_r(&now, &value);
    char buffer[64];
    std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%S+0000", &value);
    return buffer;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        return 2;
    }
    const fs::path root = argv[1];
    const fs::path rules = root / "rules";
    fs::create_directories(rules);
    std::ofstream(rules / "pacman.toml") << "version = 1\ntype = \"pacman\"\nkeep = 3\n";
    std::ofstream(rules / "log.toml")
        << "version = 1\n"
        << "type = \"log_files\"\n"
        << "id = \"test-log\"\n"
        << "label = \"Test log\"\n"
        << "root = \"" << root.generic_string() << "\"\n"
        << "files = ['test\\.log']\n"
        << "timestamp = '^\\[([^\\]]+)\\]'\n"
        << "timestamp_format = \"%Y-%m-%dT%H:%M:%S%z\"\n";

    const fs::path log = root / "test.log";
    const std::string new_line = "[" + timestamp_days_ago(1) + "] new\n";
    std::ofstream(log) << "header\n"
                       << "[" << timestamp_days_ago(60) << "] old\n"
                       << new_line;
    chmod(log.c_str(), 0444);
    setenv("PREEN_RULES_DIR", rules.c_str(), 1);
    setenv("TZ", "UTC", 1);
    tzset();

    const JournalRunner journal_runner = [](std::span<const std::string>, bool) -> CommandOutput {
        return {0, "Archived and active journals take up 0B in the file system.\n"};
    };
    const LogRunner log_runner = [&](std::span<const std::string> arguments,
                                     bool interactive) -> CommandOutput {
        if (!interactive) {
            return {1, "log cleanup must be interactive"};
        }
        if (arguments.empty() || !arguments[0].ends_with("preen-log-helper")) {
            return {1, "unexpected helper"};
        }
        chmod(log.c_str(), 0644);
        const auto days = 30U;
        const auto now = std::time(nullptr);
        const auto rules_snapshot = load_cleanup_rules(rules);
        const auto rule = std::ranges::find_if(rules_snapshot.logs, [](const auto& candidate) {
            return candidate.id == "test-log";
        });
        if (rule == rules_snapshot.logs.end()) {
            return {1, "missing rule"};
        }
        const auto result = truncate_log_file(log, *rule, days, now);
        if (!result.error.empty()) {
            return {1, result.error};
        }
        return {0, "removed=" + std::to_string(result.removed_bytes) + "\n"};
    };

    std::setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, true);
    const bool attempted = terminal::show_system_log_cleanup(root / "journal",
                                                              journal_runner, log_runner);
    endwin();

    std::ifstream input(log);
    const std::string content{std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>()};
    const bool truncated = content == "header\n" + new_line;
    return attempted && truncated ? 0 : 1;
}
