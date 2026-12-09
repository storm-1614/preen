#include "preen/trash.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using namespace preen;

struct Fixture {
    fs::path root;
    fs::path trash;

    Fixture() {
        auto pattern = (fs::temp_directory_path() / "preen-trash-test-XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        root = pattern;
        trash = root / "Trash";
        fs::create_directories(trash / "files");
        fs::create_directories(trash / "info");
        fs::create_directory(root / "original");
    }

    ~Fixture() {
        std::error_code error;
        fs::remove_all(root, error);
    }

    void info(const std::string& name, const std::string& path, const std::string& date) const {
        std::ofstream(trash / "info" / (name + ".trashinfo"))
            << "[Trash Info]\nPath=" << path << "\nDeletionDate=" << date << '\n';
    }
};

void require(bool passed, const char* message) {
    if (!passed) {
        throw std::runtime_error(message);
    }
}

void test_age_and_delete() {
    Fixture f;
    const auto files = f.trash / "files";
    std::ofstream(files / "new-file") << "newer";
    f.info("new-file", "original/new-file", "2026-01-31T12:00:00");
    fs::create_directories(files / "old" / "nested");
    std::ofstream(files / "old" / "nested" / "child") << "old";
    f.info("old", "original/old", "2026-01-01T12:00:00");
    std::ofstream(files / "orphan") << "missing trashinfo";
    std::ofstream(f.root / "outside") << "outside";
    fs::create_symlink(f.root / "outside", files / "old" / "link");

    const auto plan = preview_trash(f.trash);
    require(plan.items().size() == 2 && plan.items()[0].name == "new-file" &&
            !plan.issues().empty(), "show paired entries in descending deletion order");
    const auto indexes = trash_older_than(plan, 30, *plan.items()[0].deleted_at);
    require(indexes == std::vector<std::size_t>{1}, "30-day threshold must include its exact cutoff");
    const auto report = apply_trash(plan, TrashAction::erase, indexes);
    require(report.size() == 1 && !report[0].error && !fs::exists(files / "old") &&
            !fs::exists(f.trash / "info" / "old.trashinfo") && fs::exists(files / "new-file") &&
            fs::exists(files / "orphan") && fs::exists(f.root / "outside"),
            "erase the selected payload tree and its partner while retaining recent and unrelated files");
}

void test_restore_and_stale() {
    Fixture f;
    const auto files = f.trash / "files";
    std::ofstream(files / "encoded") << "restore";
    f.info("encoded", "original/some%20file", "2026-01-01T12:00:00");
    const auto original = f.root / "original" / "some file";
    const auto plan = preview_trash(f.trash);
    require(plan.items().size() == 1 && plan.items()[0].original == original, "decode original location");
    const std::array<std::size_t, 1> selected{0};
    std::ofstream(original) << "conflict";
    auto report = apply_trash(plan, TrashAction::restore, selected);
    require(report.size() == 1 && report[0].error == std::errc::file_exists &&
            fs::exists(files / "encoded") && fs::exists(f.trash / "info" / "encoded.trashinfo"),
            "restore conflict must preserve both items");
    fs::remove(original);
    report = apply_trash(plan, TrashAction::restore, selected);
    require(report.size() == 1 && !report[0].error && fs::exists(original) &&
            !fs::exists(files / "encoded") && !fs::exists(f.trash / "info" / "encoded.trashinfo"),
            "restore on the same filesystem must move the payload and clear its metadata");

    fs::create_directories(files / "stale" / "nested");
    f.info("stale", "original/stale", "2026-02-01T00:00:00");
    const auto stale = preview_trash(f.trash);
    std::ofstream(files / "stale" / "nested" / "new") << "changed after preview";
    report = apply_trash(stale, TrashAction::erase, selected);
    require(report.size() == 1 && report[0].error && fs::exists(files / "stale" / "nested" / "new") &&
            fs::exists(f.trash / "info" / "stale.trashinfo"),
            "changes inside a tree must invalidate the permanent-delete plan");
}
void test_volume_layouts() {
    auto pattern = (fs::temp_directory_path() / "preen-trash-volume-XXXXXX").string();
    if (mkdtemp(pattern.data()) == nullptr) {
        throw std::runtime_error("mkdtemp failed");
    }
    const fs::path base = pattern;
    const auto uid = std::to_string(geteuid());
    try {
        std::size_t index = 0;
        for (const auto& relative : {".Trash-" + uid, ".Trash/" + uid}) {
            const auto volume = base / ("volume" + std::to_string(index++));
            const auto trash = volume / relative;
            fs::create_directories(trash / "files");
            fs::create_directories(trash / "info");
            std::ofstream(trash / "files" / "payload") << "payload";
            std::ofstream(trash / "info" / "payload.trashinfo")
                << "[Trash Info]\nPath=" << (volume / "payload").native()
                << "\nDeletionDate=2026-01-01T12:00:00\n";

            const auto plan = preview_trash(trash);
            require(plan.items().size() == 1 && plan.items()[0].name == "payload" &&
                    plan.items()[0].original == volume / "payload" && plan.issues().empty(),
                    "per-volume trash layouts must be readable");
            const std::array<std::size_t, 1> selected{0};
            const auto report = apply_trash(plan, TrashAction::erase, selected);
            require(report.size() == 1 && !report[0].error &&
                    !fs::exists(trash / "files" / "payload") &&
                    !fs::exists(trash / "info" / "payload.trashinfo"),
                    "per-volume trash layouts must support permanent deletion");
        }
    } catch (...) {
        std::error_code error;
        fs::remove_all(base, error);
        throw;
    }
    std::error_code error;
    fs::remove_all(base, error);
}

}  // namespace

int main() {
    try {
        test_age_and_delete();
        test_restore_and_stale();
        test_volume_layouts();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
