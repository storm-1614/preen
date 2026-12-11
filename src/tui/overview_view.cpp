#include "terminal_view.hpp"
#include "preen/about.hpp"
#include "preen/app_cleanup.hpp"
#include "preen/file_preview.hpp"
#include "preen/scan.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <cwchar>
#include <iterator>
#include <mutex>
#include <set>
#include <thread>

namespace preen::terminal {
namespace {

std::size_t text_columns(std::string_view text) {
    std::size_t columns = 0;
    std::mbstate_t decoder{};
    while (!text.empty()) {
        wchar_t character = 0;
        const auto read = std::mbrtowc(&character, text.data(), text.size(), &decoder);
        if (read == 0) {
            break;
        }
        if (read == static_cast<std::size_t>(-1) || read == static_cast<std::size_t>(-2)) {
            decoder = {};
            text.remove_prefix(1);
            ++columns;
            continue;
        }
        const int width = wcwidth(character);
        columns += width > 0 ? static_cast<std::size_t>(width) : 1;
        text.remove_prefix(read);
    }
    return columns;
}

std::string pad_columns(std::string text, std::size_t width) {
    const auto columns = text_columns(text);
    if (columns < width) {
        text.append(width - columns, ' ');
    }
    return text;
}

// Keep the meaningful tail of a long path and mark the truncation with a
// leading ellipsis.
std::string elide_head(std::string_view text, std::size_t width) {
    if (width == 0) {
        return {};
    }
    if (text_columns(text) <= width) {
        return std::string(text);
    }
    if (width == 1) {
        return "…";
    }
    std::string result(text);
    while (!result.empty() && text_columns(result) + 1 > width) {
        const auto lead = static_cast<unsigned char>(result.front());
        std::size_t length = 1;
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
        }
        result.erase(0, std::min(length, result.size()));
    }
    return "…" + result;
}

}  // namespace

std::string_view source_label(DiskCategory category) {
    return ui::source_label(category);
}

std::string_view source_label(const DiskSource& source) {
    return ui::source_label(source);
}

std::optional<OverviewChoice> show_disk_overview(std::span<const DiskSource> sources) {
    struct Usage {
        std::uint64_t bytes;
        bool partial;
        bool missing;
    };
    std::vector<std::optional<Usage>> usage(sources.size());
    std::mutex usage_mutex;
    std::size_t active_source = 0;
    std::jthread scan([&](std::stop_token stop) {
        for (std::size_t index = 0; index < sources.size() && !stop.stop_requested(); ++index) {
            const auto measured = measure_disk_source(sources[index], stop);
            const std::lock_guard lock(usage_mutex);
            usage[index] = Usage{measured.bytes, measured.partial, measured.missing};
            active_source = index + 1;
        }
    });

    const auto home = [] {
        if (const auto* value = std::getenv("HOME"); value != nullptr) {
            return std::filesystem::path(value);
        }
        return std::filesystem::path(".");
    }();
    const auto rows = sources.size() + 3;  // Sources, specific software, installed software, and large files.
    std::size_t current = 0;
    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        draw_line(0, width, tr("overview.title"), true);
        if (height >= 6) {
            std::string columns(ui::overview_prefix_width, ' ');
            columns += tr("overview.usage");
            columns = pad_columns(std::move(columns), ui::overview_text_column);
            columns += tr("overview.category");
            draw_line(1, width, columns);
            const auto visible = static_cast<std::size_t>(height - 4);
            const auto first = current >= visible ? current + 1 - visible : 0;
            const std::lock_guard lock(usage_mutex);
            for (std::size_t i = first; i < rows && i - first < visible; ++i) {
                std::string usage_text(ui::overview_usage_width, ' ');
                std::string text;
                if (i == sources.size()) {
                    text = tr("source.app_data");
                    text += "  ";
                    text += tr("app.overview_hint");
                } else if (i == sources.size() + 1) {
                    text = tr("source.installed_software");
                    text += "  ";
                    text += tr("installed.overview_hint");
                } else if (i == sources.size() + 2) {
                    text = tr("source.large_files");
                    text += "  ";
                    text += home.native();
                } else {
                    if (!usage[i]) {
                        if (scan.get_stop_token().stop_requested()) {
                            text = tr("overview.not_scanned");
                        } else {
                            text = i == active_source ? tr("overview.scanning") :
                                                        tr("overview.waiting");
                        }
                    } else if (usage[i]->missing) {
                        text = tr("overview.not_found");
                    } else {
                        usage_text = ui::overview_usage_column(usage[i]->bytes,
                                                               usage[i]->partial);
                    }
                    if (!text.empty()) {
                        text += "  ";
                    }
                    text += source_label(sources[i]);
                    text += "  ";
                    if (sources[i].category == DiskCategory::trash && sources[i].roots.size() > 1) {
                        text += trf("trash.overview_locations", sources[i].roots.size());
                    } else {
                        text += sources[i].root.native();
                    }
                }
                std::string line(ui::overview_prefix_width, ' ');
                line += usage_text;
                line += std::string(ui::overview_gap_width, ' ');
                line += text;
                draw_line(2 + static_cast<int>(i - first), width, line, i == current);
            }
            draw_line(height - 2, width, tr("overview.note"));
            draw_line(height - 1, width, tr("overview.keys"));
        }
        refresh();

        switch (getch()) {
        case 'q':
            return std::nullopt;
        case 'a':
            show_about();
            break;
        case 27:
            scan.request_stop();
            break;
        case KEY_UP:
        case 'k':
            if (current > 0) {
                --current;
            }
            break;
        case KEY_DOWN:
        case 'j':
            if (current + 1 < rows) {
                ++current;
            }
            break;
        case KEY_ENTER:
        case '\r':
        case '\n':
            if (current == sources.size()) {
                return OverviewChoice{OverviewChoice::Kind::app_data, 0};
            }
            if (current == sources.size() + 1) {
                return OverviewChoice{OverviewChoice::Kind::installed_software, 0};
            }
            if (current == sources.size() + 2) {
                return OverviewChoice{OverviewChoice::Kind::large_files, 0};
            }
            if (!sources.empty()) {
                return OverviewChoice{OverviewChoice::Kind::source, current};
            }
            break;
        }
    }
}

