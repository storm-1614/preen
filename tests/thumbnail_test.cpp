#include "preen/thumbnail_cleanup.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using preen::CleanupState;
using preen::clean_thumbnails;
using preen::preview_thumbnails;

constexpr auto first = "00000000000000000000000000000000.png";
constexpr auto second = "11111111111111111111111111111111.png";

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct Fixture {
    fs::path cache;
    Fixture() {
        auto pattern = (fs::temp_directory_path() / "preen-thumbnails-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "mkdtemp failed");
        cache = pattern;
    }
    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(cache, ignored);
    }
};

void write_file(const fs::path& path, std::string_view contents = "thumbnail fixture") {
    std::ofstream file(path);
    file << contents;
    file.close();
    require(file.good(), "fixture write failed");
}

void test_external_rules(const fs::path& cache) {
    Fixture config;
    write_file(config.cache / "pacman.toml", R"(version = 1
type = "pacman"
keep = 2
)");
    const auto file = config.cache / "example.toml";
    write_file(file, R"(version = 1
type = "files"
id = "example"
label = "Example cache"
root = "app"
directories = ['Profile [0-9]+/cache']
file_pattern = '[a-z]+\.bin'
required_file = "marker"
companion_suffix = ".sig"
)");
    const auto matching = cache / "app" / "Profile 1" / "cache";
    const auto without_marker = cache / "app" / "Profile 2" / "cache";
    fs::create_directories(matching);
    fs::create_directories(without_marker);
    write_file(matching / "marker");
    write_file(matching / "data.bin");
    write_file(matching / "data.bin.sig");
    write_file(matching / "orphan.bin.sig");
    write_file(matching / "notes.txt");
    write_file(without_marker / "data.bin");

    const auto rules = preen::load_cleanup_rules(config.cache);
    require(rules.pacman_keep == 2, "expected configured Pacman default");
    require(preen::user_cache_path_supported("app/Profile 1", rules) &&
            preen::user_cache_path_supported("app/Profile 1/cache/data.bin.sig", rules) &&
            !preen::user_cache_path_supported("app/Profile 1/cache/notes.txt", rules),
            "browser must use the loaded rule");
    const auto plan = preen::preview_user_cache(cache, rules);
    require(plan.issues().empty() && plan.candidates().size() == 2,
            "loaded rule must apply its marker, file matcher and existing companion check");
    require(plan.candidates()[0].relative_path == "app/Profile 1/cache/data.bin" &&
            plan.candidates()[0].rule_label == "Example cache",
            "candidate should retain its relative path and external rule label");

    write_file(file, R"(version = 1
type = "files"
id = "outside"
label = "outside"
root = "../userdata"
directories = ["cache"]
file_pattern = ".+"
)");
    bool rejected = false;
    try {
        (void)preen::load_cleanup_rules(config.cache);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "loader must reject a root escaping the cache");
}

void test_cleanup(const fs::path& cache) {
    const auto thumbnails = cache / "thumbnails";
    fs::create_directories(thumbnails / "normal");
    fs::create_directories(thumbnails / "fail" / "producer");
    fs::create_directories(thumbnails / "unsupported");
    const auto keep = thumbnails / "normal" / second;
    const auto remove = thumbnails / "normal" / first;
    const auto failed = thumbnails / "fail" / "producer" / first;
    const auto outside = cache / "original.png";
    write_file(keep);
    write_file(remove);
    write_file(failed);
    write_file(outside);
    write_file(thumbnails / "normal" / "notes.png");
    write_file(thumbnails / "unsupported" / first);
    fs::create_symlink(outside, thumbnails / "normal" / "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.png");
    fs::create_hard_link(outside, thumbnails / "normal" / "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.png");
    fs::create_directory_symlink(thumbnails / "unsupported", thumbnails / "large");

    const auto plan = preview_thumbnails(cache);
    require(plan.candidates().size() == 3, "preview should include only eligible thumbnails");
    require(fs::exists(remove) && fs::exists(failed), "preview must be read-only");
    std::size_t selected = 0;
    while (plan.candidates()[selected].relative_path != fs::path("normal") / first) {
        require(++selected < plan.candidates().size(), "expected normal thumbnail in plan");
    }
    const auto report = clean_thumbnails(plan, std::array{selected, selected});
    require(report.size() == 1 && report[0].state == CleanupState::removed,
            "a duplicate selection should remove the chosen thumbnail exactly once");
    require(!fs::exists(remove) && fs::exists(keep) && fs::exists(failed),
            "only the explicitly selected file may be removed");
    require(fs::exists(outside), "the original file must be left intact");
}

