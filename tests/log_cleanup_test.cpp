#include "preen/cleanup_rules.hpp"
#include "preen/app_cleanup.hpp"
#include "preen/log_cleanup.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
using namespace preen;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::string read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void write_file(const fs::path& path, std::string_view content) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::time_t utc(int year, int month, int day, int hour = 0, int minute = 0, int second = 0) {
    std::tm time{};
    time.tm_year = year - 1900;
    time.tm_mon = month - 1;
    time.tm_mday = day;
    time.tm_hour = hour;
    time.tm_min = minute;
    time.tm_sec = second;
    return timegm(&time);
}

std::string stamp(std::time_t time) {
    std::tm value{};
    gmtime_r(&time, &value);
    char buffer[64];
    std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%S+0000", &value);
    return buffer;
}

struct Fixture {
    fs::path root;
    fs::path rules_dir;
    fs::path log;

    Fixture() {
        auto pattern = (fs::temp_directory_path() / "preen-log-test-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "mkdtemp failed");
        root = pattern;
        rules_dir = root / "rules";
        fs::create_directories(rules_dir);
        write_file(rules_dir / "pacman.toml", "version = 1\ntype = \"pacman\"\nkeep = 3\n");
        log = root / "test.log";
        write_rule("test-log", "test\\.log", "^\\[([^\\]]+)\\]", "%Y-%m-%dT%H:%M:%S%z");
    }

    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    void write_rule(const std::string& id, const std::string& files, const std::string& timestamp,
                    const std::string& format) {
        std::string text = "version = 1\n";
        text += "type = \"log_files\"\n";
        text += "id = \"" + id + "\"\n";
        text += "label = \"Test log\"\n";
        text += "root = \"" + root.generic_string() + "\"\n";
        text += "files = ['" + files + "']\n";
        text += "timestamp = '" + timestamp + "'\n";
        text += "timestamp_format = \"" + format + "\"\n";
        write_file(rules_dir / (id + ".toml"), text);
    }

    CleanupRules rules() const { return load_cleanup_rules(rules_dir); }
};

void test_preview_and_truncate() {
    Fixture fixture;
    const auto now = utc(2024, 6, 10);
    const std::string old_one = "[" + stamp(utc(2024, 1, 1)) + "] old one\n";
    const std::string old_two = "[" + stamp(utc(2024, 1, 2)) + "] old two\n";
    const std::string new_one = "[" + stamp(utc(2024, 6, 1)) + "] new one\n";
    const std::string new_two = "[" + stamp(utc(2024, 6, 2)) + "] new two\n";
    const std::string content = "header\n" + old_one + old_two + new_one + "continuation\n" + new_two;
    write_file(fixture.log, content);

    const auto plan = preview_logs(fixture.rules(), {30}, now);
    require(plan.error.empty(), "valid preview must succeed");
    require(plan.files.size() == 1, "one rule-matched file must be previewed");
    require(plan.files[0].path == fixture.log, "preview must carry the matched path");
    require(plan.files[0].bytes == content.size(), "preview must carry the total size");
    require(plan.files[0].reclaimable_bytes == old_one.size() + old_two.size(),
            "only the old prefix must be reclaimable");
    require(plan.estimated_bytes == old_one.size() + old_two.size(),
            "estimated bytes must sum the old prefixes");
    require(read_file(fixture.log) == content, "preview must be read-only");

    const auto report = clean_logs(plan, {}, now);
    require(report.state == LogCleanupState::completed, "writable log must be truncated directly");
    require(report.truncated_files == 1, "one file must be reported as truncated");
    require(report.error.empty(), "successful cleanup must not report an error");
    const std::string expected = "header\n" + new_one + "continuation\n" + new_two;
    require(read_file(fixture.log) == expected,
            "truncation must keep the header and all newer entries");
    require(report.after_bytes == expected.size(), "report must measure the file after truncation");
    require(report.removed_bytes == content.size() - expected.size(),
            "report must measure removed bytes");
}

void test_all_old_keeps_header() {
    Fixture fixture;
    const auto now = utc(2024, 6, 10);
    const std::string header = "log starts here\n";
    const std::string old = "[" + stamp(utc(2024, 1, 1)) + "] old\n";
    write_file(fixture.log, header + old + old);

    const auto plan = preview_logs(fixture.rules(), {30}, now);
    require(plan.files.size() == 1 && plan.estimated_bytes == 2 * old.size(),
            "all old entries must be reclaimable");
    const auto report = clean_logs(plan, {}, now);
    require(report.state == LogCleanupState::completed, "all-old cleanup must complete");
    require(read_file(fixture.log) == header, "the leading header must survive");
}

void test_no_old_content() {
    Fixture fixture;
    const auto now = utc(2024, 6, 10);
    const std::string content = "[" + stamp(utc(2024, 6, 1)) + "] new\n";
    write_file(fixture.log, content);

    const auto plan = preview_logs(fixture.rules(), {30}, now);
    require(plan.files.size() == 1 && plan.estimated_bytes == 0,
            "recent-only content must have no reclaimable prefix");
    const auto report = clean_logs(plan, {}, now);
    require(report.state == LogCleanupState::nothing_to_do,
            "nothing-to-do cleanup must not truncate");
    require(read_file(fixture.log) == content, "recent content must be unchanged");
}

void test_out_of_order_is_not_truncated() {
    Fixture fixture;
    const auto now = utc(2024, 6, 10);
    const std::string content = "[" + stamp(utc(2024, 6, 2)) + "] new\n" +
                                "[" + stamp(utc(2024, 1, 1)) + "] old\n";
    write_file(fixture.log, content);

    const auto plan = preview_logs(fixture.rules(), {30}, now);
    require(plan.files.size() == 1 && plan.estimated_bytes == 0,
            "a newer line before an older line must disable prefix truncation");
}

void test_yearless_rollover() {
    Fixture fixture;
    fixture.write_rule("syslog", "syslog", "^([A-Z][a-z]{2} +[0-9]{1,2} [0-9]{2}:[0-9]{2}:[0-9]{2})",
                       "%b %e %H:%M:%S");
    fixture.log = fixture.root / "syslog";
    const auto now = utc(2025, 1, 2, 12);
    const std::string content = "Dec 31 23:59:59 old\nJan  2 00:00:00 new\n";
    write_file(fixture.log, content);

    const auto plan = preview_logs(fixture.rules(), {1}, now);
    require(plan.files.size() == 1, "yearless syslog rule must match");
    require(plan.files[0].reclaimable_bytes == std::string("Dec 31 23:59:59 old\n").size(),
            "December entries must roll back to the previous year");
    const auto report = clean_logs(plan, {}, now);
    require(report.state == LogCleanupState::completed, "yearless cleanup must complete");
    require(read_file(fixture.log) == "Jan  2 00:00:00 new\n",
            "the January entry must be kept");
}

void test_policy_validation() {
    Fixture fixture;
    for (const unsigned days : {0U, 3651U}) {
        const auto plan = preview_logs(fixture.rules(), {days}, utc(2024, 6, 10));
        require(!plan.error.empty(), "out-of-range retention must be rejected");
        require(clean_logs(plan, {}, utc(2024, 6, 10)).state == LogCleanupState::failed,
                "an invalid plan must never execute");
    }
}

void test_rule_validation() {
    Fixture fixture;
    const auto expect_invalid = [&](const std::string& name, const std::string& text) {
        write_file(fixture.rules_dir / name, text);
        bool threw = false;
        try {
            (void)fixture.rules();
        } catch (const std::exception&) {
            threw = true;
        }
        fs::remove(fixture.rules_dir / name);
        require(threw, "invalid log rule must be rejected");
    };

    expect_invalid("bad-root.toml",
                   "version = 1\ntype = \"log_files\"\nid = \"bad-root\"\nlabel = \"x\"\n"
                   "root = \"relative\"\nfiles = ['x']\ntimestamp = '^(x)'\n"
                   "timestamp_format = \"%Y\"\n");
    expect_invalid("bad-timestamp.toml",
                   "version = 1\ntype = \"log_files\"\nid = \"bad-timestamp\"\nlabel = \"x\"\n"
                   "root = \"/var/log\"\nfiles = ['x']\ntimestamp = '^x'\n"
                   "timestamp_format = \"%Y\"\n");
    expect_invalid("bad-format.toml",
                   "version = 1\ntype = \"log_files\"\nid = \"bad-format\"\nlabel = \"x\"\n"
                   "root = \"/var/log\"\nfiles = ['x']\ntimestamp = '^(x)'\n"
                   "timestamp_format = \"%c\"\n");
}

void test_helper_runner() {
    if (geteuid() == 0) {
        // Root can write a 0444 file, so the protected-file path cannot be
        // simulated faithfully in a root test run.
        return;
    }
    Fixture fixture;
    const auto now = std::time(nullptr);
    const std::string old = "[" + stamp(now - 60 * 24 * 60 * 60) + "] old\n";
    const std::string recent = "[" + stamp(now - 1 * 24 * 60 * 60) + "] new\n";
    write_file(fixture.log, old + recent);
    const auto plan = preview_logs(fixture.rules(), {30}, now);
    require(plan.estimated_bytes == old.size(), "protected-file plan must have a candidate");

    require(chmod(fixture.log.c_str(), 0444) == 0, "chmod read-only failed");
    int calls = 0;
    const LogRunner runner = [&](std::span<const std::string> arguments,
                                 bool interactive) -> CommandOutput {
        ++calls;
        require(interactive, "protected cleanup must use an interactive helper");
        require(arguments.size() == 10, "helper arguments must be fully specified");
        require(arguments[1] == "--truncate" && arguments[2] == "--rule" &&
                    arguments[3] == "test-log" && arguments[4] == "--file" &&
                    arguments[5] == fixture.log.native() && arguments[6] == "--days" &&
                    arguments[7] == "30" && arguments[8] == "--rules-dir",
                "helper arguments must carry the confirmed rule, file, and retention");
        require(arguments[0].ends_with("preen-log-helper"),
                "helper must be the dedicated preen-log-helper binary");
        require(chmod(fixture.log.c_str(), 0644) == 0, "chmod writable failed");
        const auto result = truncate_log_file(fixture.log, plan.files[0].rule, 30, now);
        require(result.error.empty(), "fake helper truncation must succeed");
        return {0, "removed=" + std::to_string(result.removed_bytes) + "\n"};
    };

    const auto report = clean_logs(plan, runner, now);
    require(calls == 1, "one protected file must invoke the helper once");
    require(report.state == LogCleanupState::completed,
            "a successful helper run must complete the cleanup");
    require(report.truncated_files == 1, "helper run must count the truncated file");
    require(read_file(fixture.log) == recent, "helper run must remove only the old prefix");
}

void test_path_safety() {
    Fixture fixture;
    write_file(fixture.log, "header\n");
    const auto rules = fixture.rules();
    const auto& rule = rules.logs.front();
    std::string error;
    require(log_file_matches_rule(rule, fixture.log, error), "a matching regular file must pass");
    const auto outside = fixture.root.parent_path() / "preen-log-outside.log";
    write_file(outside, "header\n");
    require(!log_file_matches_rule(rule, outside, error),
            "a path outside the rule root must be rejected");
    std::error_code ignored;
    fs::remove(outside, ignored);
}

void test_compressed_and_unmatched() {
    Fixture fixture;
    const auto now = utc(2024, 6, 10);
    const std::string old = "[" + stamp(utc(2024, 1, 1)) + "] old\n";
    write_file(fixture.log, old);
    write_file(fixture.root / "test.log.gz", old);
    write_file(fixture.root / "other.log", old);

    const auto plan = preview_logs(fixture.rules(), {30}, now);
    require(plan.files.size() == 1 && plan.files[0].path == fixture.log,
            "compressed and unmatched files must not be candidates");
}

void test_user_config_retention() {
    Fixture fixture;
    const auto config = fixture.root / "config";
    const auto clipse = config / "clipse";
    const auto log = clipse / "clipse.log";
    fs::create_directories(clipse);
    require(setenv("XDG_CONFIG_HOME", config.c_str(), 1) == 0, "cannot set test config directory");
    write_file(fixture.rules_dir / "clipse.toml", R"toml(version = 1
type = "log_files"
id = "log-clipse"
label = "Clipse log"
base = "config"
root = "clipse"
files = ['clipse\.log']
timestamp = '^(\d{4}/\d{2}/\d{2} \d{2}:\d{2}:\d{2}) '
timestamp_format = "%Y/%m/%d %H:%M:%S"
retention_days = 3
)toml");
    const auto rules = fixture.rules();
    const auto now = utc(2024, 6, 10);
    const std::string old = "2024/06/06 23:59:59 old\n";
    const std::string retained = "2024/06/07 00:00:00 at cutoff\n2024/06/09 00:00:00 recent\n";
    const std::string other = "[2024-06-06T23:59:59+0000] default retention\n";
    write_file(log, old + retained);
    write_file(clipse / "other.log", old);
    write_file(fixture.log, other);

    for (const unsigned days : {1U, 30U}) {
        const auto plan = preview_logs(rules, {days, clipse}, now);
        require(plan.error.empty() && plan.files.size() == 1 && !plan.adjustable_retention,
                "the fixed-retention folder must list only its logs");
        require(plan.files[0].path == log && plan.files[0].reclaimable_bytes == old.size(),
                "user log must use 3 days regardless of default retention");
        const auto system = preview_logs(rules, {days}, now);
        require(system.error.empty() && system.files.size() == 1 && system.adjustable_retention &&
                    system.files[0].path == fixture.log &&
                    system.files[0].reclaimable_bytes == (days == 1 ? other.size() : 0),
                "system preview must use default retention and omit application logs");
        require(read_file(log) == old + retained, "preview must leave user log untouched");
    }

    const auto parent = preview_logs(rules, {30, config}, now);
    require(parent.files.empty() && !parent.error.empty(),
            "a config parent folder must not include descendant log rules");
    const auto plan = preview_logs(rules, {30, clipse}, now);
    if (geteuid() != 0) {
        require(chmod(log.c_str(), 0444) == 0, "cannot make user log read-only");
        const auto denied = clean_logs(plan, [](auto, bool) -> CommandOutput {
            throw std::runtime_error("user log must never invoke privileged helper");
        }, now);
        require(denied.truncated_files == 0 && !denied.error.empty() &&
                    read_file(log) == old + retained,
                "unwritable user log must be skipped");
        require(chmod(log.c_str(), 0644) == 0, "cannot make user log writable");
    }
    const auto report = clean_logs(plan, {}, now);
    require(report.state == LogCleanupState::completed && report.truncated_files == 1 &&
                report.removed_bytes == old.size(),
            "confirmed cleanup must use the same fixed retention as the preview");
    require(read_file(log) == retained && read_file(fixture.log) == other &&
                read_file(clipse / "other.log") == old,
            "cleanup must retain the cutoff entry, newer entries, and other files");
}

void test_clipse_orphan_images() {
    Fixture fixture;
    const auto now = utc(2024, 6, 10);
    const auto folder = fixture.root / "clipse";
    const auto images = folder / "tmp_files";
    const auto history = folder / "clipboard_history.json";
    fs::create_directories(images);
    write_file(folder / "config.json", "{}");
    write_file(history, R"({"clipboardHistory":[{"filePath":"tmp_files/linked.png","pinned":true}]})");
    const auto create_image = [&](const char* name, std::time_t modified) {
        const auto path = images / name;
        write_file(path, "fixture image\n");
        const timespec times[] = {{0, UTIME_OMIT}, {modified, 0}};
        require(utimensat(AT_FDCWD, path.c_str(), times, 0) == 0, "cannot set image mtime");
    };
    const auto cutoff = utc(2024, 6, 7);
    create_image("linked.png", cutoff - 1);
    create_image("newly-linked.jpg", cutoff - 1);
    create_image("orphan.jpeg", cutoff - 1);
    create_image("at-cutoff.png", cutoff);
    create_image("notes.txt", cutoff - 1);
    fs::create_symlink(images / "linked.png", images / "link.png");
    CleanupRules rules{};
    LogFileRule rule;
    rule.root = folder;
    rule.user_config = true;
    rule.retention_days = 3;
    rule.clipse_orphan_images = true;
    rules.logs.push_back(std::move(rule));
    const auto plan = preview_logs(rules, {30, folder}, now);
    require(plan.error.empty() && plan.files.empty() && plan.image_count() == 2,
            "only the two old unreferenced regular images must be eligible");
    write_file(history, R"({"clipboardHistory":[{"value":"missing path"}]})");
    const auto invalid = preview_logs(rules, {30, folder}, now);
    require(invalid.image_count() == 0 && !invalid.clipse_images->error.empty(),
            "invalid history must never be treated as an empty history");
    const std::string updated = R"({"clipboardHistory":[{"filePath":"linked.png"},{"filePath":"newly-linked.jpg"}]})";
    write_file(history, updated);
    const auto report = clean_logs(plan, {}, now);
    if (app_is_running({"clipse"})) {
        require(report.removed_images == 0 && !report.error.empty(),
                "image cleanup must skip all files while Clipse is running");
        return;
    }
    require(report.state == LogCleanupState::completed && report.removed_images == 1,
            "confirmed cleanup must recheck references and remove only the remaining orphan");
    require(!fs::exists(images / "orphan.jpeg") && fs::exists(images / "newly-linked.jpg") &&
                fs::exists(images / "linked.png") && fs::exists(images / "at-cutoff.png") &&
                fs::exists(images / "notes.txt") && fs::is_symlink(images / "link.png") &&
                read_file(history) == updated,
            "cleanup must preserve references, recent files, other file types, and history");
}

}  // namespace

int main() {
    setenv("TZ", "UTC", 1);
    tzset();
    try {
        test_preview_and_truncate();
        test_all_old_keeps_header();
        test_no_old_content();
        test_out_of_order_is_not_truncated();
        test_yearless_rollover();
        test_policy_validation();
        test_rule_validation();
        test_helper_runner();
        test_path_safety();
        test_compressed_and_unmatched();
        test_user_config_retention();
        test_clipse_orphan_images();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
