#include "preen/app_cleanup.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct Fixture {
    fs::path root;

    Fixture() {
        auto pattern = (fs::temp_directory_path() / "preen-app-cleanup-XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        root = pattern;
    }

    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
};

void write_file(const fs::path& path, std::size_t size = 4096) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    require(!error, "fixture directory creation failed");
    std::ofstream file(path, std::ios::binary);
    const std::string data(size, 'x');
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    file.close();
    require(file.good(), "fixture write failed");
}

void write_text(const fs::path& path, std::string_view text) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    require(!error, "fixture directory creation failed");
    std::ofstream file(path);
    file << text;
    file.close();
    require(file.good(), "fixture write failed");
}

const preen::AppDataTarget* find_target(const std::vector<preen::AppDataTarget>& targets,
                                        std::string_view app, preen::AppDataKind kind) {
    const auto found = std::ranges::find_if(targets, [&](const auto& target) {
        return target.app_id == app && target.kind == kind;
    });
    return found == targets.end() ? nullptr : &*found;
}

void test_discovery(const fs::path& root) {
    const auto home = root / "home";
    const auto rules_dir = root / "rules" / "apps";
    write_text(rules_dir / "qq.toml", R"(version = 1
id = "qq"
name = "QQ"
[labels]
zh = "QQ"

[[targets]]
kind = "chat_history"
label = "Chat history databases"
paths = ["~/.config/QQ/nt_qq_*/nt_db"]

[targets.labels]
zh = "聊天记录数据库"

[[targets]]
kind = "chat_media"
label = "Chat media"
paths = [
    "~/.config/QQ/nt_qq_*/nt_data/Pic",
    "~/.config/QQ/nt_qq_*/nt_data/Video",
]

[[targets]]
kind = "cache"
paths = [
    "~/.config/QQ/Cache",
    "~/.config/QQ/nt_qq_*/nt_temp",
]

[[targets]]
kind = "logs"
paths = ["~/.config/QQ/log"]
)");
    write_text(rules_dir / "wechat.toml", R"(version = 1
id = "wechat"
name = "WeChat"

[[targets]]
kind = "chat_history"
paths = [
    "~/xwechat_files/*/db_storage",
    "~/Documents/xwechat_files/*/db_storage",
]

[[targets]]
kind = "chat_media"
paths = ["~/xwechat_files/*/msg"]
)");

    write_file(home / ".config/QQ/nt_qq_abc/nt_db/message.db", 8192);
    write_file(home / ".config/QQ/nt_qq_abc/nt_data/Pic/photo.jpg", 8192);
    write_file(home / ".config/QQ/nt_qq_abc/nt_data/Video/clip.mp4", 8192);
    write_file(home / ".config/QQ/nt_qq_abc/nt_temp/temp.bin", 8192);
    write_file(home / ".config/QQ/Cache/cache.bin", 8192);
    write_file(home / ".config/QQ/log/qq.log", 4096);
    write_file(home / ".config/QQ/keep/config.json", 4096);
    write_file(home / "xwechat_files/wxid_a/db_storage/message.db", 8192);
    write_file(home / "xwechat_files/wxid_a/msg/image.dat", 8192);
    write_file(home / "Documents/xwechat_files/wxid_b/db_storage/message.db", 8192);

    const auto rules = preen::load_app_rules(rules_dir);
    require(rules.size() == 2, "expected two application rules");
    require(rules.front().id == "qq" && rules.front().name == "QQ",
            "expected localized QQ rule first");
    require(rules.front().targets.size() == 4, "expected four QQ targets");
    require(rules.front().targets.front().label == "聊天记录数据库",
            "expected localized target label");

    std::size_t last_done = 0;
    std::size_t last_total = 0;
    const auto targets = preen::scan_app_data(
        rules, home, {}, [&](std::size_t done, std::size_t total) {
            last_done = done;
            last_total = total;
        });
    require(last_done == last_total && last_total >= 5,
            "progress should finish at the expanded directory count");

    const auto* history = find_target(targets, "qq", preen::AppDataKind::chat_history);
    require(history != nullptr, "QQ chat history target missing");
    require(history->directories.size() == 1, "QQ should have one chat history database");
    require(history->estimated_bytes >= 8192, "chat history size should be measured");
    require(history->plans.size() == 1, "chat history should have one snapshot plan");

    const auto* media = find_target(targets, "qq", preen::AppDataKind::chat_media);
    require(media != nullptr && media->directories.size() == 2,
            "QQ should discover image and video directories");
    const auto* cache = find_target(targets, "qq", preen::AppDataKind::cache);
    require(cache != nullptr && cache->directories.size() == 2,
            "QQ should discover cache and temporary directories");
    const auto* logs = find_target(targets, "qq", preen::AppDataKind::logs);
    require(logs != nullptr && logs->directories.size() == 1, "QQ log target missing");

    const auto* wechat = find_target(targets, "wechat", preen::AppDataKind::chat_history);
    require(wechat != nullptr && wechat->directories.size() == 2,
            "WeChat should discover home and Documents chat databases");

    for (const auto& target : targets) {
        for (const auto& directory : target.directories) {
            require(directory.is_absolute(), "discovered directories should be absolute");
            require(directory != home, "home must never be a cleanup target");
        }
    }

    const auto history_copy = *history;
    const auto report = preen::clean_app_data(history_copy);
    require(report.size() == 1 && report.front().state == preen::CleanupState::removed,
            "chat history cleanup should remove the database directory");
    require(!fs::exists(home / ".config/QQ/nt_qq_abc/nt_db"),
            "chat history database should be gone");
    require(fs::exists(home / ".config/QQ/nt_qq_abc/nt_data/Pic/photo.jpg"),
            "cleaning chat history must not touch chat media");
    require(fs::exists(home / ".config/QQ/keep/config.json"),
            "cleaning chat history must not touch application configuration");
}

