#include "terminal_view.hpp"
#include "preen/scan.hpp"

#include <cstdlib>
#include <cwchar>
#include <mutex>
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

}  // namespace

std::string_view source_label(DiskCategory category) {
    return ui::source_label(category);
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
            std::uint64_t bytes = 0;
            bool partial = false;
            bool found = false;
            for (const auto& root : scan_roots(sources[index])) {
                const auto result = scan_directory(root, {stop, {}});
                bytes += result.allocated_bytes;
                partial = partial || result.cancelled || !result.issues.empty();
                const bool missing = result.entries.empty() && result.issues.size() == 1 &&
                                     result.issues.front().error == std::errc::no_such_file_or_directory &&
                                     result.issues.front().path == root;
                found = found || !missing;
                if (result.cancelled || stop.stop_requested()) {
                    break;
                }
            }
            const std::lock_guard lock(usage_mutex);
            usage[index] = Usage{bytes, partial, !found};
            active_source = index + 1;
        }
    });

    const auto home = [] {
        if (const auto* value = std::getenv("HOME"); value != nullptr) {
            return std::filesystem::path(value);
        }
        return std::filesystem::path(".");
    }();
    const auto rows = sources.size() + 2;  // Sources, installed software, and large files.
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
                    text = tr("source.installed_software");
                    text += "  ";
                    text += tr("installed.overview_hint");
                } else if (i == sources.size() + 1) {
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
                    text += source_label(sources[i].category);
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
                return OverviewChoice{OverviewChoice::Kind::installed_software, 0};
            }
            if (current == sources.size() + 1) {
                return OverviewChoice{OverviewChoice::Kind::large_files, 0};
            }
            if (!sources.empty()) {
                return OverviewChoice{OverviewChoice::Kind::source, current};
            }
            break;
        }
    }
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