void show_about() {
    const auto sections = about_sections();
    int height = 0;
    int width = 0;
    getmaxyx(stdscr, height, width);
    erase();
    if (height < 8) {
        draw_line(0, width, tr("common.window_quit"));
        refresh();
        timeout(-1);
        (void)getch();
        timeout(80);
        return;
    }

    draw_line(0, width, tr("about.title"), true);
    int row = 2;
    draw_line(row++, width, tr("about.tagline"));
    draw_line(row++, width, " " + std::string(tr("about.star")) + "  ·  " +
                               std::string(tr("about.star_url")) + " ", true);
    ++row;

    constexpr std::size_t label_width = 13;
    for (const auto& section : sections) {
        if (row >= height - 2) {
            break;
        }
        draw_line(row++, width, section.title, true);
        for (const auto& field : section.fields) {
            if (row >= height - 2) {
                break;
            }
            std::string line = "  ";
            line += pad_columns(field.label, label_width);
            line += "  ";
            const auto used = text_columns(line);
            const auto available = width > static_cast<int>(used) ?
                                       static_cast<std::size_t>(width) - used :
                                       1;
            line += field.keep_tail ? elide_head(field.value, available) :
                                      std::string(field.value);
            draw_line(row++, width, line);
        }
        ++row;
    }
    draw_line(height - 1, width, tr("about.ncurses_keys"));
    refresh();
    timeout(-1);
    (void)getch();
    timeout(80);
}

namespace {

std::string app_kind_label(preen::AppDataKind kind) {
    return std::string(tr(std::string("app.kind.") +
                          std::string(preen::app_data_kind_id(kind))));
}

std::string app_target_label(const preen::AppDataTarget& target) {
    return target.label.empty() ? app_kind_label(target.kind) : target.label;
}

std::string app_target_text(const preen::AppDataTarget& target) {
    std::string text = target.app_name + "  ·  " + app_target_label(target);
    if (target.directories.size() == 1) {
        text += "  " + target.directories.front().native();
    } else {
        text += "  " + trf("app.locations", target.directories.size());
    }
    if (target.running) {
        text += "  [" + std::string(tr("installed.state.running")) + "]";
    }
    return text;
}

}  // namespace