void test_file_listing(const fs::path& root) {
    const auto home = root / "files-home";
    const auto rules_dir = root / "files-rules" / "apps";
    write_text(rules_dir / "qq.toml", R"(version = 1
id = "qq"
name = "QQ"
[[targets]]
kind = "chat_media"
paths = ["~/.config/QQ/nt_qq_*/nt_data/Pic"]
)");
    write_file(home / ".config/QQ/nt_qq_a/nt_data/Pic/recent.txt", 2048);
    write_file(home / ".config/QQ/nt_qq_a/nt_data/Pic/old.txt", 4096);

    const auto now = static_cast<std::int64_t>(std::time(nullptr));
    const auto set_time = [](const fs::path& path, std::int64_t seconds) {
        std::error_code error;
        fs::last_write_time(path, fs::file_time_type::clock::now() +
                                     std::chrono::seconds(seconds - std::time(nullptr)), error);
        require(!error, "fixture time update failed");
    };
    set_time(home / ".config/QQ/nt_qq_a/nt_data/Pic/recent.txt", now - 2 * 86400);
    set_time(home / ".config/QQ/nt_qq_a/nt_data/Pic/old.txt", now - 200 * 86400);

    const auto rules = preen::load_app_rules(rules_dir);
    const auto targets = preen::scan_app_data(rules, home);
    require(targets.size() == 1, "expected one file listing target");
    const auto listing = preen::list_app_files(targets.front());
    require(listing.files.size() == 2, "expected two media files");
    require(listing.files.front().modified >= listing.files.back().modified,
            "file listing should be newest first");

    require(preen::app_time_bucket(now - 2 * 86400, now) ==
                preen::AppTimeBucket::within_7_days,
            "two days should be within seven days");
    require(preen::app_time_bucket(now - 20 * 86400, now) ==
                preen::AppTimeBucket::within_1_month,
            "twenty days should be within one month");
    require(preen::app_time_bucket(now - 100 * 86400, now) ==
                preen::AppTimeBucket::within_6_months,
            "one hundred days should be within six months");
    require(preen::app_time_bucket(now - 200 * 86400, now) == preen::AppTimeBucket::older,
            "two hundred days should be older than six months");
    require(preen::app_time_bucket(now + 60, now) == preen::AppTimeBucket::within_7_days,
            "a future timestamp should not be reported as old");

    require(preen::app_file_protected("nt_db/message.db"), "message databases must be protected");
    require(preen::app_file_protected("nt_db/message.db-wal"), "WAL files must be protected");
    require(preen::app_file_protected("db_storage/session.db"), "WeChat databases must be protected");
    require(!preen::app_file_protected("nt_data/Pic/photo.jpg"), "media files must be selectable");
}