void test_application_caches(const fs::path& cache) {
    const auto yay = cache / "yay" / "example";
    const auto no_marker = cache / "yay" / "no-pkgbuild";
    const auto ff = cache / "mozilla" / "firefox" / "profile" / "cache2";
    const auto chromium = cache / "chromium" / "Default" / "Cache" / "Cache_Data";
    fs::create_directories(yay / "src");
    fs::create_directories(yay / ".git");
    fs::create_directories(no_marker);
    fs::create_directories(ff / "entries");
    fs::create_directories(chromium);
    const auto archive = yay / "example-1-1-any.pkg.tar.zst";
    const auto signature = fs::path(archive.native() + ".sig");
    const auto ignored_archive = no_marker / "example-1-1-any.pkg.tar.zst";
    const auto moz_entry = ff / "entries" / "0123456789ABCDEF0123456789ABCDEF01234567";
    const auto chrome_entry = chromium / "0123456789abcdef_0";
    for (const auto& path : {archive, signature, ignored_archive, moz_entry, chrome_entry, yay / "PKGBUILD",
                             yay / "src" / "my-source", yay / ".git" / "config", ff / "index",
                             chromium / "index"}) {
        write_file(path);
    }
    fs::create_directory_symlink(chromium / "..", cache / "google-chrome");

    const auto plan = preen::preview_user_cache(cache);
    require(plan.candidates().size() == 3, "expected one Yay build tree plus two HTTP entries");
    std::size_t yay_index = plan.candidates().size();
    for (std::size_t i = 0; i < plan.candidates().size(); ++i) {
        if (plan.candidates()[i].directory) {
            yay_index = i;
        }
    }
    require(yay_index < plan.candidates().size(), "expected a directory candidate for Yay");
    const auto& candidate = plan.candidates()[yay_index];
    require(candidate.relative_path == "yay/example" && candidate.estimated_bytes != 0 &&
            candidate.keep == std::vector<std::string>{"PKGBUILD"},
            "Yay candidate should be the package directory and keep only PKGBUILD");
    require(fs::exists(archive) && fs::exists(signature) && fs::exists(yay / "src" / "my-source"),
            "preview must be read-only");

    const auto report = clean_thumbnails(plan, std::array{yay_index});
    require(report.size() == 1 && report[0].state == CleanupState::removed,
            "the selected Yay tree should be cleaned");
    require(!fs::exists(archive) && !fs::exists(signature) && !fs::exists(yay / "src") &&
            !fs::exists(yay / ".git") && fs::exists(yay) && fs::exists(yay / "PKGBUILD") &&
            fs::exists(ignored_archive),
            "Yay cleanup should remove everything except PKGBUILD and leave unmarked directories alone");
    require(fs::exists(moz_entry) && fs::exists(chrome_entry) && fs::exists(ff / "index") &&
            fs::exists(chromium / "index"),
            "unselected browser caches must stay intact");

    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < plan.candidates().size(); ++i) {
        if (!plan.candidates()[i].directory) {
            selected.push_back(i);
        }
    }
    require(selected.size() == 2, "expected two HTTP cache candidates");
    const auto browser_report = preen::clean_user_cache(plan, selected);
    require(browser_report.size() == 2 && !fs::exists(moz_entry) && !fs::exists(chrome_entry) &&
            fs::exists(ff / "index") && fs::exists(chromium / "index"),
            "selected HTTP cache entries should be removed while retaining index files");
    require(preen::user_cache_path_supported("yay") &&
            preen::user_cache_path_supported("yay/example") &&
            !preen::user_cache_path_supported("yay/example/PKGBUILD") &&
            !preen::user_cache_path_supported("yay/example/src") &&
            preen::user_cache_path_supported("mozilla/firefox/profile/cache2/entries") &&
            !preen::user_cache_path_supported("chromium/Default/Cookies"),
            "browser affordance must distinguish supported locations and protected files");
}

