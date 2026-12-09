#include "preen/large_files.hpp"
#include "preen/trash.hpp"

#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using preen::find_large_files;
using preen::LargeFileFilter;
using preen::LargeFileOptions;
using preen::LargeFileResult;

namespace {

class TempDirectory {
public:
    TempDirectory() {
        auto pattern = (fs::temp_directory_path() / "preen-large-XXXXXX").string();
        if (mkdtemp(pattern.data()) == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        path = pattern;
    }
    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path path;
};

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::uint64_t allocated(const fs::path& path) {
    struct stat status {};
    require(lstat(path.c_str(), &status) == 0, "lstat failed on fixture");
    return static_cast<std::uint64_t>(status.st_blocks) * 512;
}

void write_bytes(const fs::path& path, std::size_t size) {
    std::ofstream file(path, std::ios::binary);
    const std::string data(size, 'x');
    file.write(data.data(), static_cast<std::streamsize>(data.size()));
    file.close();
    require(file.good(), "fixture write failed");
}

void test_ranking(const fs::path& root) {
    fs::create_directories(root / "sub");
    write_bytes(root / "a.bin", 8 * 1024);
    write_bytes(root / "sub" / "b.bin", 16 * 1024);
    write_bytes(root / "sub" / "c.log", 4 * 1024);
    write_bytes(root / "small", 0);

    LargeFileOptions options;
    options.filter.min_bytes = 1024;
    const auto result = find_large_files(root, options);

    require(result.issues.empty() && !result.cancelled, "ranking scan should succeed");
    require(result.matched_files == 3, "expected three files above the threshold");
    require(result.files.size() == 3, "expected all matching files");
    require(result.files[0].relative_path == fs::path("sub") / "b.bin" &&
                result.files[0].allocated_bytes == allocated(root / "sub" / "b.bin"),
            "largest file should rank first");
    require(result.files[1].relative_path == "a.bin" &&
                result.files[2].relative_path == fs::path("sub") / "c.log",
            "remaining files should be size ranked");
}

void test_filters(const fs::path& root) {
    fs::create_directories(root / "sub");
    fs::create_directories(root / "skip");
    write_bytes(root / "x.log", 4096);
    write_bytes(root / "a.bin", 8192);
    write_bytes(root / "sub" / "z.log", 12288);
    write_bytes(root / "skip" / "y.log", 16384);

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.include_globs = {"*.log"};
    options.filter.exclude_globs = {"skip/*"};
    const auto result = find_large_files(root, options);

    require(result.issues.empty() && result.matched_files == 2 && result.files.size() == 2,
            "include and exclude globs should select two files");
    require(result.files[0].relative_path == fs::path("sub") / "z.log" &&
                result.files[1].relative_path == "x.log",
            "filtered results should remain size ranked");
}

void test_limit(const fs::path& root) {
    write_bytes(root / "a", 16 * 1024);
    write_bytes(root / "b", 12 * 1024);
    write_bytes(root / "c", 8 * 1024);

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.max_results = 2;
    const auto result = find_large_files(root, options);

    require(result.matched_files == 3 && result.files.size() == 2,
            "limit should retain only the largest matches");
    require(result.files[0].relative_path == "a" && result.files[1].relative_path == "b",
            "limit should keep the largest two files");
}

void test_symlinks(const fs::path& root) {
    TempDirectory outside;
    write_bytes(outside.path / "large", 32 * 1024);
    fs::create_directory(outside.path / "dir");
    write_bytes(outside.path / "dir" / "nested", 32 * 1024);
    write_bytes(root / "real", 8192);
    fs::create_symlink(outside.path / "large", root / "file-link");
    fs::create_directory_symlink(outside.path, root / "dir-link");

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    const auto result = find_large_files(root, options);

    require(result.issues.empty() && result.files.size() == 1 &&
                result.files[0].relative_path == "real",
            "large-file scan must not follow file or directory symlinks");
}

void test_sparse(const fs::path& root) {
    const auto path = root / "sparse";
    const int fd = open(path.c_str(), O_CREAT | O_WRONLY, 0600);
    require(fd != -1, "sparse fixture open failed");
    require(ftruncate(fd, 16 * 1024 * 1024) == 0, "sparse fixture truncate failed");
    close(fd);
    if (allocated(path) >= fs::file_size(path)) {
        return;  // The test filesystem does not support sparse files.
    }

    LargeFileOptions options;
    options.filter.min_bytes = 1024 * 1024;
    const auto result = find_large_files(root, options);
    require(result.files.empty(), "sparse allocation, not apparent size, should drive the threshold");
}

void test_cancellation(const fs::path& root) {
    write_bytes(root / "a", 4096);
    write_bytes(root / "b", 4096);
    std::stop_source stop;
    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.stop = stop.get_token();
    options.on_progress = [&](std::uint64_t) { stop.request_stop(); };
    const auto result = find_large_files(root, options);

    require(result.cancelled && result.visited == 1, "cancellation should stop after one visit");
    require(result.files.size() == 1 && result.files[0].relative_path == "a",
            "cancellation should keep the entry already visited");
}

void test_trash(const fs::path& root) {
    TempDirectory outside;
    const auto trash_root = outside.path / "Trash";
    fs::create_directory(trash_root);
    const auto path = root / "trash-me";
    write_bytes(path, 8192);
    LargeFileOptions options;
    options.filter.min_bytes = 1;
    const auto result = find_large_files(root, options);
    require(result.files.size() == 1, "expected one file to move to trash");
    const auto expected_bytes = allocated(path);

    const auto moved = preen::trash_large_files(root, result.files, trash_root);
    require(moved.outcomes.size() == 1 &&
                moved.outcomes[0].state == preen::LargeFileTrashState::moved &&
                moved.moved_bytes == expected_bytes,
            "trash move should report the moved file and its bytes");
    require(!fs::exists(path), "trashed file should leave its original path");
    require(fs::exists(trash_root / "files" / "trash-me") &&
                fs::exists(trash_root / "info" / "trash-me.trashinfo"),
            "trash move should preserve payload and metadata");

    const auto plan = preen::preview_trash(trash_root);
    require(plan.issues().empty() && plan.items().size() == 1 &&
                plan.items()[0].original == path,
            "trash metadata should restore the original path");
    const auto restored = preen::apply_trash(plan, preen::TrashAction::restore,
                                             std::array<std::size_t, 1>{0});
    require(restored.size() == 1 && !restored[0].error && fs::exists(path),
            "the existing trash manager should be able to restore the large file");
}

void test_trash_changed(const fs::path& root) {
    TempDirectory outside;
    const auto trash_root = outside.path / "Trash";
    fs::create_directory(trash_root);
    const auto path = root / "changed";
    write_bytes(path, 8192);
    LargeFileOptions options;
    options.filter.min_bytes = 1;
    const auto result = find_large_files(root, options);
    write_bytes(path, 16384);

    const auto moved = preen::trash_large_files(root, result.files, trash_root);
    require(moved.outcomes.size() == 1 &&
                moved.outcomes[0].state == preen::LargeFileTrashState::skipped,
            "a changed file must be skipped by the trash move");
    require(fs::exists(path) && fs::is_empty(trash_root / "files"),
            "a skipped file must stay in place and not enter the trash");
}

void test_trash_safety(const fs::path& root) {
    TempDirectory outside;
    const auto trash_root = outside.path / "Trash";
    fs::create_directory(trash_root);
    write_bytes(outside.path / "target", 8192);
    fs::create_directory(root / "dir");
    fs::create_symlink(outside.path / "target", root / "link");

    std::vector<preen::LargeFile> candidates;
    candidates.push_back({root / "link", "link", 8192});
    candidates.push_back({root / "dir", "dir", 0});
    candidates.push_back({root / ".." / "outside", "../outside", 8192});
    const auto moved = preen::trash_large_files(root, candidates, trash_root);
    require(moved.outcomes.size() == 3, "expected one outcome per candidate");
    require(moved.outcomes[0].state == preen::LargeFileTrashState::skipped &&
                moved.outcomes[1].state == preen::LargeFileTrashState::skipped &&
                moved.outcomes[2].state == preen::LargeFileTrashState::failed,
            "symlinks, directories, and paths outside the root must be rejected");
    require(fs::exists(outside.path / "target") && fs::exists(root / "dir") &&
                fs::is_symlink(root / "link") && fs::is_empty(trash_root / "files"),
            "rejected trash moves must leave both source and trash untouched");
}

void test_index_roundtrip(const fs::path& root) {
    TempDirectory database_directory;
    const auto database = database_directory.path / "index.sqlite3";
    fs::create_directories(root / "sub");
    write_bytes(root / "a.bin", 8 * 1024);
    write_bytes(root / "sub" / "b.bin", 16 * 1024);
    write_bytes(root / "sub" / "c.log", 4 * 1024);

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.max_results = 0;
    const auto scanned = find_large_files(root, options);
    preen::LargeFileIndex index(database);
    std::error_code error;
    require(index.save(root, scanned, error), "index save should succeed");

    LargeFileFilter filter;
    filter.min_bytes = 1;
    filter.max_results = 200;
    const auto loaded = index.load(root, filter);
    require(loaded && loaded->from_index && loaded->indexed_at > 0 &&
                loaded->indexed_files == 3 && loaded->files.size() == 3,
            "index load should return the stored files and timestamp");
    require(loaded->files[0].relative_path == fs::path("sub") / "b.bin" &&
                loaded->files[0].allocated_bytes == allocated(root / "sub" / "b.bin") &&
                loaded->files[0].inode != 0 && loaded->files[0].device != 0,
            "index load should preserve size order and file identity");
}

void test_index_filter(const fs::path& root) {
    TempDirectory database_directory;
    const auto database = database_directory.path / "index.sqlite3";
    fs::create_directories(root / "sub");
    write_bytes(root / "a.bin", 8 * 1024);
    write_bytes(root / "sub" / "b.bin", 16 * 1024);
    write_bytes(root / "sub" / "c.log", 12 * 1024);

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.max_results = 0;
    const auto scanned = find_large_files(root, options);
    preen::LargeFileIndex index(database);
    std::error_code error;
    require(index.save(root, scanned, error), "index save should succeed");

    LargeFileFilter filter;
    filter.min_bytes = 8 * 1024;
    filter.max_results = 1;
    filter.include_globs = {"*.log"};
    const auto loaded = index.load(root, filter);
    require(loaded && loaded->matched_files == 1 && loaded->files.size() == 1 &&
                loaded->files[0].relative_path == fs::path("sub") / "c.log",
            "index load should apply threshold, glob and result limit");
}

void test_index_replace(const fs::path& root) {
    TempDirectory database_directory;
    const auto database = database_directory.path / "index.sqlite3";
    write_bytes(root / "first", 8 * 1024);
    write_bytes(root / "second", 16 * 1024);

    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.max_results = 0;
    preen::LargeFileIndex index(database);
    std::error_code error;
    auto scanned = find_large_files(root, options);
    require(index.save(root, scanned, error), "first index save should succeed");
    fs::remove(root / "first");
    scanned = find_large_files(root, options);
    require(index.save(root, scanned, error), "replacement index save should succeed");

    LargeFileFilter filter;
    filter.min_bytes = 1;
    const auto loaded = index.load(root, filter);
    require(loaded && loaded->indexed_files == 1 && loaded->files.size() == 1 &&
                loaded->files[0].relative_path == "second",
            "saving an index should replace stale entries for the root");
}

void test_index_remove(const fs::path& root) {
    TempDirectory database_directory;
    const auto database = database_directory.path / "index.sqlite3";
    write_bytes(root / "first", 8 * 1024);
    write_bytes(root / "second", 16 * 1024);
    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.max_results = 0;
    preen::LargeFileIndex index(database);
    std::error_code error;
    require(index.save(root, find_large_files(root, options), error),
            "index save should succeed before removal");
    const std::array<fs::path, 1> removed{"first"};
    require(index.remove(root, removed, error), "index removal should succeed");

    LargeFileFilter filter;
    filter.min_bytes = 1;
    const auto loaded = index.load(root, filter);
    require(loaded && loaded->indexed_files == 1 && loaded->files.size() == 1 &&
                loaded->files[0].relative_path == "second",
            "index removal should delete only the selected entry");
}

void test_index_cache(const fs::path& root) {
    TempDirectory database_directory;
    const auto database = database_directory.path / "index.sqlite3";
    write_bytes(root / "cached", 16 * 1024);
    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.max_results = 0;
    preen::LargeFileIndex index(database);
    std::error_code error;
    require(index.save(root, find_large_files(root, options), error),
            "index save should prime the in-memory cache");
    fs::remove(database);

    LargeFileFilter filter;
    filter.min_bytes = 1;
    const auto loaded = index.load(root, filter);
    require(loaded && loaded->files.size() == 1 && loaded->files[0].relative_path == "cached",
            "a loaded index should be reused from memory after the database disappears");
    preen::LargeFileIndex fresh(database);
    require(!fresh.load(root, filter),
            "a new index instance must not see a removed database");
}

void test_index_incremental(const fs::path& root) {
    TempDirectory database_directory;
    const auto database = database_directory.path / "index.sqlite3";
    write_bytes(root / "first", 8 * 1024);
    write_bytes(root / "second", 16 * 1024);
    LargeFileOptions options;
    options.filter.min_bytes = 1;
    options.filter.max_results = 0;
    preen::LargeFileIndex index(database);
    std::error_code error;
    require(index.save(root, find_large_files(root, options), error),
            "initial incremental save should succeed");
    require(index.last_changes().added == 2 && index.last_changes().updated == 0 &&
                index.last_changes().removed == 0,
            "initial save should report both files as added");

    require(index.save(root, find_large_files(root, options), error),
            "unchanged save should succeed");
    require(index.last_changes().added == 0 && index.last_changes().updated == 0 &&
                index.last_changes().removed == 0,
            "an unchanged rescan should not rewrite any file row");

    write_bytes(root / "first", 12 * 1024);
    fs::remove(root / "second");
    write_bytes(root / "third", 20 * 1024);
    require(index.save(root, find_large_files(root, options), error),
            "changed save should succeed");
    require(index.last_changes().added == 1 && index.last_changes().updated == 1 &&
                index.last_changes().removed == 1,
            "changed save should report added, updated and removed rows");

    LargeFileFilter filter;
    filter.min_bytes = 1;
    const auto loaded = index.load(root, filter);
    require(loaded && loaded->indexed_files == 2 && loaded->files.size() == 2 &&
                loaded->files[0].relative_path == "third" &&
                loaded->files[1].relative_path == "first",
            "incremental updates should be reflected in the in-memory cache");
}

void test_index_missing(const fs::path& root) {
    TempDirectory database_directory;
    preen::LargeFileIndex index(database_directory.path / "missing.sqlite3");
    LargeFileFilter filter;
    filter.min_bytes = 1;
    require(!index.load(root, filter), "a missing index should not produce results");
}

void test_missing(const fs::path& root) {
    const auto missing = root / "missing";
    const auto result = find_large_files(missing);
    require(result.files.empty() && !result.cancelled, "missing root should have no results");
    require(result.issues.size() == 1 && result.issues.front().path == missing &&
                result.issues.front().error == std::errc::no_such_file_or_directory,
            "missing root should report its path and error");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected a test name");
        const std::string_view name(argv[1]);
        const TempDirectory root;
        if (name == "ranking") {
            test_ranking(root.path);
        } else if (name == "filters") {
            test_filters(root.path);
        } else if (name == "limit") {
            test_limit(root.path);
        } else if (name == "symlinks") {
            test_symlinks(root.path);
        } else if (name == "sparse") {
            test_sparse(root.path);
        } else if (name == "cancellation") {
            test_cancellation(root.path);
        } else if (name == "trash") {
            test_trash(root.path);
        } else if (name == "trash_changed") {
            test_trash_changed(root.path);
        } else if (name == "trash_safety") {
            test_trash_safety(root.path);
        } else if (name == "index_roundtrip") {
            test_index_roundtrip(root.path);
        } else if (name == "index_filter") {
            test_index_filter(root.path);
        } else if (name == "index_replace") {
            test_index_replace(root.path);
        } else if (name == "index_remove") {
            test_index_remove(root.path);
        } else if (name == "index_cache") {
            test_index_cache(root.path);
        } else if (name == "index_incremental") {
            test_index_incremental(root.path);
        } else if (name == "index_missing") {
            test_index_missing(root.path);
        } else if (name == "missing") {
            test_missing(root.path);
        } else {
            throw std::runtime_error("unknown test");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