void test_file_trash(const fs::path& root) {
    const auto home = root / "trash-home";
    const auto rules_dir = root / "trash-rules" / "apps";
    write_text(rules_dir / "qq.toml", R"(version = 1
id = "qq"
name = "QQ"
[[targets]]
kind = "chat_media"
paths = ["~/.config/QQ/nt_qq_*/nt_data/Pic"]
)");
    const auto picture = home / ".config/QQ/nt_qq_a/nt_data/Pic/photo.jpg";
    const auto database = home / ".config/QQ/nt_qq_a/nt_db/message.db";
    write_file(picture, 4096);
    write_file(database, 4096);
    setenv("XDG_DATA_HOME", (root / "xdg-data").c_str(), 1);

    const auto rules = preen::load_app_rules(rules_dir);
    const auto targets = preen::scan_app_data(rules, home);
    require(targets.size() == 1, "expected one trash target");
    const auto listing = preen::list_app_files(targets.front());
    require(listing.files.size() == 1, "the media target should list one file");

    const auto moved = preen::trash_app_files(listing.files);
    require(moved.outcomes.size() == 1 &&
                moved.outcomes.front().state == preen::LargeFileTrashState::moved,
            "media file should move to the trash");
    require(!fs::exists(picture), "trashed media file should leave the app directory");

    preen::AppFile protected_file;
    protected_file.path = database;
    protected_file.relative_path = "message.db";
    protected_file.scan_root = database.parent_path();
    protected_file.protected_file = true;
    const std::array<preen::AppFile, 1> protected_files{protected_file};
    const auto skipped = preen::trash_app_files(protected_files);
    require(skipped.outcomes.size() == 1 &&
                skipped.outcomes.front().state == preen::LargeFileTrashState::skipped,
            "protected databases must not be trashed individually");
    require(fs::exists(database), "protected database must be preserved");

    const auto running_picture = home / ".config/QQ/nt_qq_a/nt_data/Pic/running.jpg";
    write_file(running_picture, 4096);
    const auto running_listing = preen::list_app_files(targets.front());
    const pid_t child = fork();
    require(child >= 0, "fork failed");
    if (child == 0) {
        execlp("sleep", "sleep", "30", static_cast<char*>(nullptr));
        _exit(127);
    }
    bool started = false;
    for (int attempt = 0; attempt < 100 && !started; ++attempt) {
        std::ifstream comm("/proc/" + std::to_string(child) + "/comm");
        std::string name;
        started = static_cast<bool>(std::getline(comm, name)) && name == "sleep";
        if (!started) {
            usleep(10000);
        }
    }
    require(started, "sleep child did not start");
    const std::array<std::string, 1> processes{"sleep"};
    const auto guarded = preen::trash_app_files(running_listing.files, processes);
    require(!guarded.outcomes.empty() &&
                std::ranges::all_of(guarded.outcomes, [](const auto& outcome) {
                    return outcome.state == preen::LargeFileTrashState::skipped &&
                           outcome.error == std::errc::device_or_resource_busy;
                }),
            "running applications must block file trashing");
    require(fs::exists(running_picture), "running guard must preserve files");
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
}

void test_running_guard(const fs::path& root) {
    const auto home = root / "running-home";
    const auto database = home / ".config/QQ/nt_qq_abc/nt_db";
    write_file(database / "message.db", 8192);

    const auto rules_dir = root / "running-rules" / "apps";
    write_text(rules_dir / "qq.toml", R"(version = 1
id = "qq"
name = "QQ"
processes = ["sleep"]
[[targets]]
kind = "chat_history"
paths = ["~/.config/QQ/nt_qq_*/nt_db"]
)");

    const auto rules = preen::load_app_rules(rules_dir);
    const auto targets = preen::scan_app_data(rules, home);
    require(targets.size() == 1, "expected one running-guard target");

    const pid_t child = fork();
    require(child >= 0, "fork failed");
    if (child == 0) {
        execlp("sleep", "sleep", "30", static_cast<char*>(nullptr));
        _exit(127);
    }
    bool started = false;
    for (int attempt = 0; attempt < 100 && !started; ++attempt) {
        std::ifstream comm("/proc/" + std::to_string(child) + "/comm");
        std::string name;
        started = static_cast<bool>(std::getline(comm, name)) && name == "sleep";
        if (!started) {
            usleep(10000);
        }
    }
    require(started, "sleep child did not start");

    auto target = targets.front();
    target.processes = {"sleep"};
    const auto report = preen::clean_app_data(target);
    require(!report.empty(), "running guard should report every directory");
    require(std::ranges::all_of(report, [](const auto& outcome) {
                return outcome.state == preen::CleanupState::skipped &&
                       outcome.error == std::errc::device_or_resource_busy;
            }),
            "running applications must not be cleaned");
    require(fs::exists(database), "running guard must preserve the database");

    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
}

void test_nested_paths(const fs::path& root) {
    const auto home = root / "nested-home";
    write_file(home / ".config/QQ/Cache/cache.bin", 8192);
    write_file(home / ".config/QQ/nt_db/message.db", 8192);

    const auto rules_dir = root / "nested-rules" / "apps";
    write_text(rules_dir / "nested.toml", R"(version = 1
id = "nested"
name = "Nested"
[[targets]]
kind = "cache"
paths = ["~/.config/QQ", "~/.config/QQ/Cache"]
)");
    const auto rules = preen::load_app_rules(rules_dir);
    const auto targets = preen::scan_app_data(rules, home);
    require(targets.size() == 1 && targets.front().directories.size() == 1,
            "nested paths should be collapsed into the first broader target");
    require(targets.front().directories.front() == fs::canonical(home / ".config/QQ"),
            "the broader directory should win");
}