std::string app_bucket_label(preen::AppTimeBucket bucket, bool compact) {
    const auto prefix = compact ? "app.files.bucket.short." : "app.files.bucket.";
    return std::string(tr(std::string(prefix) +
                          std::string(preen::app_time_bucket_id(bucket))));
}

std::string app_file_date(std::int64_t seconds) {
    const std::time_t time = static_cast<std::time_t>(seconds);
    std::tm local{};
    if (localtime_r(&time, &local) == nullptr) {
        return {};
    }
    char buffer[16];
    if (std::strftime(buffer, sizeof buffer, "%Y-%m-%d", &local) == 0) {
        return {};
    }
    return buffer;
}

bool show_app_files(const preen::AppDataTarget& target) {
    enum class Page { list, confirm, report };
    enum class Sort { time_desc, time_asc, size, name };
    enum class BucketFilter { all, week, month, half_year, older };

    const auto label = target.label.empty() ?
                           std::string(tr(std::string("app.kind.") +
                                          std::string(preen::app_data_kind_id(target.kind)))) :
                           target.label;

    std::vector<preen::AppFile> files;
    std::vector<std::size_t> visible;
    std::vector<bool> selected;
    std::size_t selected_count = 0;
    std::uint64_t selected_bytes = 0;
    std::size_t current = 0;
    std::size_t confirm_cursor = 0;
    std::vector<std::size_t> confirmed;
    preen::LargeFileTrashResult report;
    Page page = Page::list;
    Sort sort = Sort::time_desc;
    BucketFilter bucket = BucketFilter::all;
    std::string notice;
    std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    std::atomic<bool> loading{true};
    std::atomic<std::uint64_t> visited{0};
    std::jthread worker;
    std::optional<preen::FilePreview> preview_cache;
    std::filesystem::path preview_path;
    std::int64_t preview_modified = 0;
    std::uint64_t preview_size = 0;
    int preview_rows_cached = 0;
    bool moved = false;

    const auto bucket_matches = [&](const preen::AppFile& file) {
        if (bucket == BucketFilter::all) {
            return true;
        }
        const auto value = preen::app_time_bucket(file.modified, now);
        switch (bucket) {
        case BucketFilter::all:
            return true;
        case BucketFilter::week:
            return value == preen::AppTimeBucket::within_7_days;
        case BucketFilter::month:
            return value == preen::AppTimeBucket::within_1_month;
        case BucketFilter::half_year:
            return value == preen::AppTimeBucket::within_6_months;
        case BucketFilter::older:
            return value == preen::AppTimeBucket::older;
        }
        return true;
    };

    const auto rebuild = [&] {
        visible.clear();
        for (std::size_t index = 0; index < files.size(); ++index) {
            if (bucket_matches(files[index])) {
                visible.push_back(index);
            }
        }
        switch (sort) {
        case Sort::time_desc:
            std::stable_sort(visible.begin(), visible.end(), [&](auto left, auto right) {
                return files[left].modified > files[right].modified;
            });
            break;
        case Sort::time_asc:
            std::stable_sort(visible.begin(), visible.end(), [&](auto left, auto right) {
                return files[left].modified < files[right].modified;
            });
            break;
        case Sort::size:
            std::stable_sort(visible.begin(), visible.end(), [&](auto left, auto right) {
                return files[left].allocated_bytes > files[right].allocated_bytes;
            });
            break;
        case Sort::name:
            std::stable_sort(visible.begin(), visible.end(), [&](auto left, auto right) {
                return files[left].path.native() < files[right].path.native();
            });
            break;
        }
        if (current >= visible.size()) {
            current = visible.empty() ? 0 : visible.size() - 1;
        }
    };

    const auto bucket_label = [&] {
        switch (bucket) {
        case BucketFilter::all:
            return std::string(tr("app.files.bucket.all"));
        case BucketFilter::week:
            return app_bucket_label(preen::AppTimeBucket::within_7_days, false);
        case BucketFilter::month:
            return app_bucket_label(preen::AppTimeBucket::within_1_month, false);
        case BucketFilter::half_year:
            return app_bucket_label(preen::AppTimeBucket::within_6_months, false);
        case BucketFilter::older:
            return app_bucket_label(preen::AppTimeBucket::older, false);
        }
        return std::string{};
    };

    const auto sort_label = [&] {
        switch (sort) {
        case Sort::time_desc:
            return std::string(tr("app.files.sort.time_desc"));
        case Sort::time_asc:
            return std::string(tr("app.files.sort.time_asc"));
        case Sort::size:
            return std::string(tr("app.files.sort.size"));
        case Sort::name:
            return std::string(tr("app.files.sort.name"));
        }
        return std::string{};
    };

    const auto stop_worker = [&] {
        if (worker.joinable()) {
            worker.request_stop();
            worker.join();
        }
    };

    const auto start_scan = [&] {
        stop_worker();
        files.clear();
        visible.clear();
        selected.clear();
        confirmed.clear();
        report = {};
        selected_count = 0;
        selected_bytes = 0;
        current = 0;
        confirm_cursor = 0;
        page = Page::list;
        sort = Sort::time_desc;
        bucket = BucketFilter::all;
        notice.clear();
        now = static_cast<std::int64_t>(std::time(nullptr));
        visited.store(0, std::memory_order_relaxed);
        loading.store(true, std::memory_order_release);
        worker = std::jthread([&](std::stop_token stop) {
            auto listing = preen::list_app_files(target, stop, [&](std::uint64_t count) {
                visited.store(count, std::memory_order_relaxed);
            });
            if (stop.stop_requested()) {
                loading.store(false, std::memory_order_release);
                return;
            }
            files = std::move(listing.files);
            selected.assign(files.size(), false);
            if (listing.cancelled) {
                notice = tr("scan.partial");
            }
            if (!listing.issues.empty()) {
                notice = trf("app.files.issues", listing.issues.size());
            }
            rebuild();
            loading.store(false, std::memory_order_release);
        });
    };

    const auto toggle = [&](std::size_t index) {
        if (index >= visible.size()) {
            return;
        }
        notice.clear();
        const auto file = visible[index];
        if (files[file].protected_file) {
            notice = tr("app.files.protected_selection");
            return;
        }
        const bool mark = !selected[file];
        selected[file] = mark;
        if (mark) {
            ++selected_count;
            selected_bytes += files[file].allocated_bytes;
        } else {
            --selected_count;
            selected_bytes -= files[file].allocated_bytes;
        }
    };

    const auto ensure_preview = [&](const preen::AppFile& file, int rows, int width)
        -> const preen::FilePreview* {
        if (preview_cache.has_value() && preview_path == file.path &&
            preview_modified == file.modified && preview_size == file.allocated_bytes &&
            preview_rows_cached == rows) {
            return &*preview_cache;
        }
        preview_cache = preen::load_file_preview(file.path, {std::max(1, width), std::max(1, rows)});
        preview_path = file.path;
        preview_modified = file.modified;
        preview_size = file.allocated_bytes;
        preview_rows_cached = rows;
        return &*preview_cache;
    };

    const auto draw_preview = [&](const preen::AppFile& file, int top, int rows, int width) {
        if (rows <= 0) {
            return;
        }
        draw_line(top, width, tr("app.files.preview_note"), true);
        if (file.protected_file) {
            draw_line(top + 1, width, tr("app.files.encrypted_preview"));
            return;
        }
        const auto* preview = ensure_preview(file, rows - 1, width);
        if (preview->kind == preen::PreviewKind::text) {
            for (std::size_t index = 0; index < preview->lines.size() &&
                                        static_cast<int>(index) < rows - 1;
                 ++index) {
                draw_line(top + 1 + static_cast<int>(index), width, preview->lines[index]);
            }
        } else if (preview->kind == preen::PreviewKind::image) {
            draw_line(top + 1, width,
                      trf("app.files.image_preview", preview->image.width, preview->image.height));
        } else if (!preview->note_key.empty()) {
            draw_line(top + 1, width, tr(preview->note_key));
        }
    };

    start_scan();
    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        draw_line(0, width, trf("app.files.title", target.app_name + " · " + label), true);
        if (height < 8) {
            draw_line(1, width, tr("common.window_back"));
            refresh();
            const int key = getch();
            if (key == 'q' || key == 27 || key == 'h') {
                break;
            }
            continue;
        }

        if (loading.load(std::memory_order_acquire)) {
            draw_line(1, width, tr("app.files.scanning"));
            draw_line(2, width, trf("app.files.progress",
                                    visited.load(std::memory_order_relaxed)));
            draw_line(height - 1, width, tr("app.files.report_keys"));
        } else if (files.empty()) {
            draw_line(1, width, notice.empty() ? tr("app.files.none") : notice);
            draw_line(height - 1, width, tr("app.files.keys"));
        } else if (page == Page::report) {
            const auto moved_count = static_cast<std::size_t>(
                std::count_if(report.outcomes.begin(), report.outcomes.end(), [](const auto& outcome) {
                    return outcome.state == preen::LargeFileTrashState::moved;
                }));
            draw_line(1, width, trf("app.files.result", moved_count, report.outcomes.size()));
            draw_line(2, width, tr("app.files.result_note"));
            const auto capacity = static_cast<std::size_t>(height - 4);
            const auto first = current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first;
                 index < report.outcomes.size() && index - first < capacity; ++index) {
                const auto& outcome = report.outcomes[index];
                std::string line = std::string(tr(outcome.state == preen::LargeFileTrashState::moved ?
                                                      "app.files.moved" :
                                                  outcome.state == preen::LargeFileTrashState::skipped ?
                                                      "app.files.skipped" :
                                                      "app.files.failed")) +
                                   "  " + outcome.path.native();
                if (outcome.error) {
                    line += "  (" + outcome.error.message() + ")";
                }
                draw_line(3 + static_cast<int>(index - first), width, line, index == current);
            }
            draw_line(height - 1, width, tr("app.files.report_keys"));
        } else if (page == Page::confirm) {
            draw_line(1, width, tr("app.files.confirm_warning"));
            draw_line(2, width, tr("app.files.confirm"));
            const auto capacity = static_cast<std::size_t>(height - 4);
            const auto first = current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first; index < confirmed.size() && index - first < capacity;
                 ++index) {
                const auto& file = files[confirmed[index]];
                const std::string line =
                    std::string("[x] ") + app_bucket_label(
                        preen::app_time_bucket(file.modified, now), true) + "  " +
                    app_file_date(file.modified) + "  " + size_column(file.allocated_bytes) +
                    "  " + file.relative_path.native();
                draw_line(3 + static_cast<int>(index - first), width, line, index == current);
            }
            draw_line(height - 1, width, tr("app.files.confirm_keys"));
        } else {
            int top = 1;
            if (target.kind == preen::AppDataKind::chat_history) {
                draw_line(top++, width, tr("app.files.encrypted"));
            }
            std::string summary = trf("app.files.summary", files.size(), visible.size(),
                                      selected_count, preen::format_bytes(selected_bytes));
            summary += "  ·  " + bucket_label() + "  ·  " + sort_label();
            draw_line(top++, width, notice.empty() ? summary : notice);
            const int preview_rows = height >= 16 ? std::min(8, height / 3) : 0;
            const auto capacity = static_cast<std::size_t>(
                std::max(1, height - top - preview_rows - 1));
            const auto first = current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first; index < visible.size() && index - first < capacity;
                 ++index) {
                const auto& file = files[visible[index]];
                const std::string marker = file.protected_file ? "[!] " :
                                           selected[visible[index]] ? "[x] " : "[ ] ";
                const std::string line =
                    marker + app_bucket_label(preen::app_time_bucket(file.modified, now), true) +
                    "  " + app_file_date(file.modified) + "  " +
                    size_column(file.allocated_bytes) + "  " + file.relative_path.native();
                draw_line(top + static_cast<int>(index - first), width, line, index == current);
            }
            if (preview_rows > 0 && current < visible.size()) {
                draw_preview(files[visible[current]], height - preview_rows - 1, preview_rows,
                             width);
            }
            draw_line(height - 1, width, tr("app.files.keys"));
        }
        refresh();

        const int key = getch();
        if (loading.load(std::memory_order_acquire)) {
            if (key == 'q' || key == 27 || key == 'h') {
                break;
            }
            continue;
        }
        if (page == Page::report) {
            if (key == 'q' || key == 27 || key == 'h') {
                moved = std::ranges::any_of(report.outcomes, [](const auto& outcome) {
                    return outcome.state == preen::LargeFileTrashState::moved;
                });
                break;
            }
            continue;
        }
        if (page == Page::confirm) {
            if (key == 'y' && preen::app_is_running(target.processes)) {
                notice = trf("app.running", target.app_name);
                page = Page::list;
            } else if (key == 'y') {
                std::vector<preen::AppFile> chosen;
                chosen.reserve(confirmed.size());
                for (const auto index : confirmed) {
                    chosen.push_back(files[index]);
                }
                report = preen::trash_app_files(chosen, target.processes);
                page = Page::report;
                current = 0;
            } else if (key == 'q' || key == 27 || key == 'h') {
                page = Page::list;
                current = confirm_cursor;
            }
            continue;
        }

        if (key == 'q' || key == 27 || key == 'h') {
            break;
        }
        switch (key) {
        case KEY_UP:
        case 'k':
            if (current > 0) {
                --current;
            }
            break;
        case KEY_DOWN:
        case 'j':
            if (current + 1 < visible.size()) {
                ++current;
            }
            break;
        case ' ':
            toggle(current);
            break;
        case 'a': {
            notice.clear();
            const bool all_selected = std::all_of(visible.begin(), visible.end(), [&](auto index) {
                return files[index].protected_file || selected[index];
            });
            const bool mark = !all_selected;
            for (const auto index : visible) {
                if (!files[index].protected_file) {
                    const bool old = selected[index];
                    if (old != mark) {
                        selected[index] = mark;
                        if (mark) {
                            ++selected_count;
                            selected_bytes += files[index].allocated_bytes;
                        } else {
                            --selected_count;
                            selected_bytes -= files[index].allocated_bytes;
                        }
                    }
                }
            }
            break;
        }
        case '[':
            bucket = bucket == BucketFilter::all ? BucketFilter::week :
                     bucket == BucketFilter::week ? BucketFilter::month :
                     bucket == BucketFilter::month ? BucketFilter::half_year :
                     bucket == BucketFilter::half_year ? BucketFilter::older :
                                                         BucketFilter::all;
            current = 0;
            rebuild();
            break;
        case ']':
            bucket = bucket == BucketFilter::all ? BucketFilter::older :
                     bucket == BucketFilter::older ? BucketFilter::half_year :
                     bucket == BucketFilter::half_year ? BucketFilter::month :
                     bucket == BucketFilter::month ? BucketFilter::week :
                                                         BucketFilter::all;
            current = 0;
            rebuild();
            break;
        case 's':
            sort = sort == Sort::time_desc ? Sort::time_asc :
                   sort == Sort::time_asc ? Sort::size : sort == Sort::size ? Sort::name :
                                                                            Sort::time_desc;
            rebuild();
            break;
        case 'd':
            if (selected_count == 0) {
                notice = tr("app.files.no_selection");
            } else if (preen::app_is_running(target.processes)) {
                notice = trf("app.running", target.app_name);
            } else {
                confirmed.clear();
                for (std::size_t index = 0; index < selected.size(); ++index) {
                    if (selected[index]) {
                        confirmed.push_back(index);
                    }
                }
                notice.clear();
                confirm_cursor = current;
                current = 0;
                page = Page::confirm;
            }
            break;
        case 'r':
            start_scan();
            break;
        }
    }
    stop_worker();
    return moved;
}

