#include "preen/thumbnail_cleanup.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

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
    const auto ff = cache / "mozilla" / "firefox" / "profile" / "cache2";
    const auto chromium = cache / "chromium" / "Default" / "Cache" / "Cache_Data";
    fs::create_directories(yay / "src");
    fs::create_directories(ff / "entries");
    fs::create_directories(chromium);
    const auto archive = yay / "example-1-1-any.pkg.tar.zst";
    const auto signature = fs::path(archive.native() + ".sig");
    const auto moz_entry = ff / "entries" / "0123456789ABCDEF0123456789ABCDEF01234567";
    const auto chrome_entry = chromium / "0123456789abcdef_0";
    for (const auto& path : {archive, signature, moz_entry, chrome_entry, yay / "PKGBUILD",
                             yay / "src" / "my-source", ff / "index", chromium / "index"}) {
        write_file(path);
    }
    fs::create_directory_symlink(chromium / "..", cache / "google-chrome");

    const auto plan = preen::preview_user_cache(cache);
    require(plan.candidates().size() == 4, "expected Yay package and signature plus two HTTP entries");
    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < plan.candidates().size(); ++i) {
        if (*plan.candidates()[i].relative_path.begin() == "yay") {
            selected.push_back(i);
        }
    }
    require(selected.size() == 2 && fs::exists(archive) && fs::exists(signature), "preview must be read-only");
    const auto report = clean_thumbnails(plan, selected);
    require(report.size() == 2 && !fs::exists(archive) && !fs::exists(signature),
            "only selected Yay artifact files should be removed");
    require(fs::exists(moz_entry) && fs::exists(chrome_entry) && fs::exists(yay / "PKGBUILD") &&
            fs::exists(yay / "src" / "my-source") && fs::exists(ff / "index") && fs::exists(chromium / "index"),
            "unselected caches, source and metadata must stay intact");
    selected.clear();
    for (std::size_t i = 0; i < plan.candidates().size(); ++i) {
        if (*plan.candidates()[i].relative_path.begin() != "yay") {
            selected.push_back(i);
        }
    }
    const auto browser_report = preen::clean_user_cache(plan, selected);
    require(browser_report.size() == 2 && !fs::exists(moz_entry) && !fs::exists(chrome_entry) &&
            fs::exists(ff / "index") && fs::exists(chromium / "index"),
            "selected HTTP cache entries should be removed while retaining index files");
    require(preen::user_cache_path_supported("yay/example") &&
            preen::user_cache_path_supported("mozilla/firefox/profile/cache2/entries") &&
            !preen::user_cache_path_supported("yay/example/PKGBUILD") &&
            !preen::user_cache_path_supported("chromium/Default/Cookies"),
            "browser affordance must distinguish supported locations and protected files");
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
        test_changed(Fixture{}.cache);
        test_replaced_directory(Fixture{}.cache);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