void test_builtin_codex_rule(const fs::path& root) {
    const auto home = root / "codex-home";
    write_file(home / ".codex/cache/remote_plugin_catalog/catalog.json", 4096);

    const auto targets = preen::scan_app_data(preen::default_app_rules(), home);
    const auto codex = std::ranges::find_if(targets, [](const auto& target) {
        return target.app_id == "codex" && target.kind == preen::AppDataKind::cache;
    });
    require(codex != targets.end(), "built-in rules should find the Codex cache");
    require(codex->directories.size() == 1 &&
                codex->directories.front() == fs::canonical(home / ".codex/cache"),
            "Codex cache directory should be discovered");
    require(codex->estimated_bytes > 0, "Codex cache size should be measured");
    require(!codex->running, "the cache-only Codex rule should not declare a process guard");
}

void test_safety(const fs::path& root) {
    const auto home = root / "safety-home";
    write_file(home / "target/secret.txt", 4096);
    write_file(home / ".config/QQ/nt_db/message.db", 4096);
    fs::create_directories(home / ".config/QQ");
    std::error_code error;
    fs::create_symlink(home / "target", home / ".config/QQ/link", error);
    require(!error, "symlink fixture failed");

    const auto bad_rules = root / "bad-rules" / "apps";
    write_text(bad_rules / "traversal.toml", R"(version = 1
id = "bad"
name = "Bad"
[[targets]]
kind = "cache"
paths = ["~/../etc"]
)");
    bool rejected = false;
    try {
        (void)preen::load_app_rules(bad_rules);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "path traversal rules must be rejected");

    const auto absolute_rules = root / "absolute-rules" / "apps";
    write_text(absolute_rules / "absolute.toml", R"(version = 1
id = "absolute"
name = "Absolute"
[[targets]]
kind = "cache"
paths = ["/etc"]
)");
    rejected = false;
    try {
        (void)preen::load_app_rules(absolute_rules);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "absolute application paths must be rejected");

    const auto duplicate_rules = root / "duplicate-rules" / "apps";
    write_text(duplicate_rules / "one.toml", R"(version = 1
id = "duplicate"
name = "One"
[[targets]]
kind = "cache"
paths = ["~/.config/QQ/Cache"]
)");
    write_text(duplicate_rules / "two.toml", R"(version = 1
id = "duplicate"
name = "Two"
[[targets]]
kind = "cache"
paths = ["~/.config/QQ/Cache"]
)");
    rejected = false;
    try {
        (void)preen::load_app_rules(duplicate_rules);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "duplicate application ids must be rejected");

    const auto protected_rules = root / "protected-rules" / "apps";
    write_text(protected_rules / "protected.toml", R"(version = 1
id = "protected"
name = "Protected"
[[targets]]
kind = "other"
paths = ["~/.ssh"]
)");
    write_file(home / ".ssh/id_ed25519", 4096);
    const auto protected_apps = preen::load_app_rules(protected_rules);
    require(preen::scan_app_data(protected_apps, home).empty(),
            "sensitive home directories must never become cleanup targets");
    require(preen::app_data_kind_id(preen::AppDataKind::chat_history) == "chat_history",
            "kind id should round-trip");
    preen::AppDataKind kind = preen::AppDataKind::other;
    require(preen::parse_app_data_kind("chat_media", kind) &&
                kind == preen::AppDataKind::chat_media,
            "kind parsing should succeed");
    require(!preen::parse_app_data_kind("unknown", kind),
            "unknown kind should be rejected");
    require(!preen::app_is_running({"preen-definitely-not-running"}),
            "unknown process should not be reported as running");

    const auto symlink_rules = root / "symlink-rules" / "apps";
    write_text(symlink_rules / "link.toml", R"(version = 1
id = "link"
name = "Link"
[[targets]]
kind = "cache"
paths = ["~/.config/QQ/link"]
)");
    const auto rules = preen::load_app_rules(symlink_rules);
    const auto targets = preen::scan_app_data(rules, home);
    require(targets.empty(), "symlinked cleanup targets must be skipped");
    require(fs::exists(home / "target/secret.txt"), "symlink target must be preserved");
}

}  // namespace

int main() {
    try {
        setenv("PREEN_LANG", "zh", 1);
        Fixture fixture;
        test_discovery(fixture.root);
        test_file_listing(fixture.root);
        test_file_trash(fixture.root);
        test_running_guard(fixture.root);
        test_nested_paths(fixture.root);
        test_builtin_codex_rule(fixture.root);
        test_safety(fixture.root);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
