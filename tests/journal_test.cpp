#include "preen/journal_cleanup.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace preen;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct Fixture {
    fs::path root;
    fs::path journal_root;
    std::uint64_t usage = 1610612736;  // 1.5 GiB
    std::string usage_text = "Archived and active journals take up 1.5G in the file system.\n";
    bool malformed = false;
    int vacuum_status = 0;
    int vacuum_calls = 0;
    std::vector<std::string> last_vacuum;

    Fixture() {
        auto pattern = (fs::temp_directory_path() / "preen-journal-test-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "mkdtemp failed");
        root = pattern;
        journal_root = root / "journal" / "machine-id";
        fs::create_directories(journal_root);
    }

    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    void journal_file(const std::string& name, std::size_t bytes, int age_days) const {
        const auto path = journal_root / name;
        std::ofstream(path, std::ios::binary) << std::string(bytes, 'x');
        fs::last_write_time(path, fs::file_time_type::clock::now() -
                                      std::chrono::hours(24 * age_days));
    }

    CommandOutput run(std::span<const std::string> args, bool interactive) {
        require(!args.empty() && args.front() == "/usr/bin/journalctl",
                "journal commands must use the absolute journalctl path");
        if (args.size() == 2 && args[1] == "--disk-usage") {
            require(!interactive, "usage queries must not request the terminal");
            if (malformed) {
                return {0, "unexpected output\n"};
            }
            return {0, usage_text};
        }
        require(args.size() == 2 && args[1].starts_with("--vacuum-time="),
                "unexpected journal command");
        require(interactive, "vacuum must run interactively for authentication");
        ++vacuum_calls;
        last_vacuum.assign(args.begin(), args.end());
        if (vacuum_status == 0) {
            usage = 536870912;  // 512 MiB
            usage_text = "Archived and active journals take up 512M in the file system.\n";
        }
        return {vacuum_status, vacuum_status == 0 ? "Vacuuming done, freed 1.0G\n" : "denied\n"};
    }

    JournalRunner runner() {
        return [this](auto args, bool interactive) { return run(args, interactive); };
    }
};

void test_preview_estimate() {
    Fixture fixture;
    fixture.journal_file("old.journal", 1024 * 1024, 60);
    fixture.journal_file("recent.journal", 2 * 1024 * 1024, 2);
    fixture.journal_file("old.txt", 3 * 1024 * 1024, 60);

    const auto plan = preview_journal(fixture.root / "journal", {30}, fixture.runner());
    require(plan.error.empty(), "valid journal preview must succeed");
    require(plan.usage_bytes == 1610612736, "usage must be parsed from journalctl output");
    require(plan.estimated_bytes == 1024 * 1024,
            "estimate must count only archived journal files older than the cutoff");
    require(plan.files.size() == 1 && plan.files[0].path.filename() == "old.journal",
            "preview must list exactly the archived journal files to remove");
    require(plan.files[0].bytes == 1024 * 1024 && plan.files[0].modified_at > 0,
            "preview entries must carry size and modification time");
    require(fixture.vacuum_calls == 0, "preview must be read-only");
}

void test_confirm_and_vacuum() {
    Fixture fixture;
    fixture.journal_file("old.journal", 1024 * 1024, 60);
    const auto plan = preview_journal(fixture.root / "journal", {30}, fixture.runner());
    const auto report = clean_journal(plan, fixture.runner());
    require(fixture.vacuum_calls == 1, "confirmed cleanup must run journalctl once");
    require(fixture.last_vacuum == std::vector<std::string>{"/usr/bin/journalctl",
                                                            "--vacuum-time=30d"},
            "cleanup must pass the confirmed retention policy");
    require(report.state == JournalCleanupState::completed, "freed journal space is a completed cleanup");
    require(report.before_bytes == 1610612736 && report.after_bytes == 536870912,
            "report must measure usage before and after the vacuum");
    require(report.error.empty(), "successful cleanup must not report an error");
}

void test_nothing_to_do() {
    Fixture fixture;
    fixture.usage = 0;
    fixture.usage_text = "Archived and active journals take up 0B in the file system.\n";
    const auto plan = preview_journal(fixture.root / "journal", {7}, fixture.runner());
    require(plan.error.empty() && plan.usage_bytes == 0, "an empty journal is a valid plan");
    const auto report = clean_journal(plan, fixture.runner());
    require(report.state == JournalCleanupState::nothing_to_do && fixture.vacuum_calls == 0,
            "an empty journal must not start a privileged command");
}

void test_failure_and_malformed() {
    Fixture fixture;
    const auto plan = preview_journal(fixture.root / "journal", {30}, fixture.runner());
    fixture.vacuum_status = 1;
    const auto failed = clean_journal(plan, fixture.runner());
    require(failed.state == JournalCleanupState::failed && !failed.error.empty(),
            "a rejected vacuum must surface the native failure");

    fixture.malformed = true;
    const auto malformed = preview_journal(fixture.root / "journal", {30}, fixture.runner());
    require(!malformed.error.empty(), "unrecognized usage output must fail the preview");
    const auto not_run = clean_journal(malformed, fixture.runner());
    require(not_run.state == JournalCleanupState::failed && fixture.vacuum_calls == 1,
            "an invalid preview must not execute another vacuum");
}

void test_policy_validation() {
    Fixture fixture;
    for (const unsigned days : {0U, 3651U}) {
        const auto plan = preview_journal(fixture.root / "journal", {days}, fixture.runner());
        require(!plan.error.empty(), "out-of-range retention must be rejected");
        require(clean_journal(plan, fixture.runner()).state == JournalCleanupState::failed,
                "an invalid policy must never execute");
    }
    require(fixture.vacuum_calls == 0, "invalid policies must not reach journalctl");
}

void test_units() {
    Fixture fixture;
    for (const auto& [text, expected] : std::vector<std::pair<std::string, std::uint64_t>>{
             {"Archived and active journals take up 512M in the file system.\n", 512ULL * 1024 * 1024},
             {"Archived and active journals take up 1.5G in the file system.\n", 1610612736ULL},
             {"Archived and active journals take up 0B in the file system.\n", 0ULL},
         }) {
        fixture.usage_text = text;
        const auto plan = preview_journal(fixture.root / "journal", {30}, fixture.runner());
        require(plan.error.empty() && plan.usage_bytes == expected,
                "journal usage units must convert to bytes");
    }
}

}  // namespace

int main() {
    try {
        test_preview_estimate();
        test_confirm_and_vacuum();
        test_nothing_to_do();
        test_failure_and_malformed();
        test_policy_validation();
        test_units();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