void test_common_caches(const fs::path& cache) {
    const auto fontconfig = cache / "fontconfig";
    const auto go_build = cache / "go-build";
    const auto pip = cache / "pip";
    const auto chromium_code = cache / "chromium" / "Default" / "Code Cache";
    const auto firefox_startup = cache / "mozilla" / "firefox" / "profile" / "startupCache";
    const auto mpv_shader = cache / "mpv" / "shader_deadbeef";
    const auto paru = cache / "paru" / "clone" / "example";
    fs::create_directories(fontconfig);
    fs::create_directories(go_build / "ab");
    fs::create_directories(pip / "http-v2" / "a");
    fs::create_directories(chromium_code / "js");
    fs::create_directories(firefox_startup);
    fs::create_directories(paru / "src");
    fs::create_directories(cache / "mpv");
    write_file(fontconfig / "cache-1");
    write_file(go_build / "ab" / "entry-a");
    write_file(pip / "http-v2" / "a" / "body");
    write_file(chromium_code / "js" / "index");
    write_file(firefox_startup / "startupCache.8.little");
    write_file(mpv_shader);
    write_file(paru / "PKGBUILD");
    write_file(paru / "src" / "source");

    const auto plan = preen::preview_user_cache(cache);
    require(plan.issues().empty() && plan.candidates().size() == 7,
            "expected the common cache rules to produce seven candidates");
    const auto find = [&](const fs::path& path) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < plan.candidates().size(); ++i) {
            if (plan.candidates()[i].relative_path == path) {
                return i;
            }
        }
        return std::nullopt;
    };
    const auto fontconfig_index = find("fontconfig");
    const auto go_index = find("go-build");
    const auto pip_index = find("pip");
    const auto chromium_index = find(fs::path("chromium") / "Default" / "Code Cache");
    const auto firefox_index = find(fs::path("mozilla") / "firefox" / "profile" / "startupCache");
    const auto mpv_index = find(fs::path("mpv") / "shader_deadbeef");
    const auto paru_index = find(fs::path("paru") / "clone" / "example");
    require(fontconfig_index && go_index && pip_index && chromium_index && firefox_index && mpv_index &&
            paru_index,
            "every common cache fixture should have a candidate");
    require(preen::user_cache_path_supported("pip") &&
            preen::user_cache_path_supported("chromium/Default/Code Cache") &&
            preen::user_cache_path_supported("mozilla/firefox/profile/startupCache") &&
            preen::user_cache_path_supported("huggingface/hub") &&
            !preen::user_cache_path_supported("pip/http-v2") &&
            !preen::user_cache_path_supported("huggingface/token"),
            "browse affordance should mark whole-cache roots and their ancestors");
    require(plan.candidates()[*fontconfig_index].directory &&
            plan.candidates()[*fontconfig_index].rule_label == "Fontconfig font cache" &&
            plan.candidates()[*go_index].directory &&
            plan.candidates()[*pip_index].directory &&
            plan.candidates()[*chromium_index].directory &&
            plan.candidates()[*firefox_index].directory &&
            !plan.candidates()[*mpv_index].directory &&
            plan.candidates()[*paru_index].directory,
            "candidate kinds and labels should match their rules");

    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < plan.candidates().size(); ++i) {
        selected.push_back(i);
    }
    const auto report = preen::clean_user_cache(plan, selected);
    require(report.size() == 7 && std::ranges::all_of(report, [](const auto& outcome) {
                return outcome.state == CleanupState::removed;
            }),
            "all common cache candidates should be cleaned");
    require(!fs::exists(fontconfig) && !fs::exists(go_build) && !fs::exists(pip) &&
            !fs::exists(chromium_code) && !fs::exists(firefox_startup) && !fs::exists(mpv_shader),
            "whole-directory and file rules should remove their candidates");
    require(fs::exists(paru) && fs::exists(paru / "PKGBUILD") && !fs::exists(paru / "src"),
            "Paru cleanup should keep PKGBUILD and remove the build tree");
}