void show_app_cleanup() {
    enum class Page { list, confirm, report };

    const auto home = [] {
        if (const auto* value = std::getenv("HOME"); value != nullptr) {
            return std::filesystem::path(value);
        }
        return std::filesystem::path(".");
    }();

    std::vector<preen::AppDataTarget> targets;
    std::vector<bool> selected;
    std::size_t selected_count = 0;
    std::uint64_t estimated = 0;
    std::size_t current = 0;
    std::size_t confirm_cursor = 0;
    std::vector<std::size_t> confirmed;
    preen::CleanupReport report;
    Page page = Page::list;
    std::string notice;
    std::atomic<bool> loading{true};
    std::atomic<std::size_t> done{0};
    std::atomic<std::size_t> total{0};
    std::jthread worker;

    const auto stop_worker = [&] {
        if (worker.joinable()) {
            worker.request_stop();
            worker.join();
        }
    };

    const auto start_scan = [&] {
        stop_worker();
        targets.clear();
        selected.clear();
        selected_count = 0;
        estimated = 0;
        current = 0;
        confirm_cursor = 0;
        confirmed.clear();
        report.clear();
        page = Page::list;
        notice.clear();
        done.store(0, std::memory_order_relaxed);
        total.store(0, std::memory_order_relaxed);
        loading.store(true, std::memory_order_release);
        worker = std::jthread([&](std::stop_token stop) {
            std::vector<preen::AppDataTarget> found;
            std::string failure;
            try {
                found = preen::scan_app_data(
                    preen::default_app_rules(), home, stop,
                    [&](std::size_t completed, std::size_t all) {
                        done.store(completed, std::memory_order_relaxed);
                        total.store(all, std::memory_order_relaxed);
                    });
            } catch (const std::exception& error) {
                failure = error.what();
            }
            if (stop.stop_requested()) {
                loading.store(false, std::memory_order_release);
                return;
            }
            targets = std::move(found);
            selected.assign(targets.size(), false);
            if (!failure.empty()) {
                notice = trf("app.error", failure);
            }
            loading.store(false, std::memory_order_release);
        });
    };

    const auto row_count = [&] {
        switch (page) {
        case Page::list:
            return targets.size();
        case Page::confirm:
            return confirmed.size();
        case Page::report:
            return report.size();
        }
        return std::size_t{0};
    };

    const auto running_apps = [&] {
        std::set<std::string> names;
        for (std::size_t index = 0; index < targets.size(); ++index) {
            if (selected[index] && targets[index].running) {
                names.insert(targets[index].app_name);
            }
        }
        std::string text;
        for (const auto& name : names) {
            if (!text.empty()) {
                text += ", ";
            }
            text += name;
        }
        return text;
    };

    start_scan();
    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        draw_line(0, width, tr("app.title"), true);
        if (height < 7) {
            draw_line(1, width, tr("common.window_back"));
            refresh();
            const int key = getch();
            if (key == 'q' || key == 27 || key == 'h') {
                break;
            }
            continue;
        }

        if (loading.load(std::memory_order_acquire)) {
            draw_line(1, width, tr("app.scanning"));
            const auto all = total.load(std::memory_order_relaxed);
            if (all != 0) {
                draw_line(2, width,
                          trf("app.progress", done.load(std::memory_order_relaxed), all));
            }
            draw_line(height - 1, width, tr("app.report_keys"));
        } else if (targets.empty()) {
            draw_line(1, width, notice.empty() ? tr("app.none") : notice);
            draw_line(height - 1, width, tr("app.keys"));
        } else if (page == Page::report) {
            const auto removed = static_cast<std::size_t>(
                std::count_if(report.begin(), report.end(), [](const auto& outcome) {
                    return outcome.state == preen::CleanupState::removed;
                }));
            draw_line(1, width, trf("app.result", removed, report.size()));
            draw_line(2, width, tr("app.result_note"));
            const auto capacity = static_cast<std::size_t>(height - 5);
            const auto first = current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first; index < report.size() && index - first < capacity;
                 ++index) {
                const auto& outcome = report[index];
                std::string line = std::string(
                                       preen::ui::cleanup_outcome_label(outcome.state)) +
                                   "  " + outcome.relative_path.native();
                if (outcome.error) {
                    line += "  (" + outcome.error.message() + ")";
                }
                draw_line(3 + static_cast<int>(index - first), width, line, index == current);
            }
            draw_line(height - 1, width, tr("app.report_keys"));
        } else if (page == Page::confirm) {
            draw_line(1, width, tr("app.confirm_warning"));
            draw_line(2, width, tr("app.confirm"));
            const auto capacity = static_cast<std::size_t>(height - 5);
            const auto first = current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first; index < confirmed.size() && index - first < capacity;
                 ++index) {
                const auto& target = targets[confirmed[index]];
                std::string line = size_column(target.estimated_bytes) + "  " +
                                   app_target_text(target);
                draw_line(3 + static_cast<int>(index - first), width, line, index == current);
            }
            draw_line(height - 1, width, tr("app.confirm_keys"));
        } else {
            draw_line(1, width, tr("app.subtitle"));
            std::string summary = trf("app.summary", selected_count,
                                      preen::format_bytes(estimated));
            std::size_t issues = 0;
            for (const auto& target : targets) {
                issues += target.issues;
            }
            if (issues != 0) {
                summary += "  ·  " + trf("app.issues", issues);
            }
            draw_line(2, width, notice.empty() ? summary : notice);
            const auto capacity = static_cast<std::size_t>(height - 5);
            const auto first = current >= capacity ? current + 1 - capacity : 0;
            for (std::size_t index = first; index < targets.size() && index - first < capacity;
                 ++index) {
                const auto& target = targets[index];
                const std::string marker = selected[index] ? "[x] " : "[ ] ";
                const std::string line = marker + size_column(target.estimated_bytes) + "  " +
                                         app_target_text(target);
                draw_line(3 + static_cast<int>(index - first), width, line, index == current);
            }
            const auto running = running_apps();
            draw_line(height - 2, width, running.empty() ? tr("app.warning") :
                                                          trf("app.running", running));
            draw_line(height - 1, width, tr("app.keys"));
        }
        refresh();

        const int key = getch();
        if (loading.load(std::memory_order_acquire)) {
            if (key == 'q' || key == 27 || key == 'h') {
                break;
            }
            continue;
        }
        if (page == Page::report) {
            if (key == 'q' || key == 27 || key == 'h') {
                break;
            }
            continue;
        }
        if (page == Page::confirm) {
            if (key == 'y') {
                preen::CleanupReport result;
                for (const auto index : confirmed) {
                    auto part = preen::clean_app_data(targets[index]);
                    result.insert(result.end(), std::make_move_iterator(part.begin()),
                                  std::make_move_iterator(part.end()));
                }
                report = std::move(result);
                page = Page::report;
                current = 0;
            } else if (key == 'q' || key == 27 || key == 'h') {
                page = Page::list;
                current = confirm_cursor;
            }
            continue;
        }

        if (key == 'q' || key == 27 || key == 'h') {
            break;
        }
        switch (key) {
        case KEY_UP:
        case 'k':
            if (current > 0) {
                --current;
            }
            break;
        case KEY_DOWN:
        case 'j':
            if (current + 1 < row_count()) {
                ++current;
            }
            break;
        case ' ':
            notice.clear();
            if (current < selected.size()) {
                const bool mark = !selected[current];
                selected[current] = mark;
                if (mark) {
                    ++selected_count;
                    estimated += targets[current].estimated_bytes;
                } else {
                    --selected_count;
                    estimated -= targets[current].estimated_bytes;
                }
            }
            break;
        case 'a': {
            notice.clear();
            const bool mark = !std::all_of(selected.begin(), selected.end(),
                                           [](bool value) { return value; });
            selected.assign(selected.size(), mark);
            selected_count = mark ? selected.size() : 0;
            estimated = 0;
            if (mark) {
                for (const auto& target : targets) {
                    estimated += target.estimated_bytes;
                }
            }
            break;
        }
        case KEY_ENTER:
        case '\r':
        case '\n':
        case 'l':
            if (current < targets.size() && show_app_files(targets[current])) {
                start_scan();
            }
            break;
        case 'd':
            if (selected_count == 0) {
                notice = tr("app.no_selection");
            } else if (const auto running = running_apps(); !running.empty()) {
                notice = trf("app.running", running);
            } else {
                confirmed.clear();
                for (std::size_t index = 0; index < selected.size(); ++index) {
                    if (selected[index]) {
                        confirmed.push_back(index);
                    }
                }
                notice.clear();
                confirm_cursor = current;
                current = 0;
                page = Page::confirm;
            }
            break;
        case 'r':
            start_scan();
            break;
        }
    }
    stop_worker();
}

void show_file_details(const std::filesystem::path& path, const std::filesystem::file_status& status,
                       std::uint64_t allocated) {
    for (;;) {
        int height, width;
        getmaxyx(stdscr, height, width);
        erase();
        draw_line(0, width, tr("file.title"), true);
        if (height >= 6) {
            draw_line(1, width, trf("file.name", path.filename().native()));
            draw_line(2, width, trf("file.location", path.parent_path().native()));
            const std::string_view type = std::filesystem::is_regular_file(status) ? tr("file.regular") :
                std::filesystem::is_symlink(status) ? tr("file.symlink") : tr("file.other");
            draw_line(3, width, trf("file.usage", type, format_bytes(allocated)));
            draw_line(height - 1, width, tr("common.back_h"));
        }
        refresh();
        const int key = getch();
        if (key == 'h' || key == 'q' || key == 27 || key == KEY_BACKSPACE) {
            return;
        }
    }
}

}  // namespace preen::terminal