void test_directory_changed(const fs::path& cache) {
    const auto project = cache / "yay" / "changed";
    fs::create_directories(project / "src");
    write_file(project / "PKGBUILD");
    write_file(project / "changed-1-1-any.pkg.tar.zst");
    write_file(project / "src" / "source");

    const auto plan = preen::preview_user_cache(cache);
    require(plan.candidates().size() == 1 && plan.candidates()[0].directory,
            "expected one Yay directory candidate");
    write_file(project / "src" / "new-source");
    const auto report = preen::clean_user_cache(plan, std::array<std::size_t, 1>{0});
    require(report.size() == 1 && report[0].state == CleanupState::skipped,
            "a changed build directory must be skipped");
    require(fs::exists(project / "PKGBUILD") && fs::exists(project / "src" / "source") &&
            fs::exists(project / "src" / "new-source") &&
            fs::exists(project / "changed-1-1-any.pkg.tar.zst"),
            "a skipped build directory must remain intact");
}

void test_directory_symlinks(const fs::path& cache) {
    const auto project = cache / "yay" / "linked";
    fs::create_directories(project / "src");
    const auto outside = cache / "outside";
    write_file(outside);
    write_file(project / "PKGBUILD");
    write_file(project / "linked-1-1-any.pkg.tar.zst");
    fs::create_symlink(outside, project / "link");
    fs::create_directory_symlink(cache, project / "src" / "link-dir");

    const auto plan = preen::preview_user_cache(cache);
    require(plan.candidates().size() == 1 && plan.candidates()[0].directory,
            "expected one Yay directory candidate");
    const auto report = preen::clean_user_cache(plan, std::array<std::size_t, 1>{0});
    require(report.size() == 1 && report[0].state == CleanupState::removed,
            "symlinks inside a build tree should be removed as links");
    require(fs::exists(outside) && fs::exists(project / "PKGBUILD") &&
            !fs::exists(project / "linked-1-1-any.pkg.tar.zst") &&
            fs::symlink_status(project / "link").type() == fs::file_type::not_found &&
            fs::symlink_status(project / "src").type() == fs::file_type::not_found,
            "cleanup must not follow symlinks out of the build tree");
}

void test_changed(const fs::path& cache) {
    const auto parent = cache / "thumbnails" / "normal";
    fs::create_directories(parent);
    write_file(parent / first);
    write_file(parent / second);
    const auto plan = preview_thumbnails(cache);
    require(plan.candidates().size() == 2, "expected both thumbnails in preview");
    write_file(parent / first, "updated thumbnail with a different size");
    fs::remove(parent / second);
    const auto report = clean_thumbnails(plan, std::array<std::size_t, 2>{0, 1});
    require(report.size() == 2 && report[0].state == CleanupState::skipped &&
            report[1].state == CleanupState::skipped && fs::exists(parent / first),
            "modified and missing entries must be skipped");
}

void test_replaced_directory(const fs::path& cache) {
    const auto parent = cache / "thumbnails" / "normal";
    fs::create_directories(parent);
    write_file(parent / first);
    const auto plan = preview_thumbnails(cache);
    require(plan.candidates().size() == 1, "expected one thumbnail in preview");
    fs::rename(parent, cache / "moved");
    fs::create_directory_symlink(cache / "moved", parent);
    const auto report = clean_thumbnails(plan, std::array<std::size_t, 1>{0});
    require(report.size() == 1 && report[0].state == CleanupState::skipped &&
            fs::exists(cache / "moved" / first), "a replacement symlink must not be followed");
}

}  // namespace

int main() {
    try {
        test_external_rules(Fixture{}.cache);
        test_cleanup(Fixture{}.cache);
        test_application_caches(Fixture{}.cache);
        test_common_caches(Fixture{}.cache);
        test_directory_changed(Fixture{}.cache);
        test_directory_symlinks(Fixture{}.cache);
        test_changed(Fixture{}.cache);
        test_replaced_directory(Fixture{}.cache);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
