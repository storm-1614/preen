#include "preen/cache_cleanup.hpp"
#include "preen/app_cleanup.hpp"
#include "preen/about.hpp"
#include "preen/disk_sources.hpp"
#include "preen/file_preview.hpp"
#include "preen/i18n.hpp"
#include "preen/large_files.hpp"
#include "preen/package_manager.hpp"
#include "preen/journal_cleanup.hpp"
#include "preen/log_cleanup.hpp"
#include "preen/pacman_cleanup.hpp"
#include "preen/settings.hpp"
#include "preen/scan.hpp"
#include "preen/trash.hpp"
#include "preen/system_cache.hpp"
#include "cleanup_rows.hpp"
#include "log_rows.hpp"
#include "pacman_groups.hpp"
#include "trash_filter.hpp"
#include "tui_run.hpp"
#include "ui_text.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace preen::tui {
namespace {

namespace fs = std::filesystem;
using ftxui::Element;
using ftxui::Event;

using preen::tr;
using preen::trf;

bool is_char(const Event& event, std::string_view character) {
    return event.is_character() && event.character() == character;
}

fs::path home_directory() {
    if (const auto* value = std::getenv("HOME"); value != nullptr) {
        return fs::path(value);
    }
    return fs::path(".");
}

std::string format_index_time(std::int64_t timestamp) {
    if (timestamp <= 0) {
        return {};
    }
    const std::time_t value = static_cast<std::time_t>(timestamp);
    std::tm local{};
    if (localtime_r(&value, &local) == nullptr) {
        return {};
    }
    std::array<char, 32> buffer{};
    if (std::strftime(buffer.data(), buffer.size(), "%Y-%m-%d %H:%M", &local) == 0) {
        return {};
    }
    return buffer.data();
}

struct ViewSize {
    int width;
    int height;
};

ViewSize view_size(const ftxui::ScreenInteractive& screen) {
    // FTXUI renders once before copying the terminal size into Screen, so
    // query the terminal directly and fall back to the screen dimensions.
    const auto terminal = ftxui::Terminal::Size();
    return {
        terminal.dimx > 0 ? terminal.dimx : screen.dimx(),
        terminal.dimy > 0 ? terminal.dimy : screen.dimy(),
    };
}

std::string padded(std::string text, int width) {
    std::ranges::replace(text, '\n', ' ');
    std::ranges::replace(text, '\r', ' ');
    if (width <= 0) {
        return text;
    }
    const int cells = ftxui::string_width(text);
    if (cells < width) {
        text.append(static_cast<std::size_t>(width - cells), ' ');
    }
    return text;
}

struct Theme {
    std::string_view name;
    bool mono;
    ftxui::Color text;
    ftxui::Color on_bright;
    ftxui::Color blue;
    ftxui::Color blue_light;
    ftxui::Color cyan;
    ftxui::Color yellow;
    ftxui::Color yellow_light;
    ftxui::Color green;
    ftxui::Color green_light;
    ftxui::Color red;
    ftxui::Color red_light;
    ftxui::Color gray_light;
    ftxui::Color gray_dark;
    ftxui::Color header_bg;
    ftxui::Color selected_bg;
    ftxui::Color section_bg;
    ftxui::Color action_bg;
};

const std::array<Theme, 3> kThemes{{
    {"dark", false,
     ftxui::Color::White, ftxui::Color::Black,
     ftxui::Color::Blue, ftxui::Color::BlueLight,
     ftxui::Color::Cyan, ftxui::Color::Yellow, ftxui::Color::YellowLight,
     ftxui::Color::Green, ftxui::Color::GreenLight,
     ftxui::Color::Red, ftxui::Color::RedLight,
     ftxui::Color::GrayLight, ftxui::Color::GrayDark,
     ftxui::Color::Blue, ftxui::Color::BlueLight,
     ftxui::Color::Cyan, ftxui::Color::Yellow},
    {"light", false,
     ftxui::Color::Black, ftxui::Color::Black,
     ftxui::Color::Blue, ftxui::Color::Blue,
     ftxui::Color::Blue, ftxui::Color::Magenta, ftxui::Color::Magenta,
     ftxui::Color::Green, ftxui::Color::Green,
     ftxui::Color::Red, ftxui::Color::Red,
     ftxui::Color::GrayDark, ftxui::Color::GrayDark,
     ftxui::Color::GrayLight, ftxui::Color::CyanLight,
     ftxui::Color::GrayLight, ftxui::Color::Yellow},
    {"mono", true,
     ftxui::Color::Default, ftxui::Color::Default,
     ftxui::Color::Default, ftxui::Color::Default,
     ftxui::Color::Default, ftxui::Color::Default, ftxui::Color::Default,
     ftxui::Color::Default, ftxui::Color::Default,
     ftxui::Color::Default, ftxui::Color::Default,
     ftxui::Color::Default, ftxui::Color::Default,
     ftxui::Color::Default, ftxui::Color::Default,
     ftxui::Color::Default, ftxui::Color::Default},
}};

constexpr std::array<std::string_view, 4> kThemeChoices{"auto", "dark", "light", "mono"};

std::size_t g_theme_index = 0;
std::string g_theme_choice = "dark";

bool terminal_is_light() {
    const auto* value = std::getenv("COLORFGBG");
    if (value == nullptr || *value == '\0') {
        return false;
    }
    const std::string_view text(value);
    const auto separator = text.rfind(';');
    const auto background = separator == std::string_view::npos ? text : text.substr(separator + 1);
    int index = -1;
    const auto parsed = std::from_chars(background.data(), background.data() + background.size(), index);
    if (parsed.ec != std::errc{} || parsed.ptr != background.data() + background.size()) {
        return false;
    }
    return index == 7 || index >= 9;
}

const Theme& theme() {
    return kThemes[g_theme_index];
}

std::string_view theme_choice() {
    return g_theme_choice;
}

std::string_view theme_label() {
    if (theme().name == "light") {
        return tr("theme.light");
    }
    if (theme().name == "mono") {
        return tr("theme.mono");
    }
    return tr("theme.dark");
}

std::string_view theme_option_label(std::string_view choice) {
    if (choice == "auto") {
        return tr("theme.auto");
    }
    if (choice == "light") {
        return tr("theme.light");
    }
    if (choice == "mono") {
        return tr("theme.mono");
    }
    return tr("theme.dark");
}

std::size_t theme_choice_index() {
    const auto choice = theme_choice();
    for (std::size_t index = 0; index < kThemeChoices.size(); ++index) {
        if (kThemeChoices[index] == choice) {
            return index;
        }
    }
    return 1;
}

bool set_theme(std::string_view name) {
    std::string value(name);
    std::ranges::transform(value, value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    if (value == "default") {
        value = "dark";
    }
    if (value == "auto") {
        g_theme_choice = "auto";
        g_theme_index = terminal_is_light() ? 1 : 0;
        return true;
    }
    for (std::size_t index = 0; index < kThemes.size(); ++index) {
        if (kThemes[index].name == value) {
            g_theme_index = index;
            g_theme_choice = value;
            return true;
        }
    }
    return false;
}

void cycle_theme() {
    g_theme_index = (g_theme_index + 1) % kThemes.size();
    g_theme_choice = kThemes[g_theme_index].name;
}

ftxui::Color theme_fg(ftxui::Color color) {
    if (color == ftxui::Color::White) {
        return theme().text;
    }
    if (color == ftxui::Color::Black) {
        return theme().on_bright;
    }
    if (color == ftxui::Color::Blue) {
        return theme().blue;
    }
    if (color == ftxui::Color::BlueLight) {
        return theme().blue_light;
    }
    if (color == ftxui::Color::Cyan || color == ftxui::Color::CyanLight) {
        return theme().cyan;
    }
    if (color == ftxui::Color::Yellow) {
        return theme().yellow;
    }
    if (color == ftxui::Color::YellowLight) {
        return theme().yellow_light;
    }
    if (color == ftxui::Color::Green) {
        return theme().green;
    }
    if (color == ftxui::Color::GreenLight) {
        return theme().green_light;
    }
    if (color == ftxui::Color::Red) {
        return theme().red;
    }
    if (color == ftxui::Color::RedLight) {
        return theme().red_light;
    }
    if (color == ftxui::Color::GrayLight) {
        return theme().gray_light;
    }
    if (color == ftxui::Color::GrayDark) {
        return theme().gray_dark;
    }
    return color;
}

ftxui::Color theme_bg(ftxui::Color color) {
    if (color == ftxui::Color::Blue) {
        return theme().header_bg;
    }
    if (color == ftxui::Color::BlueLight) {
        return theme().selected_bg;
    }
    if (color == ftxui::Color::Cyan || color == ftxui::Color::CyanLight) {
        return theme().section_bg;
    }
    if (color == ftxui::Color::Yellow) {
        return theme().action_bg;
    }
    return color;
}

ftxui::Decorator fg(ftxui::Color color) {
    return ftxui::color(theme_fg(color));
}

ftxui::Decorator bg(ftxui::Color color) {
    return ftxui::bgcolor(theme_bg(color));
}

Element header_bar(std::string title) {
    const std::string badge_text = " FTXUI · " + std::string(theme_label()) + " ";
    if (theme().mono) {
        auto left = ftxui::text(" " + std::move(title) + " ") | ftxui::bold | ftxui::inverted;
        auto badge = ftxui::text(badge_text) | ftxui::bold | ftxui::underlined;
        return ftxui::hbox({left, ftxui::filler(), badge});
    }
    auto left = ftxui::text(" " + std::move(title) + " ") | ftxui::bold |
                fg(ftxui::Color::White) | bg(ftxui::Color::Blue);
    auto badge = ftxui::text(badge_text) | ftxui::bold |
                 fg(ftxui::Color::Black) | bg(ftxui::Color::Yellow);
    return ftxui::hbox({left, ftxui::filler() | bg(ftxui::Color::Blue), badge});
}

Element section_bar(std::string text, int width) {
    auto line = ftxui::text(padded(" " + std::move(text) + " ", width)) | ftxui::bold;
    return theme().mono ? line | ftxui::underlined : line | fg(ftxui::Color::Black) |
                                                           bg(ftxui::Color::Cyan);
}

Element footer_line(std::string text, ftxui::Color color = ftxui::Color::White) {
    return ftxui::text(std::move(text)) | fg(color);
}

Element footer_hint(std::string text) {
    return footer_line(std::move(text), ftxui::Color::White);
}

Element footer_notice(std::string text) {
    auto line = footer_line(std::move(text), ftxui::Color::RedLight);
    return theme().mono ? line | ftxui::bold : line;
}

Element action_bar(std::string text, int width) {
    auto line = ftxui::text(padded(std::move(text), width)) | ftxui::bold;
    return theme().mono ? line | ftxui::inverted : line | fg(ftxui::Color::Black) |
                                                            bg(ftxui::Color::Yellow);
}

std::string elide_text(const std::string& text, int width, bool keep_tail = false);

Element list_row(std::string prefix, std::string size, std::string text, bool selected,
                 ftxui::Color text_color = ftxui::Color::White,
                 ftxui::Color prefix_color = ftxui::Color::GrayDark,
                 int max_text_width = 0) {
    if (max_text_width > 0) {
        text = elide_text(text, max_text_width);
    }
    std::vector<Element> cells;
    if (!prefix.empty()) {
        cells.push_back(ftxui::text(std::move(prefix)) |
                        fg(selected ? ftxui::Color::White : prefix_color));
    }
    if (!size.empty()) {
        cells.push_back(ftxui::text(std::move(size)) |
                        fg(selected ? ftxui::Color::White : ftxui::Color::Cyan));
        cells.push_back(ftxui::text("  "));
    }
    cells.push_back(ftxui::text(std::move(text)) |
                    fg(selected ? ftxui::Color::White : text_color));
    cells.push_back(ftxui::filler());
    auto row = ftxui::hbox(std::move(cells));
    if (selected) {
        row = row | ftxui::bold;
        row = theme().mono ? row | ftxui::inverted : row | bg(ftxui::Color::BlueLight);
    }
    return row;
}

Element text_row(std::string text, bool selected,
                 ftxui::Color color = ftxui::Color::White) {
    auto row = ftxui::hbox({ftxui::text(std::move(text)) |
                                fg(selected ? ftxui::Color::White : color),
                            ftxui::filler()});
    if (selected) {
        row = row | ftxui::bold;
        row = theme().mono ? row | ftxui::inverted : row | bg(ftxui::Color::BlueLight);
    }
    return row;
}

Element blank_line() {
    return ftxui::text(" ");
}

void erase_last_utf8(std::string& text) {
    if (text.empty()) {
        return;
    }
    std::size_t position = text.size() - 1;
    while (position > 0 && (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80) {
        --position;
    }
    text.erase(position);
}

bool matches_filter(std::string_view value, std::string_view query) {
    if (query.empty()) {
        return true;
    }
    return preen::ui::folded(value).find(preen::ui::folded(query)) != std::string::npos;
}

enum class ListSort { size, name };

std::string sort_label(ListSort sort) {
    return sort == ListSort::size ? tr("list.sort_size") : tr("list.sort_name");
}

template <typename Submit, typename Change>
bool handle_text_prompt(const Event& event, bool& active, std::string& text,
                        const Submit& submit, const Change& change) {
    if (!active) {
        return false;
    }
    if (event == Event::Escape) {
        active = false;
        text.clear();
    } else if (event == Event::Return) {
        auto value = text;
        active = false;
        text.clear();
        submit(std::move(value));
    } else if (event == Event::Backspace) {
        erase_last_utf8(text);
        change(text);
    } else if (event.is_character() && text.size() < 240) {
        text += event.character();
        change(text);
    }
    return true;
}

Element filter_bar(std::string label, const std::string& text) {
    auto content = ftxui::text(" " + std::move(label) + text + "▏") | ftxui::bold;
    if (theme().mono) {
        return ftxui::hbox({content | ftxui::inverted, ftxui::filler() | ftxui::inverted});
    }
    return ftxui::hbox({content | fg(ftxui::Color::Black) | bg(ftxui::Color::Cyan),
                        ftxui::filler() | bg(ftxui::Color::Cyan)});
}


struct DetailField {
    std::string label;
    std::string value;
    ftxui::Color color = ftxui::Color::White;
    bool keep_tail = false;
    bool wide = false;
};

struct FileDetail {
    fs::path path;
    bool directory = false;
    bool symlink = false;
    bool regular = false;
    std::uint64_t size = 0;
    std::int64_t modified = 0;
    std::string permissions;
    std::string owner;
    std::string target;
};

constexpr int detail_pane_min_width = 104;
constexpr int detail_pane_width = 42;
constexpr int detail_inner_width = detail_pane_width - 4;

bool detail_pane_fits(int width) {
    return width >= detail_pane_min_width;
}

// Truncate text to a display width, counting wide glyphs correctly. The
// ellipsis takes one column; keep_tail preserves the end of a path.
std::string elide_text(const std::string& text, int width, bool keep_tail) {
    if (width <= 0) {
        return {};
    }
    if (ftxui::string_width(text) <= width) {
        return text;
    }
    if (width == 1) {
        return "…";
    }
    std::vector<std::pair<std::size_t, std::size_t>> glyphs;
    for (std::size_t i = 0; i < text.size();) {
        std::size_t length = 1;
        const auto lead = static_cast<unsigned char>(text[i]);
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
        }
        length = std::min(length, text.size() - i);
        glyphs.emplace_back(i, length);
        i += length;
    }
    const int budget = width - 1;
    std::string out;
    int used = 0;
    if (keep_tail) {
        for (auto it = glyphs.rbegin(); it != glyphs.rend(); ++it) {
            const auto glyph = text.substr(it->first, it->second);
            const int glyph_width = ftxui::string_width(glyph);
            if (used + glyph_width > budget) {
                break;
            }
            out.insert(0, glyph);
            used += glyph_width;
        }
        out.insert(0, "…");
    } else {
        for (const auto& [offset, length] : glyphs) {
            const auto glyph = text.substr(offset, length);
            const int glyph_width = ftxui::string_width(glyph);
            if (used + glyph_width > budget) {
                break;
            }
            out += glyph;
            used += glyph_width;
        }
        out += "…";
    }
    return out;
}

std::string permission_text(mode_t mode) {
    constexpr std::array<mode_t, 9> bits{S_IRUSR, S_IWUSR, S_IXUSR, S_IRGRP, S_IWGRP,
                                         S_IXGRP, S_IROTH, S_IWOTH, S_IXOTH};
    constexpr std::string_view letters = "rwxrwxrwx";
    std::string text = "---------";
    for (std::size_t i = 0; i < bits.size(); ++i) {
        if ((mode & bits[i]) != 0) {
            text[i] = letters[i];
        }
    }
    return text;
}

std::string owner_text(uid_t uid, gid_t gid) {
    std::array<char, 1024> buffer{};
    std::string user_name = std::to_string(uid);
    passwd user_entry{};
    passwd* user_result = nullptr;
    if (getpwuid_r(uid, &user_entry, buffer.data(), buffer.size(), &user_result) == 0 &&
        user_result != nullptr) {
        user_name = user_result->pw_name;
    }
    std::string group_name = std::to_string(gid);
    group group_entry{};
    group* group_result = nullptr;
    if (getgrgid_r(gid, &group_entry, buffer.data(), buffer.size(), &group_result) == 0 &&
        group_result != nullptr) {
        group_name = group_result->gr_name;
    }
    return user_name + ":" + group_name;
}

FileDetail read_file_detail(const fs::path& path, std::uint64_t size) {
    FileDetail detail;
    detail.path = path;
    detail.size = size;
    struct stat status {};
    if (::lstat(path.c_str(), &status) == 0) {
        detail.directory = S_ISDIR(status.st_mode);
        detail.symlink = S_ISLNK(status.st_mode);
        detail.regular = S_ISREG(status.st_mode);
        detail.modified = status.st_mtime;
        detail.permissions = permission_text(status.st_mode);
        detail.owner = owner_text(status.st_uid, status.st_gid);
    }
    if (detail.symlink) {
        std::error_code error;
        const auto target = fs::read_symlink(path, error);
        if (!error) {
            detail.target = target.native();
        }
    }
    return detail;
}

std::string detail_type_label(const FileDetail& detail) {
    if (detail.directory) {
        return tr("file.directory");
    }
    if (detail.symlink) {
        return tr("file.symlink");
    }
    if (detail.regular) {
        return tr("file.regular");
    }
    return tr("file.other");
}

std::vector<DetailField> detail_fields(const FileDetail& detail, std::string rule = {}) {
    std::vector<DetailField> fields;
    fields.push_back({std::string(tr("detail.path")), detail.path.native(),
                      ftxui::Color::White, true, true});
    fields.push_back({std::string(tr("detail.type")), detail_type_label(detail),
                      ftxui::Color::Yellow});
    fields.push_back({std::string(tr("detail.size")), preen::format_bytes(detail.size),
                      ftxui::Color::Cyan});
    if (detail.modified > 0) {
        fields.push_back({std::string(tr("detail.modified")),
                          format_index_time(detail.modified), ftxui::Color::GrayLight});
    }
    if (!detail.permissions.empty()) {
        fields.push_back({std::string(tr("detail.permissions")), detail.permissions,
                          ftxui::Color::GrayLight});
    }
    if (!detail.owner.empty()) {
        fields.push_back({std::string(tr("detail.owner")), detail.owner,
                          ftxui::Color::GrayLight});
    }
    if (!detail.target.empty()) {
        fields.push_back({std::string(tr("detail.target")), detail.target,
                          ftxui::Color::Cyan, true});
    }
    if (!rule.empty()) {
        fields.push_back({std::string(tr("detail.rule")), std::move(rule),
                          ftxui::Color::Green});
    }
    return fields;
}

std::string detail_summary(const FileDetail& detail, std::string_view rule = {}) {
    std::string text = "› " + detail.path.filename().native();
    text += "  ·  " + detail_type_label(detail);
    text += "  ·  " + preen::format_bytes(detail.size);
    if (detail.modified > 0) {
        text += "  ·  " + format_index_time(detail.modified);
    }
    if (!rule.empty()) {
        text += "  ·  " + std::string(rule);
    }
    return text;
}

int detail_field_rows(const std::vector<DetailField>& fields) {
    int rows = 0;
    for (const auto& field : fields) {
        rows += field.wide ? 2 : 1;
    }
    return rows;
}

int detail_label_width(const std::vector<DetailField>& fields) {
    int width = 0;
    for (const auto& field : fields) {
        if (!field.wide) {
            width = std::max(width, ftxui::string_width(field.label));
        }
    }
    return std::min(detail_inner_width / 2, width + 1);
}

int detail_preview_rows(const std::vector<DetailField>& fields, int height) {
    const int content = std::max(3, height) - 2;
    return std::max(0, content - detail_field_rows(fields) - 2);
}

struct PreviewCache {
    std::optional<FilePreview> preview;
    fs::path path;
    std::int64_t modified = 0;
    std::uint64_t size = 0;
    int rows = 0;

    void ensure(const FileDetail& detail, int wanted_rows) {
        if (wanted_rows <= 0) {
            preview.reset();
            path.clear();
            rows = 0;
            return;
        }
        if (preview.has_value() && path == detail.path && modified == detail.modified &&
            size == detail.size && rows == wanted_rows) {
            return;
        }
        preview = load_file_preview(detail.path, {detail_inner_width, wanted_rows});
        path = detail.path;
        modified = detail.modified;
        size = detail.size;
        rows = wanted_rows;
    }
};

std::array<std::uint8_t, 3> preview_pixel(const PreviewImage& image, int x, int y) {
    const auto* pixel = image.rgb.data() +
                        (static_cast<std::size_t>(y) * image.width + x) * 3;
    return {pixel[0], pixel[1], pixel[2]};
}

Element preview_image_element(const PreviewImage& image, int columns) {
    const int width = std::min(image.width, columns);
    constexpr std::array<std::string_view, 5> shades{" ", "░", "▒", "▓", "█"};
    std::vector<Element> rows;
    rows.reserve(static_cast<std::size_t>((image.height + 1) / 2));
    for (int y = 0; y < image.height; y += 2) {
        std::vector<Element> cells;
        cells.reserve(static_cast<std::size_t>(width));
        for (int x = 0; x < width; ++x) {
            const auto top = preview_pixel(image, x, y);
            const auto bottom = preview_pixel(image, x, std::min(y + 1, image.height - 1));
            if (theme().mono) {
                const int luminance = (top[0] + top[1] + top[2] + bottom[0] + bottom[1] +
                                       bottom[2]) / 6;
                cells.push_back(ftxui::text(std::string(shades[std::clamp(luminance / 52, 0, 4)])));
            } else {
                cells.push_back(ftxui::text("▀") |
                                fg(ftxui::Color::RGB(top[0], top[1], top[2])) |
                                bg(ftxui::Color::RGB(bottom[0], bottom[1], bottom[2])));
            }
        }
        rows.push_back(ftxui::hbox(std::move(cells)));
    }
    return ftxui::vbox(std::move(rows));
}

Element preview_element(const FilePreview& preview, int rows, int columns) {
    if (preview.kind == PreviewKind::image && !preview.image.empty()) {
        return preview_image_element(preview.image, columns);
    }
    if (preview.kind == PreviewKind::text && !preview.lines.empty()) {
        std::vector<Element> lines;
        for (std::size_t i = 0; i < preview.lines.size() && static_cast<int>(i) < rows; ++i) {
            lines.push_back(ftxui::text(elide_text(preview.lines[i], columns)) |
                            fg(ftxui::Color::GrayLight));
        }
        return ftxui::vbox(std::move(lines));
    }
    if (!preview.note_key.empty()) {
        return ftxui::text(tr(preview.note_key)) | fg(ftxui::Color::GrayDark);
    }
    return ftxui::text("");
}

Element detail_pane(std::vector<DetailField> fields,
                    const std::optional<FilePreview>& preview, int height) {
    const int label_width = detail_label_width(fields);
    std::vector<Element> lines;
    for (const auto& field : fields) {
        if (field.wide) {
            lines.push_back(ftxui::text(elide_text(field.label, detail_inner_width)) |
                            fg(ftxui::Color::GrayDark));
            lines.push_back(ftxui::text(elide_text(field.value, detail_inner_width,
                                                   field.keep_tail)) |
                            fg(field.color));
            continue;
        }
        std::string label = field.label;
        const int padding = label_width - ftxui::string_width(label);
        if (padding > 0) {
            label.append(static_cast<std::size_t>(padding), ' ');
        }
        lines.push_back(ftxui::hbox({
            ftxui::text(std::move(label)) | fg(ftxui::Color::GrayDark),
            ftxui::text(elide_text(field.value, detail_inner_width - label_width)) |
                fg(field.color),
        }));
    }
    const int rows = detail_preview_rows(fields, height);
    if (preview.has_value() && rows > 0) {
        lines.push_back(ftxui::separator());
        lines.push_back(ftxui::text(tr("detail.preview")) | fg(ftxui::Color::Cyan) |
                        ftxui::bold);
        lines.push_back(preview_element(*preview, rows, detail_inner_width));
    }
    auto title = ftxui::text(" " + std::string(tr("detail.title")) + " ") | ftxui::bold;
    if (!theme().mono) {
        title = std::move(title) | fg(ftxui::Color::Cyan);
    }
    auto content = ftxui::vbox(std::move(lines)) | ftxui::flex;
    return ftxui::window(std::move(title), std::move(content)) |
           ftxui::size(ftxui::WIDTH, ftxui::EQUAL, detail_pane_width) |
           ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, std::max(3, height));
}

Element flex_rows(std::vector<Element> rows) {
    if (rows.empty()) {
        return ftxui::filler();
    }
    return ftxui::vbox(std::move(rows)) | ftxui::flex;
}

int page_capacity(int height, int reserved) {
    return std::max(0, height - reserved);
}

class Screen;

struct Transition {
    enum class Kind { none, pop, push, quit } kind = Kind::none;
    std::unique_ptr<Screen> next;
    bool refresh_parent = false;

    static Transition pop(bool refresh = false) {
        Transition transition;
        transition.kind = Kind::pop;
        transition.refresh_parent = refresh;
        return transition;
    }
    static Transition push(std::unique_ptr<Screen> next) {
        Transition transition;
        transition.kind = Kind::push;
        transition.next = std::move(next);
        return transition;
    }
    static Transition quit() {
        Transition transition;
        transition.kind = Kind::quit;
        return transition;
    }
};

class Screen {
public:
    virtual ~Screen() = default;
    virtual Element Render() = 0;
    virtual Transition OnEvent(const Event& event) = 0;
    virtual void OnResume(bool refresh) { (void)refresh; }
    virtual void OnPause() {}
    [[nodiscard]] virtual bool is_help() const { return false; }
    [[nodiscard]] virtual bool is_theme_picker() const { return false; }
    [[nodiscard]] virtual bool is_about() const { return false; }
    [[nodiscard]] virtual bool can_open_help() const { return true; }
};

class VimState {
public:
    enum class Kind { none, up, down, top, bottom, half_up, half_down, page_up, page_down };

    struct Result {
        bool handled = false;
        Kind kind = Kind::none;
        int count = 1;
        bool explicit_count = false;
    };

    Result feed(const Event& event) {
        if (event == Event::Escape) {
            if (g_pending_ || has_count_) {
                reset();
                return {true, Kind::none, 1, false};
            }
            return {};
        }
        if (event.is_character()) {
            const auto text = event.character();
            if (text.size() == 1) {
                const char character = text[0];
                if (character >= '1' && character <= '9') {
                    push_digit(character - '0');
                    return {true, Kind::none, 1, false};
                }
                if (character == '0' && has_count_) {
                    push_digit(0);
                    return {true, Kind::none, 1, false};
                }
                if (character == '0') {
                    reset();
                    return {true, Kind::top, 1, false};
                }
                if (g_pending_) {
                    g_pending_ = false;
                    if (character == 'g') {
                        return motion(Kind::top);
                    }
                    reset();
                    return {true, Kind::none, 1, false};
                }
                if (character == 'g') {
                    g_pending_ = true;
                    return {true, Kind::none, 1, false};
                }
                if (character == 'j') {
                    return motion(Kind::down);
                }
                if (character == 'k') {
                    return motion(Kind::up);
                }
                if (character == 'G') {
                    return motion(Kind::bottom);
                }
            }
            reset();
            return {};
        }
        if (event == Event::ArrowDown) {
            return arrow(Kind::down);
        }
        if (event == Event::ArrowUp) {
            return arrow(Kind::up);
        }
        if (event == Event::Home) {
            return arrow(Kind::top);
        }
        if (event == Event::End) {
            return arrow(Kind::bottom);
        }
        if (event == Event::PageUp) {
            return arrow(Kind::page_up);
        }
        if (event == Event::PageDown) {
            return arrow(Kind::page_down);
        }
        if (event == Event::CtrlD) {
            return motion(Kind::half_down);
        }
        if (event == Event::CtrlU) {
            return motion(Kind::half_up);
        }
        if (event == Event::CtrlF) {
            return motion(Kind::page_down);
        }
        if (event == Event::CtrlB) {
            return motion(Kind::page_up);
        }
        reset();
        return {};
    }

    void reset() {
        count_ = 0;
        has_count_ = false;
        g_pending_ = false;
    }

private:
    void push_digit(int digit) {
        count_ = std::min(9999, count_ * 10 + digit);
        has_count_ = true;
    }

    Result motion(Kind kind) {
        Result result{true, kind, has_count_ ? count_ : 1, has_count_};
        reset();
        return result;
    }

    Result arrow(Kind kind) {
        reset();
        return {true, kind, 1, false};
    }

    int count_ = 0;
    bool has_count_ = false;
    bool g_pending_ = false;
};

void apply_motion(std::size_t& cursor, int rows, int page, const VimState::Result& motion) {
    if (rows <= 0) {
        cursor = 0;
        return;
    }
    const auto count = static_cast<long long>(std::max(1, motion.count));
    long long target = static_cast<long long>(cursor);
    switch (motion.kind) {
    case VimState::Kind::none:
        return;
    case VimState::Kind::up:
        target -= count;
        break;
    case VimState::Kind::down:
        target += count;
        break;
    case VimState::Kind::top:
        target = motion.explicit_count ? count - 1 : 0;
        break;
    case VimState::Kind::bottom:
        target = motion.explicit_count ? count - 1 : rows - 1;
        break;
    case VimState::Kind::half_up:
        target -= static_cast<long long>(std::max(1, page / 2)) * count;
        break;
    case VimState::Kind::half_down:
        target += static_cast<long long>(std::max(1, page / 2)) * count;
        break;
    case VimState::Kind::page_up:
        target -= static_cast<long long>(std::max(1, page)) * count;
        break;
    case VimState::Kind::page_down:
        target += static_cast<long long>(std::max(1, page)) * count;
        break;
    }
    cursor = static_cast<std::size_t>(std::clamp<long long>(target, 0, rows - 1));
}

class ScanJob {
public:
    explicit ScanJob(ftxui::ScreenInteractive& screen) : screen_(screen) {}
    ~ScanJob() { cancel(); }

    void start(fs::path root) {
        cancel();
        visited_.store(0, std::memory_order_relaxed);
        last_post_.store(0, std::memory_order_relaxed);
        std::promise<ScanResult> promise;
        future_ = promise.get_future();
        worker_ = std::jthread(
            [this, root = std::move(root), promise = std::move(promise)](std::stop_token stop) mutable {
                try {
                    auto result = preen::scan_directory(root, {
                        stop,
                        [this](std::uint64_t count) {
                            visited_.store(count, std::memory_order_relaxed);
                            maybe_post();
                        }
                    });
                    promise.set_value(std::move(result));
                } catch (...) {
                    promise.set_exception(std::current_exception());
                }
                screen_.PostEvent(Event::Custom);
            });
    }

    [[nodiscard]] bool pending() const { return future_.valid(); }

    [[nodiscard]] bool ready() const {
        return future_.valid() &&
               future_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
    }

    [[nodiscard]] ScanResult take() { return future_.get(); }

    [[nodiscard]] std::uint64_t visited() const {
        return visited_.load(std::memory_order_relaxed);
    }

    void request_stop() {
        if (worker_.joinable()) {
            worker_.request_stop();
        }
    }

    void cancel() {
        if (worker_.joinable()) {
            worker_.request_stop();
            worker_.join();
        }
    }

private:
    void maybe_post() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        auto last = last_post_.load(std::memory_order_relaxed);
        if (now - last < 50'000'000) {
            return;
        }
        if (last_post_.compare_exchange_strong(last, now)) {
            screen_.PostEvent(Event::Custom);
        }
    }

    ftxui::ScreenInteractive& screen_;
    std::future<ScanResult> future_;
    std::jthread worker_;
    std::atomic<std::uint64_t> visited_{0};
    std::atomic<long long> last_post_{0};
};

class LargeFileJob {
public:
    explicit LargeFileJob(ftxui::ScreenInteractive& screen) : screen_(screen) {}
    ~LargeFileJob() { cancel(); }

    void start(fs::path root, std::uint64_t min_bytes, std::size_t max_results,
               std::vector<std::string> include_globs,
               std::vector<std::string> exclude_globs) {
        cancel();
        visited_.store(0, std::memory_order_relaxed);
        last_post_.store(0, std::memory_order_relaxed);
        std::promise<LargeFileResult> promise;
        future_ = promise.get_future();
        worker_ = std::jthread(
            [this, root = std::move(root), min_bytes, max_results,
             include_globs = std::move(include_globs),
             exclude_globs = std::move(exclude_globs),
             promise = std::move(promise)](std::stop_token stop) mutable {
                try {
                    LargeFileOptions options;
                    options.filter.min_bytes = min_bytes;
                    options.filter.max_results = max_results;
                    options.filter.include_globs = std::move(include_globs);
                    options.filter.exclude_globs = std::move(exclude_globs);
                    options.stop = stop;
                    options.on_progress = [this](std::uint64_t count) {
                        visited_.store(count, std::memory_order_relaxed);
                        maybe_post();
                    };
                    promise.set_value(preen::find_large_files(root, options));
                } catch (...) {
                    promise.set_exception(std::current_exception());
                }
                screen_.PostEvent(Event::Custom);
            });
    }

    [[nodiscard]] bool pending() const { return future_.valid(); }

    [[nodiscard]] bool ready() const {
        return future_.valid() &&
               future_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
    }

    [[nodiscard]] LargeFileResult take() { return future_.get(); }

    [[nodiscard]] std::uint64_t visited() const {
        return visited_.load(std::memory_order_relaxed);
    }

    void request_stop() {
        if (worker_.joinable()) {
            worker_.request_stop();
        }
    }

    void cancel() {
        if (worker_.joinable()) {
            worker_.request_stop();
            worker_.join();
        }
    }

private:
    void maybe_post() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        auto last = last_post_.load(std::memory_order_relaxed);
        if (now - last < 50'000'000) {
            return;
        }
        if (last_post_.compare_exchange_strong(last, now)) {
            screen_.PostEvent(Event::Custom);
        }
    }

    ftxui::ScreenInteractive& screen_;
    std::future<LargeFileResult> future_;
    std::jthread worker_;
    std::atomic<std::uint64_t> visited_{0};
    std::atomic<long long> last_post_{0};
};

class InstalledSoftwareJob {
public:
    explicit InstalledSoftwareJob(ftxui::ScreenInteractive& screen, const PackageManager& manager)
        : screen_(screen), manager_(manager) {}
    ~InstalledSoftwareJob() { cancel(); }

    void start() {
        cancel();
        progress_.store(0, std::memory_order_relaxed);
        last_post_.store(0, std::memory_order_relaxed);
        std::promise<InstalledSoftwareScan> promise;
        future_ = promise.get_future();
        worker_ = std::jthread([this, promise = std::move(promise)](std::stop_token stop) mutable {
            try {
                const auto progress = [this](std::size_t count) {
                    progress_.store(count, std::memory_order_relaxed);
                    maybe_post();
                };
                PackageScanOptions options;
                options.progress = progress;
                options.stop = stop;
                promise.set_value(manager_.scan_installed(options, manager_.runner()));
            } catch (...) {
                promise.set_exception(std::current_exception());
            }
            screen_.PostEvent(Event::Custom);
        });
    }

    [[nodiscard]] bool pending() const { return future_.valid(); }

    [[nodiscard]] bool ready() const {
        return future_.valid() &&
               future_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
    }

    [[nodiscard]] InstalledSoftwareScan take() { return future_.get(); }

    [[nodiscard]] std::size_t progress() const {
        return progress_.load(std::memory_order_relaxed);
    }

    void request_stop() {
        if (worker_.joinable()) {
            worker_.request_stop();
        }
    }

    void cancel() {
        if (worker_.joinable()) {
            worker_.request_stop();
            worker_.join();
        }
    }

private:
    void maybe_post() {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        auto last = last_post_.load(std::memory_order_relaxed);
        if (now - last < 50'000'000) {
            return;
        }
        if (last_post_.compare_exchange_strong(last, now)) {
            screen_.PostEvent(Event::Custom);
        }
    }

    ftxui::ScreenInteractive& screen_;
    const PackageManager& manager_;
    std::future<InstalledSoftwareScan> future_;
    std::jthread worker_;
    std::atomic<std::size_t> progress_{0};
    std::atomic<long long> last_post_{0};
};

class FileDetailsScreen final : public Screen {
public:
    FileDetailsScreen(ftxui::ScreenInteractive& screen, fs::path path, fs::file_status status,
                      std::uint64_t allocated)
        : screen_(screen), path_(std::move(path)), status_(status), allocated_(allocated) {}

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        if (height <= 0) {
            return ftxui::text("");
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(tr("file.title")));
        if (height >= 6) {
            lines.push_back(footer_line(trf("file.name", path_.filename().native()),
                                        ftxui::Color::GrayLight));
            lines.push_back(footer_line(trf("file.location", path_.parent_path().native()),
                                        ftxui::Color::GrayLight));
            const std::string_view type = fs::is_regular_file(status_) ? tr("file.regular") :
                fs::is_symlink(status_) ? tr("file.symlink") : tr("file.other");
            lines.push_back(footer_line(trf("file.usage", type, preen::format_bytes(allocated_)),
                                        ftxui::Color::Cyan));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("vim.file.back")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Escape || event == Event::Backspace || is_char(event, "h") ||
            is_char(event, "q")) {
            return Transition::pop(false);
        }
        return {};
    }

private:
    ftxui::ScreenInteractive& screen_;
    fs::path path_;
    fs::file_status status_;
    std::uint64_t allocated_;
};

class LargeFilesScreen final : public Screen {
public:
    LargeFilesScreen(ftxui::ScreenInteractive& screen, fs::path root)
        : screen_(screen), root_(std::move(root)), job_(screen) {}

    [[nodiscard]] bool can_open_help() const override { return !prompt_active_; }

    void OnResume(bool) override {
        if (!started_) {
            started_ = true;
            refresh();
            return;
        }
        if (job_.ready()) {
            finish_job();
        }
    }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (prompt_active_) {
            return ftxui::vbox({
                header_bar(trf("large.title", root_.native())),
                footer_hint(tr("large.filter_prompt")),
                ftxui::text(prompt_text_ + "▏") | ftxui::bold | fg(ftxui::Color::White),
                ftxui::filler(),
                footer_line(tr("vim.prompt.keys")),
            });
        }
        if (height < 7) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }

        std::vector<Element> lines;
        lines.push_back(header_bar(trf("large.title", root_.native())));
        if (job_.pending()) {
            lines.push_back(footer_hint(trf("large.progress", job_.visited())));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("vim.large.cancel_keys")));
            return ftxui::vbox(std::move(lines));
        }

        if (page_ == Page::list) {
            if (result_.from_index) {
                lines.push_back(footer_hint(trf("large.indexed", preen::format_bytes(min_bytes()),
                                                result_.matched_files,
                                                format_index_time(result_.indexed_at))));
            } else {
                lines.push_back(footer_hint(trf("large.summary", preen::format_bytes(min_bytes()),
                                                result_.matched_files, result_.files.size())));
            }
            lines.push_back(footer_line(filter_.empty() ? tr("large.no_filter") :
                                                          trf("large.filter", filter_),
                                        ftxui::Color::Cyan));
        } else if (page_ == Page::issues) {
            lines.push_back(footer_hint(trf("large.issues_count", result_.issues.size())));
            lines.push_back(blank_line());
        } else if (page_ == Page::confirm) {
            std::uint64_t total = 0;
            for (const auto index : pending_) {
                total += result_.files[index].allocated_bytes;
            }
            lines.push_back(footer_hint(trf("large.confirm_summary", pending_.size(),
                                            preen::format_bytes(total))));
            lines.push_back(blank_line());
        } else {
            std::size_t removed = 0;
            if (report_) {
                removed = std::ranges::count_if(report_->outcomes, [](const auto& outcome) {
                    return outcome.state == LargeFileTrashState::moved;
                });
            }
            lines.push_back(footer_hint(trf("large.result", removed,
                                            report_ ? report_->outcomes.size() : 0,
                                            preen::format_bytes(report_ ? report_->moved_bytes : 0))));
            lines.push_back(blank_line());
        }

        const auto capacity = page_capacity(height, page_ == Page::list ? 5 : 4);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && cursor_ >= visible ? cursor_ + 1 - visible : 0;
        const auto rows = row_count();
        const int text_width = page_ == Page::list && detail_pane_fits(width)
                                   ? std::max(4, width - detail_pane_width - 16)
                                   : 0;
        std::vector<Element> row_elements;
        for (std::size_t row = first; row < rows && row - first < visible; ++row) {
            if (page_ == Page::list) {
                const auto& file = result_.files[row];
                row_elements.push_back(list_row(selected_.contains(row) ? "[x] " : "[ ] ",
                                                preen::ui::size_column(file.allocated_bytes),
                                                file.relative_path.native(), row == cursor_,
                                                ftxui::Color::White,
                                                selected_.contains(row) ? ftxui::Color::Green :
                                                                          ftxui::Color::GrayDark,
                                                text_width));
            } else if (page_ == Page::issues) {
                const auto& issue = result_.issues[row];
                row_elements.push_back(text_row(issue.path.native() + "  (" + issue.error.message() + ")",
                                                row == cursor_, ftxui::Color::RedLight));
            } else if (page_ == Page::confirm) {
                const auto& file = result_.files[pending_[row]];
                row_elements.push_back(list_row("", preen::ui::size_column(file.allocated_bytes),
                                                file.relative_path.native(), row == cursor_));
            } else if (report_) {
                const auto& outcome = report_->outcomes[row];
                const auto color = outcome.state == LargeFileTrashState::moved
                                       ? ftxui::Color::GreenLight
                                       : outcome.state == LargeFileTrashState::skipped
                                             ? ftxui::Color::YellowLight
                                             : ftxui::Color::RedLight;
                std::string line = std::string(tr(delete_label(outcome.state))) + "  " +
                                   outcome.path.native();
                if (outcome.error) {
                    line += "  (" + outcome.error.message() + ")";
                }
                row_elements.push_back(text_row(std::move(line), row == cursor_, color));
            }
        }
        if (rows == 0 && page_ == Page::list) {
            lines.push_back(footer_notice(trf("large.no_files", preen::format_bytes(min_bytes()))));
        }
        std::optional<FileDetail> selected_detail;
        if (page_ == Page::list && rows != 0 && cursor_ < rows) {
            const auto& file = result_.files[cursor_];
            selected_detail = read_file_detail(root_ / file.relative_path,
                                               file.allocated_bytes);
        }
        const bool detail_visible = detail_pane_fits(width) && height >= 14 &&
                                    selected_detail.has_value();
        auto list = flex_rows(std::move(row_elements));
        if (detail_visible) {
            auto fields = detail_fields(*selected_detail);
            preview_cache_.ensure(*selected_detail, detail_preview_rows(fields, capacity));
            lines.push_back(ftxui::hbox({std::move(list) | ftxui::flex,
                                         detail_pane(std::move(fields), preview_cache_.preview,
                                                     capacity)}));
        } else {
            lines.push_back(std::move(list));
        }
        if (page_ == Page::list) {
            std::uint64_t total = 0;
            for (const auto index : selected_) {
                if (index < result_.files.size()) {
                    total += result_.files[index].allocated_bytes;
                }
            }
            std::string hint;
            if (!selected_.empty()) {
                hint = trf("large.selected", selected_.size(), preen::format_bytes(total));
            } else if (!detail_visible && selected_detail.has_value()) {
                hint = elide_text(detail_summary(*selected_detail), std::max(1, width - 1));
            } else {
                hint = trf("large.issues_count", result_.issues.size());
            }
            lines.push_back(!notice_.empty() ? footer_notice(notice_) : footer_hint(std::move(hint)));
            lines.push_back(footer_line(tr("vim.large.keys")));
        } else if (page_ == Page::issues) {
            lines.push_back(footer_line(tr("vim.large.issue_keys")));
        } else if (page_ == Page::confirm) {
            lines.push_back(action_bar(tr("large.confirm_keys"), size.width));
        } else {
            lines.push_back(footer_line(tr("vim.large.back_keys")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            if (job_.ready()) {
                finish_job();
            }
            return {};
        }
        if (prompt_active_) {
            if (event == Event::Escape) {
                prompt_active_ = false;
                prompt_text_.clear();
            } else if (event == Event::Return) {
                prompt_active_ = false;
                filter_ = prompt_text_;
                prompt_text_.clear();
                refresh();
            } else if (event == Event::Backspace) {
                erase_last_utf8(prompt_text_);
            } else if (event.is_character() && prompt_text_.size() < 240) {
                prompt_text_ += event.character();
            }
            return {};
        }
        if (job_.pending()) {
            if (event == Event::Escape) {
                job_.request_stop();
            } else if (is_char(event, "q")) {
                return Transition::pop(false);
            }
            return {};
        }
        if (is_char(event, "q")) {
            return Transition::pop(false);
        }
        if (is_char(event, "h") || event == Event::Escape) {
            if (page_ == Page::list) {
                return Transition::pop(false);
            }
            if (page_ == Page::report) {
                refresh();
            } else {
                page_ = Page::list;
                cursor_ = 0;
            }
            return {};
        }

        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(cursor_, static_cast<int>(row_count()),
                             page_capacity(view_size(screen_).height, page_ == Page::list ? 5 : 4),
                             motion);
            }
            return {};
        }
        if (page_ == Page::confirm) {
            if (is_char(event, "y")) {
                std::vector<LargeFile> files;
                files.reserve(pending_.size());
                for (const auto index : pending_) {
                    if (index < result_.files.size()) {
                        files.push_back(result_.files[index]);
                    }
                }
                report_ = preen::trash_large_files(root_, files);
                std::vector<fs::path> moved;
                for (std::size_t i = 0; i < report_->outcomes.size() && i < files.size(); ++i) {
                    if (report_->outcomes[i].state == LargeFileTrashState::moved) {
                        moved.push_back(files[i].relative_path);
                    }
                }
                if (!moved.empty()) {
                    std::error_code ignored;
                    (void)index_.remove(root_, moved, ignored);
                }
                selected_.clear();
                pending_.clear();
                page_ = Page::report;
                cursor_ = 0;
            }
            return {};
        }
        if (page_ == Page::report) {
            return {};
        }
        if (page_ == Page::issues) {
            if (is_char(event, "e")) {
                page_ = Page::list;
                cursor_ = 0;
            }
            return {};
        }

        if (is_char(event, " ")) {
            if (!result_.files.empty()) {
                if (!selected_.erase(cursor_)) {
                    selected_.insert(cursor_);
                }
            }
        } else if (is_char(event, "a")) {
            if (selected_.size() == result_.files.size()) {
                selected_.clear();
            } else {
                selected_.clear();
                for (std::size_t index = 0; index < result_.files.size(); ++index) {
                    selected_.insert(index);
                }
            }
        } else if (is_char(event, "d")) {
            if (selected_.empty()) {
                notice_ = tr("large.no_selection");
            } else {
                pending_.assign(selected_.begin(), selected_.end());
                page_ = Page::confirm;
                cursor_ = 0;
            }
        } else if (is_char(event, "e")) {
            if (result_.issues.empty()) {
                notice_ = tr("large.no_issues");
            } else {
                page_ = Page::issues;
                cursor_ = 0;
            }
        } else if (is_char(event, "[")) {
            if (threshold_ > 0) {
                --threshold_;
                refresh();
            }
        } else if (is_char(event, "]")) {
            if (threshold_ + 1 < thresholds.size()) {
                ++threshold_;
                refresh();
            }
        } else if (is_char(event, "/")) {
            vim_.reset();
            prompt_active_ = true;
            prompt_text_ = filter_;
        } else if (is_char(event, "r")) {
            start_scan();
        } else if ((event == Event::Return || is_char(event, "l")) && !result_.files.empty()) {
            const auto& file = result_.files[cursor_];
            std::error_code error;
            const auto status = fs::symlink_status(file.path, error);
            if (error) {
                notice_ = tr("scan.open_failed");
            } else {
                return Transition::push(std::make_unique<FileDetailsScreen>(
                    screen_, file.path, status, file.allocated_bytes));
            }
        }
        return {};
    }

private:
    enum class Page { list, issues, confirm, report };

    static constexpr std::array<std::uint64_t, 8> thresholds = {
        16, 32, 64, 128, 256, 512, 1024, 4096,
    };
    static constexpr std::size_t max_results = 200;

    [[nodiscard]] std::uint64_t min_bytes() const {
        return thresholds[threshold_] * 1024ULL * 1024ULL;
    }

    [[nodiscard]] std::size_t row_count() const {
        switch (page_) {
        case Page::list:
            return result_.files.size();
        case Page::issues:
            return result_.issues.size();
        case Page::confirm:
            return pending_.size();
        case Page::report:
            return report_ ? report_->outcomes.size() : 0;
        }
        return 0;
    }

    static const char* delete_label(LargeFileTrashState state) {
        switch (state) {
        case LargeFileTrashState::moved:
            return "large.moved";
        case LargeFileTrashState::skipped:
            return "cleanup.skipped";
        case LargeFileTrashState::failed:
            return "cleanup.failed";
        }
        return "";
    }

    static std::vector<std::string> include_globs(const std::string& text) {
        if (text.empty()) {
            return {};
        }
        if (text.find('*') != std::string::npos || text.find('?') != std::string::npos) {
            return {text};
        }
        return {"*" + text + "*"};
    }

    [[nodiscard]] std::vector<std::string> index_exclude_globs() const {
        std::vector<std::string> globs;
        const auto database = index_.database();
        if (database.empty()) {
            return globs;
        }
        const auto relative = database.lexically_relative(root_);
        if (!relative.empty() && *relative.begin() != "..") {
            globs.push_back(relative.native() + "*");
        }
        return globs;
    }

    [[nodiscard]] LargeFileFilter current_filter() const {
        LargeFileFilter filter;
        filter.min_bytes = min_bytes();
        filter.max_results = max_results;
        filter.include_globs = include_globs(filter_);
        filter.exclude_globs = index_exclude_globs();
        return filter;
    }

    [[nodiscard]] bool load_index() {
        auto loaded = index_.load(root_, current_filter());
        if (!loaded) {
            return false;
        }
        result_ = std::move(*loaded);
        cursor_ = 0;
        selected_.clear();
        page_ = Page::list;
        notice_.clear();
        return true;
    }

    void finish_job() {
        try {
            result_ = job_.take();
        } catch (const std::exception& error) {
            result_ = {};
            notice_ = error.what();
        }
        if (!result_.cancelled) {
            const auto stored_files = result_.files.size();
            std::error_code error;
            if (!index_.save(root_, result_, error)) {
                notice_ = tr("large.index_save_failed");
            } else {
                result_.from_index = true;
                result_.indexed_at = static_cast<std::int64_t>(std::time(nullptr));
                result_.indexed_files = stored_files;
            }
        }
        result_ = preen::filter_large_files(result_, current_filter());
        selected_.clear();
        page_ = Page::list;
        cursor_ = 0;
    }

    void start_scan() {
        result_ = {};
        cursor_ = 0;
        selected_.clear();
        pending_.clear();
        report_.reset();
        page_ = Page::list;
        notice_.clear();
        job_.start(root_, preen::large_file_index_floor, 0, {}, index_exclude_globs());
    }

    void refresh() {
        if (!load_index()) {
            start_scan();
        }
    }

    static void erase_last_utf8(std::string& text) {
        if (text.empty()) {
            return;
        }
        std::size_t position = text.size() - 1;
        while (position > 0 && (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80) {
            --position;
        }
        text.erase(position);
    }

    ftxui::ScreenInteractive& screen_;
    fs::path root_;
    LargeFileJob job_;
    LargeFileIndex& index_ = preen::shared_large_file_index();
    LargeFileResult result_;
    std::size_t cursor_ = 0;
    std::size_t threshold_ = 2;
    std::string filter_;
    std::string notice_;
    Page page_ = Page::list;
    std::set<std::size_t> selected_;
    std::vector<std::size_t> pending_;
    std::optional<LargeFileTrashResult> report_;
    bool started_ = false;
    bool prompt_active_ = false;
    std::string prompt_text_;
    PreviewCache preview_cache_;
    VimState vim_;
};

class CacheCleanupScreen final : public Screen {
public:
    CacheCleanupScreen(ftxui::ScreenInteractive& screen, fs::path cache_home, fs::path focus,
                       bool select_focus, CacheBase base = CacheBase::cache)
        : screen_(screen), cache_home_(std::move(cache_home)),
          plan_(preview_user_cache(cache_home_, default_cleanup_rules(), base)),
          selected_(plan_.candidates().size()) {
        const auto& candidates = plan_.candidates();
        if (!focus.empty()) {
            for (std::size_t i = 0; i < candidates.size(); ++i) {
                const auto relative = candidates[i].relative_path.lexically_relative(focus);
                if (!relative.empty() && *relative.begin() != "..") {
                    folder_ = select_focus || relative == "." ? focus.parent_path() : focus;
                    if (select_focus) {
                        change_selection(i, true);
                    }
                }
            }
            if (folder_.empty()) {
                folder_ = ".";
            }
        }
        entries_ = preen::ui::rows_in(candidates, folder_);
        rebuild_visible();
        for (std::size_t i = 0; i < visible_.size(); ++i) {
            if (entries_[visible_[i]].name == focus.filename()) {
                current_ = i;
                break;
            }
        }
    }

    [[nodiscard]] bool can_open_help() const override { return !filter_active_; }

    [[nodiscard]] std::string header_title() const {
        auto display_root = cache_home_;
        if (folder_ != "." && page_ == Page::preview) {
            display_root /= folder_;
        }
        return trf("cleanup.title", display_root.native());
    }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 7) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(header_title()));
        std::optional<FileDetail> selected_detail;
        std::string selected_rule;
        if (page_ == Page::preview && current_ < visible_.size()) {
            const auto& row = entries_[visible_[current_]];
            auto detail = read_file_detail((cache_home_ / folder_ / row.name).lexically_normal(),
                                           row.bytes);
            detail.directory = detail.directory || row.folder || row.directory;
            selected_detail = std::move(detail);
            std::set<std::string> labels;
            for (const auto index : row.members) {
                labels.insert(plan_.candidates()[index].rule_label);
            }
            for (const auto& label : labels) {
                if (!selected_rule.empty()) {
                    selected_rule += ", ";
                }
                selected_rule += label;
            }
        }
        if (page_ == Page::report) {
            const auto removed = std::count_if(report_->begin(), report_->end(), [](const auto& result) {
                return result.state == CleanupState::removed;
            });
            lines.push_back(footer_line(trf("cleanup.result", removed, report_->size()),
                                        ftxui::Color::GreenLight));
        } else {
            std::string summary = trf("cleanup.selected", selected_count_,
                                      plan_.candidates().size(),
                                      preen::format_bytes(estimated_));
            if (page_ == Page::preview) {
                if (!filter_.empty()) {
                    summary += "  ·  " + trf("list.filtered", filter_);
                }
                summary += "  ·  " + sort_label(sort_);
            }
            lines.push_back(footer_hint(std::move(summary)));
            if (page_ == Page::preview && visible_.empty() && !filter_.empty()) {
                lines.push_back(footer_notice(tr("list.no_matches")));
            } else if (page_ == Page::preview && !detail_pane_fits(width) &&
                       selected_detail.has_value()) {
                std::string line = detail_summary(*selected_detail, selected_rule);
                if (!plan_.issues().empty()) {
                    line += "  ·  " + trf("cleanup.read_errors", plan_.issues().size());
                }
                lines.push_back(footer_hint(elide_text(line, std::max(1, width - 1))));
            } else {
                lines.push_back(footer_line(trf("cleanup.read_errors", plan_.issues().size()),
                                            plan_.issues().empty() ? ftxui::Color::GrayDark :
                                                                     ftxui::Color::Yellow));
            }
        }

        const auto capacity = page_capacity(height, page_ == Page::preview ? 5 : 4);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        const auto rows = row_count();
        const int text_width = page_ == Page::preview && detail_pane_fits(width)
                                   ? std::max(4, width - detail_pane_width - 16)
                                   : 0;
        std::vector<Element> row_elements;
        for (std::size_t i = first; i < rows && i - first < visible; ++i) {
            if (page_ == Page::report) {
                const auto& entry = (*report_)[i];
                std::string line = std::string(preen::ui::cleanup_outcome_label(entry.state)) + "  " +
                                   entry.relative_path.native();
                if (entry.error) {
                    line += "  (" + entry.error.message() + ")";
                }
                const auto color = entry.state == CleanupState::removed ? ftxui::Color::GreenLight :
                                   entry.state == CleanupState::skipped ? ftxui::Color::YellowLight :
                                                                          ftxui::Color::RedLight;
                row_elements.push_back(text_row(std::move(line), i == current_, color));
            } else if (page_ == Page::issues) {
                std::string line = plan_.issues()[i].path.native() + "  (" +
                                   plan_.issues()[i].error.message() + ")";
                row_elements.push_back(text_row(std::move(line), i == current_,
                                                ftxui::Color::RedLight));
            } else if (page_ == Page::confirm) {
                const auto& entry = plan_.candidates()[confirmed_[i]];
                std::string name = entry.relative_path.native() + "  [" + entry.rule_label + "]";
                row_elements.push_back(list_row("", preen::ui::size_column(entry.estimated_bytes),
                                                std::move(name), i == current_,
                                                ftxui::Color::White));
            } else {
                const auto& entry = entries_[visible_[i]];
                const auto count = static_cast<std::size_t>(
                    std::ranges::count_if(entry.members, [this](auto index) { return selected_[index]; }));
                const std::string marker = count == entry.members.size() ? "[x] " :
                                           count == 0 ? "[ ] " : "[-] ";
                const auto marker_color = count == entry.members.size() ? ftxui::Color::Green :
                                          count == 0 ? ftxui::Color::GrayDark :
                                                       ftxui::Color::Yellow;
                std::string name = entry.name.native();
                if (entry.folder) {
                    name += "/  (" + trf("common.item_count", entry.members.size()) + ")";
                } else if (entry.directory) {
                    name += "/";
                }
                const auto text_color = entry.folder || entry.directory ? ftxui::Color::Yellow :
                                                                          ftxui::Color::White;
                row_elements.push_back(list_row(marker, preen::ui::size_column(entry.bytes),
                                                std::move(name), i == current_, text_color,
                                                marker_color, text_width));
            }
        }

        const bool detail_visible = page_ == Page::preview && detail_pane_fits(width) &&
                                    height >= 14 && selected_detail.has_value();
        auto list = flex_rows(std::move(row_elements));
        if (detail_visible) {
            lines.push_back(ftxui::hbox({std::move(list) | ftxui::flex,
                                         detail_pane(detail_fields(*selected_detail, selected_rule),
                                                     std::nullopt, capacity)}));
        } else {
            lines.push_back(std::move(list));
        }
        if (page_ == Page::confirm) {
            lines.push_back(action_bar(tr("cleanup.confirm"), width));
        } else if (page_ == Page::preview) {
            lines.push_back(footer_line(tr("vim.cleanup.keys")));
            lines.push_back(filter_active_ ? filter_bar("/", filter_text_) :
                                             footer_line(tr("vim.cleanup.confirm_keys")));
        } else if (page_ == Page::issues) {
            lines.push_back(footer_line(tr("vim.cleanup.issue_keys")));
        } else {
            lines.push_back(footer_line(tr("vim.common.move_back")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (filter_active_ && event == Event::Escape) {
            filter_ = filter_before_;
            filter_text_.clear();
            filter_active_ = false;
            current_ = 0;
            rebuild_visible();
            return {};
        }
        if (handle_text_prompt(
                event, filter_active_, filter_text_,
                [this](std::string value) {
                    filter_ = std::move(value);
                    current_ = 0;
                    rebuild_visible();
                },
                [this](const std::string& value) {
                    filter_ = value;
                    current_ = 0;
                    rebuild_visible();
                })) {
            return {};
        }
        const auto size = view_size(screen_);
        const int height = size.height;
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(row_count()),
                             page_capacity(height, page_ == Page::preview ? 5 : 4), motion);
            }
            return {};
        }
        if (is_char(event, "q")) {
            return Transition::pop(report_.has_value());
        }
        if (event == Event::Escape) {
            if (page_ == Page::preview && !filter_.empty()) {
                filter_.clear();
                filter_text_.clear();
                current_ = 0;
                rebuild_visible();
                return {};
            }
            if (page_ == Page::confirm) {
                current_ = preview_cursor_;
                page_ = Page::preview;
                return {};
            }
            return Transition::pop(report_.has_value());
        }
        if (page_ == Page::confirm) {
            if (is_char(event, "y") && height >= 7) {
                report_ = clean_user_cache(plan_, confirmed_);
                current_ = 0;
                page_ = Page::report;
            }
            return {};
        }
        if (is_char(event, "e") && page_ != Page::report) {
            if (page_ == Page::preview) {
                preview_cursor_ = current_;
                page_ = Page::issues;
                current_ = 0;
            } else {
                current_ = preview_cursor_;
                page_ = Page::preview;
            }
            return {};
        }
        if (page_ != Page::preview) {
            return {};
        }
        if (is_char(event, "/")) {
            vim_.reset();
            filter_before_ = filter_;
            filter_text_ = filter_;
            filter_active_ = true;
        } else if (is_char(event, "s")) {
            sort_ = sort_ == ListSort::size ? ListSort::name : ListSort::size;
            current_ = 0;
            rebuild_visible();
        } else if (is_char(event, "n") && !filter_.empty() && row_count() != 0) {
            current_ = (current_ + 1) % row_count();
        } else if (is_char(event, "N") && !filter_.empty() && row_count() != 0) {
            current_ = (current_ + row_count() - 1) % row_count();
        } else if (is_char(event, " ") && !visible_.empty()) {
            const auto& members = entries_[visible_[current_]].members;
            const bool mark = !std::ranges::all_of(members, [this](auto index) { return selected_[index]; });
            for (const auto index : members) {
                change_selection(index, mark);
            }
        } else if (is_char(event, "a")) {
            const bool mark = !std::ranges::all_of(visible_, [this](auto index) {
                return std::ranges::all_of(entries_[index].members, [this](auto member) {
                    return selected_[member];
                });
            });
            for (const auto index : visible_) {
                for (const auto member : entries_[index].members) {
                    change_selection(member, mark);
                }
            }
        } else if ((is_char(event, "l") || event == Event::Return) && !visible_.empty() &&
                   entries_[visible_[current_]].folder) {
            folder_ = (folder_ / entries_[visible_[current_]].name).lexically_normal();
            entries_ = preen::ui::rows_in(plan_.candidates(), folder_);
            filter_.clear();
            filter_text_.clear();
            filter_active_ = false;
            current_ = 0;
            rebuild_visible();
        } else if (is_char(event, "h") && folder_ != ".") {
            folder_ = folder_.parent_path();
            if (folder_.empty()) {
                folder_ = ".";
            }
            entries_ = preen::ui::rows_in(plan_.candidates(), folder_);
            filter_.clear();
            filter_text_.clear();
            filter_active_ = false;
            current_ = 0;
            rebuild_visible();
        } else if (is_char(event, "d") && selected_count_ != 0 && height >= 7) {
            confirmed_.clear();
            for (std::size_t index = 0; index < selected_.size(); ++index) {
                if (selected_[index]) {
                    confirmed_.push_back(index);
                }
            }
            preview_cursor_ = current_;
            current_ = 0;
            page_ = Page::confirm;
        }
        return {};
    }

private:
    enum class Page { preview, issues, confirm, report };

    [[nodiscard]] std::size_t row_count() const {
        switch (page_) {
        case Page::preview:
            return visible_.size();
        case Page::issues:
            return plan_.issues().size();
        case Page::confirm:
            return confirmed_.size();
        case Page::report:
            return report_ ? report_->size() : 0;
        }
        return 0;
    }

    void rebuild_visible() {
        visible_.clear();
        for (std::size_t index = 0; index < entries_.size(); ++index) {
            if (matches_filter(entries_[index].name.native(), filter_)) {
                visible_.push_back(index);
            }
        }
        if (sort_ == ListSort::size) {
            std::stable_sort(visible_.begin(), visible_.end(), [this](auto left, auto right) {
                return entries_[left].bytes > entries_[right].bytes;
            });
        }
        if (current_ >= visible_.size()) {
            current_ = visible_.empty() ? 0 : visible_.size() - 1;
        }
    }

    void change_selection(std::size_t index, bool marked) {
        if (marked == selected_[index]) {
            return;
        }
        selected_[index] = marked;
        if (marked) {
            ++selected_count_;
            estimated_ += plan_.candidates()[index].estimated_bytes;
        } else {
            --selected_count_;
            estimated_ -= plan_.candidates()[index].estimated_bytes;
        }
    }

    ftxui::ScreenInteractive& screen_;
    fs::path cache_home_;
    FileCleanupPlan plan_;
    std::vector<bool> selected_;
    std::size_t selected_count_ = 0;
    std::uint64_t estimated_ = 0;
    std::optional<CleanupReport> report_;
    std::size_t current_ = 0;
    std::size_t preview_cursor_ = 0;
    fs::path folder_ = ".";
    std::vector<std::size_t> confirmed_;
    std::vector<preen::ui::CandidateRow> entries_;
    std::vector<std::size_t> visible_;
    std::string filter_;
    std::string filter_before_;
    bool filter_active_ = false;
    std::string filter_text_;
    ListSort sort_ = ListSort::name;
    Page page_ = Page::preview;
    VimState vim_;
};

class PacmanCleanupScreen final : public Screen {
public:
    explicit PacmanCleanupScreen(ftxui::ScreenInteractive& screen)
        : screen_(screen), keep_(configured_pacman_keep()),
          catalog_(manager_.preview_cache(PackageCachePolicy{keep_, {}}, runner_)),
          groups_(preen::ui::package_groups(catalog_)) {
        rebuild_visible();
    }

    [[nodiscard]] bool can_open_help() const override { return !filter_active_; }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 7) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(trf("pacman.title", keep_)));
        if (page_ == Page::report) {
            lines.push_back(footer_line(trf("pacman.result", report_->missing_after,
                                            confirmed_.candidates.size()),
                                        ftxui::Color::GreenLight));
            lines.push_back(footer_line(report_->error.empty() ? tr("pacman.exited") : report_->error,
                                        report_->error.empty() ? ftxui::Color::GrayLight :
                                                                 ftxui::Color::RedLight));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("common.back")));
            return ftxui::vbox(std::move(lines));
        }
        if (!catalog_.error.empty()) {
            lines.push_back(footer_notice(catalog_.error));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("common.back")));
            return ftxui::vbox(std::move(lines));
        }

        const auto rows = row_count();
        std::uint64_t estimate = 0;
        if (page_ == Page::confirmation) {
            for (const auto& candidate : confirmed_.candidates) {
                estimate += candidate.estimated_bytes;
            }
            lines.push_back(footer_hint(trf("pacman.confirm_summary",
                                            confirmed_.policy.packages.size(), rows,
                                            preen::format_bytes(estimate))));
            lines.push_back(notice_.empty() ?
                            footer_hint(keep_ == 0 ? tr("pacman.keep_zero") : tr("pacman.recompute")) :
                            footer_notice(notice_));
        } else if (page_ == Page::archives) {
            const std::string group_name = groups_.empty() ? std::string{} :
                                                                 groups_[focused_group_].name;
            lines.push_back(footer_hint(trf("pacman.archives", group_name, rows)));
            lines.push_back(footer_line(tr("pacman.package_policy"), ftxui::Color::Cyan));
        } else {
            for (const auto& group : groups_) {
                if (selected_.contains(group.name)) {
                    estimate += group.estimated_bytes;
                }
            }
            std::string summary = trf("pacman.selection", selected_.size(), groups_.size(),
                                      preen::format_bytes(estimate));
            if (!filter_.empty()) {
                summary += "  ·  " + trf("list.filtered", filter_);
            }
            summary += "  ·  " + sort_label(sort_);
            lines.push_back(footer_hint(std::move(summary)));
            lines.push_back(notice_.empty() ?
                            footer_hint(visible_groups_.empty() && !filter_.empty() ? tr("list.no_matches") :
                                        groups_.empty() ? tr("pacman.empty") : tr("pacman.scope")) :
                            footer_notice(notice_));
        }

        const auto capacity = page_capacity(height, page_ == Page::packages ? 5 : 4);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        std::vector<Element> row_elements;
        for (std::size_t i = first; i < rows && i - first < visible; ++i) {
            if (page_ == Page::packages) {
                const auto& group = groups_[visible_groups_[i]];
                const bool marked = selected_.contains(group.name);
                std::string name = group.name + "  (" +
                                   trf("common.item_count", group.archives.size()) + ")";
                row_elements.push_back(list_row(marked ? "[x] " : "[ ] ",
                                                preen::ui::size_column(group.estimated_bytes),
                                                std::move(name), i == current_,
                                                ftxui::Color::YellowLight,
                                                marked ? ftxui::Color::Green :
                                                         ftxui::Color::GrayDark));
            } else {
                const auto& candidate = page_ == Page::archives ?
                    catalog_.candidates[groups_[focused_group_].archives[i]] : confirmed_.candidates[i];
                row_elements.push_back(list_row("", preen::ui::size_column(candidate.estimated_bytes),
                                                candidate.path.native(), i == current_,
                                                ftxui::Color::White));
            }
        }

        lines.push_back(flex_rows(std::move(row_elements)));
        if (page_ == Page::confirmation) {
            if (confirmed_.candidates.empty()) {
                lines.push_back(footer_line(tr("pacman.no_candidates"), ftxui::Color::Yellow));
            } else {
                lines.push_back(action_bar(tr("pacman.confirm"), width));
            }
        } else if (page_ == Page::archives) {
            lines.push_back(footer_line(tr("vim.pacman.archive_keys")));
        } else {
            lines.push_back(footer_line(tr("vim.pacman.keys")));
            lines.push_back(filter_active_ ? filter_bar("/", filter_text_) :
                                             footer_line(tr("vim.pacman.confirm_keys")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (filter_active_ && event == Event::Escape) {
            filter_ = filter_before_;
            filter_text_.clear();
            filter_active_ = false;
            current_ = 0;
            rebuild_visible();
            return {};
        }
        if (handle_text_prompt(
                event, filter_active_, filter_text_,
                [this](std::string value) {
                    filter_ = std::move(value);
                    current_ = 0;
                    rebuild_visible();
                },
                [this](const std::string& value) {
                    filter_ = value;
                    current_ = 0;
                    rebuild_visible();
                })) {
            return {};
        }
        const auto size = view_size(screen_);
        const int height = size.height;
        if (is_char(event, "q")) {
            return Transition::pop(executed_);
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                const int reserved = page_ == Page::packages ? 5 : 4;
                apply_motion(current_, static_cast<int>(row_count()),
                             page_capacity(height, reserved), motion);
            }
            return {};
        }
        if (event == Event::Escape || is_char(event, "h")) {
            if (page_ == Page::packages && !filter_.empty() && event == Event::Escape) {
                filter_.clear();
                filter_text_.clear();
                current_ = 0;
                rebuild_visible();
                return {};
            }
            if (page_ == Page::confirmation || page_ == Page::archives) {
                page_ = Page::packages;
                current_ = 0;
                for (std::size_t index = 0; index < visible_groups_.size(); ++index) {
                    if (visible_groups_[index] == focused_group_) {
                        current_ = index;
                        break;
                    }
                }
                notice_.clear();
            } else if (event == Event::Escape) {
                return Transition::pop(executed_);
            }
            return {};
        }
        if (page_ == Page::confirmation) {
            if (is_char(event, "y") && height >= 7 && !confirmed_.candidates.empty()) {
                auto result = manager_.clean_cache(confirmed_, terminal_runner());
                if (result.state == PacmanCleanupState::changed) {
                    confirmed_ = std::move(result.refreshed);
                    current_ = 0;
                    notice_ = tr("pacman.changed");
                } else {
                    report_ = std::move(result);
                    page_ = Page::report;
                    current_ = 0;
                }
            }
            return {};
        }
        if (page_ != Page::packages || !catalog_.error.empty()) {
            return {};
        }
        if (is_char(event, "/")) {
            vim_.reset();
            filter_before_ = filter_;
            filter_text_ = filter_;
            filter_active_ = true;
        } else if (is_char(event, "s")) {
            sort_ = sort_ == ListSort::size ? ListSort::name : ListSort::size;
            current_ = 0;
            rebuild_visible();
        } else if (is_char(event, "n") && !filter_.empty() && row_count() != 0) {
            current_ = (current_ + 1) % row_count();
        } else if (is_char(event, "N") && !filter_.empty() && row_count() != 0) {
            current_ = (current_ + row_count() - 1) % row_count();
        } else if (is_char(event, " ") && !visible_groups_.empty()) {
            const auto& name = groups_[visible_groups_[current_]].name;
            if (!selected_.erase(name)) {
                selected_.insert(name);
            }
        } else if (is_char(event, "a")) {
            const bool all = std::ranges::all_of(visible_groups_, [this](auto index) {
                return selected_.contains(groups_[index].name);
            });
            if (all) {
                selected_.clear();
            } else {
                for (const auto index : visible_groups_) {
                    selected_.insert(groups_[index].name);
                }
            }
        } else if ((is_char(event, "l") || event == Event::Return) && !visible_groups_.empty()) {
            focused_group_ = visible_groups_[current_];
            current_ = 0;
            page_ = Page::archives;
        } else if (is_char(event, "[") && keep_ > 0) {
            --keep_;
            refresh_catalog();
        } else if (is_char(event, "]") && keep_ < std::numeric_limits<unsigned>::max()) {
            ++keep_;
            refresh_catalog();
        } else if (is_char(event, "d") && height >= 7) {
            if (selected_.empty()) {
                notice_ = tr("pacman.select_first");
                return {};
            }
            PacmanPolicy policy{keep_, {selected_.begin(), selected_.end()}};
            auto preview = manager_.preview_cache(std::move(policy), runner_);
            if (!preview.error.empty()) {
                notice_ = std::move(preview.error);
            } else {
                confirmed_ = std::move(preview);
                focused_group_ = visible_groups_.empty() ? 0 : visible_groups_[current_];
                current_ = 0;
                page_ = Page::confirmation;
                notice_.clear();
            }
        }
        return {};
    }

private:
    enum class Page { packages, archives, confirmation, report };

    [[nodiscard]] std::size_t row_count() const {
        switch (page_) {
        case Page::packages:
            return visible_groups_.size();
        case Page::archives:
            return groups_.empty() ? 0 : groups_[focused_group_].archives.size();
        case Page::confirmation:
            return confirmed_.candidates.size();
        case Page::report:
            return 0;
        }
        return 0;
    }

    void rebuild_visible() {
        visible_groups_.clear();
        for (std::size_t index = 0; index < groups_.size(); ++index) {
            if (matches_filter(groups_[index].name, filter_)) {
                visible_groups_.push_back(index);
            }
        }
        if (sort_ == ListSort::size) {
            std::stable_sort(visible_groups_.begin(), visible_groups_.end(), [this](auto left, auto right) {
                return groups_[left].estimated_bytes > groups_[right].estimated_bytes;
            });
        }
        if (current_ >= visible_groups_.size()) {
            current_ = visible_groups_.empty() ? 0 : visible_groups_.size() - 1;
        }
    }

    void refresh_catalog() {
        catalog_ = manager_.preview_cache(PackageCachePolicy{keep_, {}}, runner_);
        groups_ = preen::ui::package_groups(catalog_);
        std::erase_if(selected_, [this](const auto& name) {
            return std::ranges::none_of(groups_, [&](const auto& group) { return group.name == name; });
        });
        current_ = 0;
        notice_.clear();
        rebuild_visible();
    }

    CommandOutput run_command(std::span<const std::string> arguments, bool interactive) {
        if (!interactive) {
            return runner_(arguments, false);
        }
        executed_ = true;
        CommandOutput result{};
        auto restored = screen_.WithRestoredIO([&] {
            std::fputs(tr("pacman.running").c_str(), stderr);
            std::fputc('\n', stderr);
            std::fflush(stderr);
            result = runner_(arguments, true);
            if (result.status != 0) {
                std::fputs(tr("pacman.return_after_failure").c_str(), stderr);
                std::fputc('\n', stderr);
                std::fflush(stderr);
                int key;
                do {
                    key = std::getchar();
                } while (key != '\n' && key != EOF);
            }
        });
        restored();
        return result;
    }

    [[nodiscard]] PacmanRunner terminal_runner() {
        return [this](std::span<const std::string> arguments, bool interactive) {
            return run_command(arguments, interactive);
        };
    }

    ftxui::ScreenInteractive& screen_;
    const PackageManager& manager_ = package_manager(PackageBackend::pacman);
    PackageCommandRunner runner_ = manager_.runner();
    unsigned keep_;
    PacmanPlan catalog_;
    std::vector<preen::ui::PackageGroup> groups_;
    std::vector<std::size_t> visible_groups_;
    std::string filter_;
    std::string filter_before_;
    bool filter_active_ = false;
    std::string filter_text_;
    ListSort sort_ = ListSort::name;
    std::set<std::string> selected_;
    PacmanPlan confirmed_;
    std::size_t current_ = 0;
    std::size_t focused_group_ = 0;
    bool executed_ = false;
    std::string notice_;
    std::optional<PacmanCleanupReport> report_;
    Page page_ = Page::packages;
    VimState vim_;
};

class AptCacheScreen final : public Screen {
public:
    explicit AptCacheScreen(ftxui::ScreenInteractive& screen)
        : screen_(screen), plan_(manager_.preview_cache({}, runner_)) {}

    Element Render() override {
        const auto size = view_size(screen_);
        if (size.height < 7) {
            return footer_notice(tr("common.window_back"));
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(tr("apt.cache_title")));
        lines.push_back(footer_line(trf("apt.cache_summary", plan_.candidates.size(), format_bytes(plan_.estimated_bytes()))));
        lines.push_back(footer_line(tr("apt.cache_scope")));
        if (plan_.partial_unreadable) {
            lines.push_back(footer_hint(tr("apt.cache_partial")));
        }
        const auto& message = plan_.error.empty() ? notice_ : plan_.error;
        if (!message.empty()) {
            lines.push_back(footer_hint(message));
        }

        const auto visible = page_capacity(size.height, static_cast<int>(lines.size()) + 1);
        for (int offset = 0; offset < visible && first_ + offset < plan_.candidates.size(); ++offset) {
            lines.push_back(footer_line(plan_.candidates[first_ + offset].path.native()));
        }
        lines.push_back(footer_line(tr(can_clean() ? "apt.cache_confirm" : "common.back")));
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
            return Transition::pop(executed_);
        }
        if ((is_char(event, "j") || event == Event::ArrowDown) && first_ + 1 < plan_.candidates.size()) {
            ++first_;
        } else if ((is_char(event, "k") || event == Event::ArrowUp) && first_ > 0) {
            --first_;
        } else if (is_char(event, "y") && can_clean() && view_size(screen_).height >= 7) {
            const auto result = manager_.clean_cache(plan_, [&](auto args, bool interactive) {
                executed_ = true;
                CommandOutput output{};
                screen_.WithRestoredIO([&] { output = runner_(args, interactive); })();
                return output;
            });
            plan_ = result.refreshed;
            first_ = 0;
            finished_ = result.state != PackageCacheCleanupState::changed;
            notice_ = !result.error.empty() ? result.error :
                std::string(tr(finished_ ? "apt.cache_done" : "apt.cache_changed"));
        }
        return {};
    }

private:
    [[nodiscard]] bool can_clean() const {
        return !finished_ && plan_.error.empty() && (!plan_.candidates.empty() || plan_.partial_unreadable);
    }

    ftxui::ScreenInteractive& screen_;
    const PackageManager& manager_ = package_manager(PackageBackend::apt);
    PackageCommandRunner runner_ = manager_.runner();
    PackageCachePlan plan_;
    std::size_t first_ = 0;
    bool finished_ = false;
    bool executed_ = false;
    std::string notice_;
};

class InstalledSoftwareScreen final : public Screen {
public:
    explicit InstalledSoftwareScreen(ftxui::ScreenInteractive& screen)
        : screen_(screen), backend_(system_package_backend()), apt_(backend_ == PackageBackend::apt),
          job_(screen, package_manager(backend_)), runner_(package_manager(backend_).runner()) {}

    [[nodiscard]] bool can_open_help() const override { return !filter_active_; }

    void OnResume(bool) override {
        if (!started_) {
            started_ = true;
            start_scan();
            return;
        }
        if (job_.ready()) {
            finish_scan();
        }
    }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 7) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }

        std::vector<Element> lines;
        lines.push_back(header_bar(trf("installed.title", days())));
        if (job_.pending()) {
            lines.push_back(footer_hint(tr(apt_ ? "apt.loading" : "installed.loading")));
            if (job_.progress() != 0) {
                lines.push_back(footer_hint(trf("installed.progress", job_.progress())));
            }
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("vim.large.cancel_keys")));
            return ftxui::vbox(std::move(lines));
        }
        if (!scan_.error.empty()) {
            lines.push_back(footer_notice(scan_.error));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("common.back")));
            return ftxui::vbox(std::move(lines));
        }
        if (page_ == Page::report) {
            const bool completed = report_ && report_->state == PackageRemovalState::completed;
            lines.push_back(footer_line(
                trf("installed.result", report_ ? report_->removed : 0, plan_.packages.size()),
                completed ? ftxui::Color::GreenLight : ftxui::Color::YellowLight));
            lines.push_back(report_ && !report_->error.empty() ? footer_notice(report_->error) :
                                                                 footer_hint(tr(apt_ ? "apt.exited" : "installed.exited")));
            lines.push_back(footer_line(tr(apt_ ? "apt.result_note" : "installed.result_note"), ftxui::Color::GrayLight));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("installed.back")));
            return ftxui::vbox(std::move(lines));
        }

        const auto rows = row_count();
        if (page_ == Page::confirm) {
            lines.push_back(footer_hint(trf("installed.confirm_summary", plan_.packages.size(),
                                            preen::format_bytes(plan_.estimated_bytes))));
            lines.push_back(footer_line(tr("installed.confirm_warning"), ftxui::Color::YellowLight));
        } else {
            std::uint64_t estimate = 0;
            for (const auto& row : rows_) {
                if (selected_.contains(row.package.name)) {
                    estimate += row.package.installed_bytes;
                }
            }
            lines.push_back(footer_hint(trf("installed.summary", unused_count(), rows_.size(),
                                            preen::format_bytes(estimate))));
            std::string scope = trf("installed.threshold", days());
            if (!filter_.empty()) {
                scope += "  ·  " + trf("installed.filter", filter_);
            }
            lines.push_back(footer_line(std::move(scope), ftxui::Color::Cyan));
        }

        const auto capacity = page_capacity(height, page_ == Page::list ? 5 : 4);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        std::vector<Element> row_elements;
        for (std::size_t i = first; i < rows && i - first < visible; ++i) {
            if (page_ == Page::confirm) {
                const auto& package = plan_.packages[i];
                std::string text = package.name + "  " + package.version;
                row_elements.push_back(list_row("", preen::ui::size_column(package.installed_bytes),
                                                std::move(text), i == current_,
                                                ftxui::Color::White));
                continue;
            }
            const auto& row = rows_[visible_[i]];
            const bool marked = selected_.contains(row.package.name);
            const bool selectable = row.state == PackageDisuseState::unused;
            std::string usage = row.package.access_time_evidence
                                    ? trf("installed.last_used",
                                          preen::ui::time_column(static_cast<std::time_t>(
                                              row.package.last_used_at)))
                                    : std::string(tr("installed.unknown_used"));
            std::string text = usage + "  " + row.package.name;
            if (!selectable && row.state != PackageDisuseState::no_evidence) {
                text += "  [" + std::string(tr(package_disuse_state_key(row.state))) + "]";
            }
            const auto color = selectable ? ftxui::Color::YellowLight :
                               row.state == PackageDisuseState::no_evidence
                                   ? ftxui::Color::GrayLight
                                   : ftxui::Color::White;
            row_elements.push_back(list_row(
                marked ? "[x] " : selectable ? "[ ] " : "    ",
                preen::ui::size_column(row.package.installed_bytes), std::move(text),
                i == current_, color,
                marked ? ftxui::Color::Green : ftxui::Color::GrayDark));
        }

        lines.push_back(flex_rows(std::move(row_elements)));
        if (page_ == Page::confirm) {
            lines.push_back(action_bar(tr("installed.confirm_keys"), width));
        } else {
            if (!notice_.empty()) {
                lines.push_back(footer_notice(notice_));
            } else if (!scan_.access_time_tracking) {
                lines.push_back(footer_notice(tr("installed.no_evidence")));
            } else if (!scan_.issues.empty()) {
                lines.push_back(footer_notice(trf("installed.issues", scan_.issues.size())));
            } else if (rows == 0) {
                lines.push_back(footer_notice(tr("installed.empty")));
            } else {
                lines.push_back(footer_hint(" "));
            }
            lines.push_back(filter_active_ ? filter_bar("/", filter_text_) :
                                             footer_line(tr("installed.keys")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            if (job_.ready()) {
                finish_scan();
            }
            return {};
        }
        if (filter_active_ && event == Event::Escape) {
            filter_ = filter_before_;
            filter_text_.clear();
            filter_active_ = false;
            current_ = 0;
            rebuild_visible();
            return {};
        }
        if (handle_text_prompt(
                event, filter_active_, filter_text_,
                [this](std::string value) {
                    filter_ = std::move(value);
                    current_ = 0;
                    rebuild_visible();
                },
                [this](const std::string& value) {
                    filter_ = value;
                    current_ = 0;
                    rebuild_visible();
                })) {
            return {};
        }
        if (job_.pending()) {
            if (event == Event::Escape) {
                job_.request_stop();
            } else if (is_char(event, "q")) {
                return Transition::pop(executed_);
            }
            return {};
        }
        if (is_char(event, "q")) {
            return Transition::pop(executed_);
        }
        if (event == Event::Escape || is_char(event, "h")) {
            if (page_ == Page::list && !filter_.empty() && event == Event::Escape) {
                filter_.clear();
                filter_text_.clear();
                current_ = 0;
                rebuild_visible();
                return {};
            }
            if (page_ == Page::confirm) {
                page_ = Page::list;
                current_ = preview_cursor_;
            } else if (page_ == Page::report) {
                start_scan();
            } else {
                return Transition::pop(executed_);
            }
            return {};
        }

        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                const int reserved = page_ == Page::list ? 5 : 4;
                apply_motion(current_, static_cast<int>(row_count()),
                             page_capacity(view_size(screen_).height, reserved), motion);
            }
            return {};
        }
        if (page_ == Page::confirm) {
            if (is_char(event, "y")) {
                auto result = preen::remove_packages(plan_, terminal_runner());
                if (result.state == PackageRemovalState::changed) {
                    const auto detail = result.refreshed.error.empty()
                                            ? std::string(tr("installed.changed"))
                                            : result.refreshed.error;
                    start_scan();
                    notice_ = detail;
                } else {
                    report_ = std::move(result);
                    page_ = Page::report;
                    current_ = 0;
                }
            }
            return {};
        }
        if (page_ == Page::report) {
            return {};
        }

        if (is_char(event, " ")) {
            if (visible_.empty()) {
                return {};
            }
            const auto& row = rows_[visible_[current_]];
            if (row.state != PackageDisuseState::unused) {
                notice_ = trf("installed.select_blocked", row.package.name,
                              tr(package_disuse_state_key(row.state)));
            } else if (!selected_.erase(row.package.name)) {
                selected_.insert(row.package.name);
                notice_.clear();
            }
        } else if (is_char(event, "a")) {
            const bool all = std::ranges::all_of(rows_, [this](const auto& row) {
                return row.state != PackageDisuseState::unused ||
                       selected_.contains(row.package.name);
            });
            selected_.clear();
            if (!all) {
                for (const auto& row : rows_) {
                    if (row.state == PackageDisuseState::unused) {
                        selected_.insert(row.package.name);
                    }
                }
            }
            notice_.clear();
        } else if (is_char(event, "d")) {
            if (selected_.empty()) {
                notice_ = tr("installed.select_first");
                return {};
            }
            std::vector<std::string> names(selected_.begin(), selected_.end());
            auto plan = preview_package_removal(scan_, names, days());
            if (!plan.error.empty()) {
                notice_ = std::move(plan.error);
            } else {
                plan_ = std::move(plan);
                preview_cursor_ = current_;
                current_ = 0;
                page_ = Page::confirm;
                notice_.clear();
            }
        } else if (is_char(event, "[")) {
            if (threshold_ > 0) {
                --threshold_;
                refresh_classification();
            }
        } else if (is_char(event, "]")) {
            if (threshold_ + 1 < thresholds.size()) {
                ++threshold_;
                refresh_classification();
            }
        } else if (is_char(event, "/")) {
            vim_.reset();
            filter_before_ = filter_;
            filter_active_ = true;
            filter_text_ = filter_;
        } else if (is_char(event, "r")) {
            start_scan();
        }
        return {};
    }

private:
    enum class Page { list, confirm, report };

    static constexpr std::array<unsigned, 4> thresholds{90, 180, 365, 730};

    [[nodiscard]] unsigned days() const { return thresholds[threshold_]; }

    [[nodiscard]] std::size_t row_count() const {
        if (page_ == Page::confirm) {
            return plan_.packages.size();
        }
        return page_ == Page::list ? visible_.size() : 0;
    }

    [[nodiscard]] std::size_t unused_count() const {
        return static_cast<std::size_t>(std::ranges::count_if(rows_, [](const auto& row) {
            return row.state == PackageDisuseState::unused;
        }));
    }

    void start_scan() {
        scan_ = {};
        rows_.clear();
        visible_.clear();
        selected_.clear();
        plan_ = {};
        report_.reset();
        notice_.clear();
        current_ = 0;
        page_ = Page::list;
        job_.start();
    }

    void finish_scan() {
        try {
            scan_ = job_.take();
        } catch (const std::exception& error) {
            scan_ = {};
            notice_ = error.what();
        }
        refresh_classification();
    }

    void refresh_classification() {
        rows_ = classify_installed_software(scan_, days());
        rebuild_visible();
    }

    void rebuild_visible() {
        visible_.clear();
        for (std::size_t index = 0; index < rows_.size(); ++index) {
            if (matches_filter(rows_[index].package.name, filter_)) {
                visible_.push_back(index);
            }
        }
        std::erase_if(selected_, [this](const std::string& name) {
            return std::ranges::none_of(rows_, [&](const auto& row) {
                return row.package.name == name && row.state == PackageDisuseState::unused;
            });
        });
        if (current_ >= visible_.size()) {
            current_ = visible_.empty() ? 0 : visible_.size() - 1;
        }
    }

    CommandOutput run_command(std::span<const std::string> arguments, bool interactive) {
        if (!interactive) {
            return runner_(arguments, false);
        }
        executed_ = true;
        CommandOutput result{};
        auto restored = screen_.WithRestoredIO([&] {
            std::fputs(tr(apt_ ? "apt.running" : "installed.running").c_str(), stderr);
            std::fputc('\n', stderr);
            std::fflush(stderr);
            result = runner_(arguments, true);
            if (result.status != 0) {
                std::fputs(tr("installed.return_after_failure").c_str(), stderr);
                std::fputc('\n', stderr);
                std::fflush(stderr);
                int key;
                do {
                    key = std::getchar();
                } while (key != '\n' && key != EOF);
            }
        });
        restored();
        return result;
    }

    [[nodiscard]] PacmanRunner terminal_runner() {
        return [this](std::span<const std::string> arguments, bool interactive) {
            return run_command(arguments, interactive);
        };
    }

    ftxui::ScreenInteractive& screen_;
    PackageBackend backend_;
    bool apt_;
    InstalledSoftwareJob job_;
    PacmanRunner runner_;
    InstalledSoftwareScan scan_;
    std::vector<PackageDisuse> rows_;
    std::vector<std::size_t> visible_;
    std::set<std::string> selected_;
    PackageRemovalPlan plan_;
    std::optional<PackageRemovalReport> report_;
    std::size_t current_ = 0;
    std::size_t preview_cursor_ = 0;
    std::size_t threshold_ = 1;
    std::string filter_;
    std::string filter_before_;
    bool filter_active_ = false;
    std::string filter_text_;
    std::string notice_;
    Page page_ = Page::list;
    bool executed_ = false;
    bool started_ = false;
    VimState vim_;
};

class TrashScreen final : public Screen {
public:
    TrashScreen(ftxui::ScreenInteractive& screen, fs::path root)
        : screen_(screen), root_(std::move(root)), plan_(preview_trash(root_)),
          visible_(preen::ui::filtered(plan_, {})) {}

    [[nodiscard]] bool can_open_help() const override { return !prompt_active_; }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (prompt_active_) {
            return ftxui::vbox({
                header_bar(header_title()),
                footer_hint(tr(prompt_kind_ == PromptKind::search ? "trash.search_prompt" :
                                                                   "trash.age_prompt")),
                ftxui::text(prompt_text_ + "▏") | ftxui::bold | fg(ftxui::Color::White),
                ftxui::filler(),
                footer_line(tr("vim.prompt.keys")),
            });
        }
        if (height < 8 || width < 20) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }

        std::vector<Element> lines;
        lines.push_back(header_bar(header_title()));
        if (page_ == Page::details) {
            const auto& item = plan_.items()[detail_];
            lines.push_back(footer_line(trf("file.name", item.name.native()),
                                        ftxui::Color::GrayLight));
            lines.push_back(footer_line(trf("trash.original", item.original.native()),
                                        ftxui::Color::GrayLight));
            lines.push_back(footer_line(trf("trash.deleted_at", item.deletion_date.empty()
                                                ? tr("trash.unknown_date") : item.deletion_date),
                                        ftxui::Color::Cyan));
            lines.push_back(footer_line(trf("trash.allocated",
                                            preen::format_bytes(item.allocated_bytes)),
                                        ftxui::Color::Cyan));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("common.back_h")));
            return ftxui::vbox(std::move(lines));
        }

        if (page_ == Page::list) {
            lines.push_back(footer_hint(trf("trash.summary", visible_.size(), selected_.size(),
                                            plan_.issues().size())));
            lines.push_back(!notice_.empty() ? footer_notice(notice_) :
                            footer_hint(query_.empty() ? tr("trash.order") :
                                                        trf("trash.filtered", query_)));
        } else if (page_ == Page::confirm) {
            std::uint64_t total = 0;
            for (const auto index : pending_) {
                total += plan_.items()[index].allocated_bytes;
            }
            lines.push_back(footer_hint(action_ == TrashAction::erase
                                        ? trf("trash.erase_summary", pending_.size(),
                                              preen::format_bytes(total))
                                        : trf("trash.restore_summary", pending_.size())));
            if (age_) {
                lines.push_back(footer_line(trf("trash.age_scope", *age_), ftxui::Color::Cyan));
            } else {
                lines.push_back(blank_line());
            }
        } else if (page_ == Page::issues) {
            lines.push_back(footer_hint(tr("trash.issues")));
            lines.push_back(blank_line());
        } else {
            lines.push_back(footer_hint(tr("trash.results")));
            lines.push_back(blank_line());
        }

        const auto capacity = page_capacity(height, 5);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && cursor_ >= visible ? cursor_ + 1 - visible : 0;
        const auto rows = row_count();
        std::vector<Element> row_elements;
        for (std::size_t row = first; row < rows && row - first < visible; ++row) {
            if (page_ == Page::list || page_ == Page::confirm) {
                const auto index = page_ == Page::list ? visible_[row] : pending_[row];
                const auto& item = plan_.items()[index];
                const bool marked = page_ == Page::list && selected_.contains(index);
                std::string text = (item.deletion_date.empty() ? tr("trash.unknown_date") :
                                                                 item.deletion_date) +
                                   "  " + item.original.native();
                row_elements.push_back(list_row(page_ == Page::list ? (marked ? "[x] " : "[ ] ") : "",
                                                preen::ui::size_column(item.allocated_bytes),
                                                std::move(text), row == cursor_,
                                                ftxui::Color::White,
                                                marked ? ftxui::Color::Green :
                                                         ftxui::Color::GrayDark));
            } else if (page_ == Page::issues) {
                const auto& issue = plan_.issues()[row];
                std::string line = issue.path.native() + "  (" + issue.error.message() + ")";
                row_elements.push_back(text_row(std::move(line), row == cursor_,
                                                ftxui::Color::RedLight));
            } else {
                const auto& result = report_[row];
                std::string line = (result.error ? (result.changed ? tr("trash.partial") :
                                                                   tr("cleanup.failed"))
                                                 : action_ == TrashAction::erase ? tr("cleanup.removed") :
                                                                                   tr("trash.restored")) +
                                   "  " + result.name.native();
                if (result.error) {
                    line += "  (" + result.error.message() + ")";
                }
                if (!result.retained_path.empty()) {
                    line += "  " + trf("trash.retained", result.retained_path.native());
                }
                const auto color = result.error ?
                    (result.changed ? ftxui::Color::YellowLight : ftxui::Color::RedLight) :
                    ftxui::Color::GreenLight;
                row_elements.push_back(text_row(std::move(line), row == cursor_, color));
            }
        }

        lines.push_back(flex_rows(std::move(row_elements)));
        if (page_ == Page::list) {
            lines.push_back(footer_line(tr("vim.trash.list_keys")));
            lines.push_back(footer_line(tr("vim.trash.action_keys")));
        } else if (page_ == Page::confirm) {
            lines.push_back(action_bar(action_ == TrashAction::erase ? tr("trash.confirm_erase") :
                                                                       tr("trash.confirm_restore"),
                                       width));
        } else {
            lines.push_back(footer_line(tr("common.back_h")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (prompt_active_) {
            if (event == Event::Escape) {
                prompt_active_ = false;
                prompt_text_.clear();
            } else if (event == Event::Return) {
                submit_prompt();
            } else if (event == Event::Backspace) {
                erase_last_utf8(prompt_text_);
            } else if (event.is_character() && prompt_text_.size() < 240) {
                prompt_text_ += event.character();
            }
            return {};
        }
        if (is_char(event, "q") || ((is_char(event, "h") || event == Event::Escape) &&
                                    page_ == Page::list)) {
            return Transition::pop(true);
        }
        if (is_char(event, "h") || event == Event::Escape) {
            if (page_ != Page::list) {
                if (page_ == Page::report) {
                    plan_ = preview_trash(root_);
                    visible_ = preen::ui::filtered(plan_, query_);
                    selected_.clear();
                }
                page_ = Page::list;
                cursor_ = 0;
                notice_.clear();
                age_.reset();
            }
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(cursor_, static_cast<int>(row_count()), page_capacity(height, 5), motion);
            }
            return {};
        }
        if (page_ == Page::confirm) {
            if (is_char(event, "y") && height >= 8 && width >= 20) {
                report_ = apply_trash(plan_, action_, pending_);
                page_ = Page::report;
                cursor_ = 0;
            }
            return {};
        }
        if (page_ != Page::list || height < 8 || width < 20) {
            return {};
        }
        if (is_char(event, "/") || is_char(event, "D")) {
            vim_.reset();
            prompt_active_ = true;
            prompt_kind_ = is_char(event, "/") ? PromptKind::search : PromptKind::age;
            prompt_text_.clear();
        } else if (is_char(event, "e")) {
            page_ = Page::issues;
            cursor_ = 0;
        } else if (is_char(event, "E")) {
            age_.reset();
            open_confirmation(preen::ui::filtered(plan_, {}), TrashAction::erase);
        } else if (is_char(event, "r") || is_char(event, "d")) {
            age_.reset();
            open_confirmation({selected_.begin(), selected_.end()},
                              is_char(event, "r") ? TrashAction::restore : TrashAction::erase);
        } else if (is_char(event, "a")) {
            const auto all = std::ranges::all_of(visible_, [this](auto index) {
                return selected_.contains(index);
            });
            selected_.clear();
            if (!all) {
                selected_.insert(visible_.begin(), visible_.end());
            }
        } else if (is_char(event, " ") && !visible_.empty()) {
            const auto index = visible_[cursor_];
            if (!selected_.erase(index)) {
                selected_.insert(index);
            }
        } else if ((event == Event::Return || is_char(event, "l")) && !visible_.empty()) {
            detail_ = visible_[cursor_];
            page_ = Page::details;
        }
        return {};
    }

private:
    enum class Page { list, details, issues, confirm, report };
    enum class PromptKind { search, age };

    [[nodiscard]] std::size_t row_count() const {
        switch (page_) {
        case Page::list:
            return visible_.size();
        case Page::confirm:
            return pending_.size();
        case Page::issues:
            return plan_.issues().size();
        case Page::report:
            return report_.size();
        case Page::details:
            return 0;
        }
        return 0;
    }

    void open_confirmation(std::vector<std::size_t> selection, TrashAction operation) {
        if (selection.empty()) {
            notice_ = tr("trash.no_selection");
            return;
        }
        pending_ = std::move(selection);
        action_ = operation;
        page_ = Page::confirm;
        cursor_ = 0;
    }

    void submit_prompt() {
        const auto kind = prompt_kind_;
        const auto value = prompt_text_;
        prompt_active_ = false;
        prompt_text_.clear();
        if (kind == PromptKind::search) {
            query_ = value;
            visible_ = preen::ui::filtered(plan_, query_);
            selected_.clear();
            cursor_ = 0;
            notice_.clear();
            return;
        }
        unsigned days = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), days);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
            notice_ = tr("trash.invalid_days");
            return;
        }
        age_ = days;
        open_confirmation(trash_older_than(plan_, days), TrashAction::erase);
    }

    static void erase_last_utf8(std::string& text) {
        if (text.empty()) {
            return;
        }
        std::size_t position = text.size() - 1;
        while (position > 0 && (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80) {
            --position;
        }
        text.erase(position);
    }

    [[nodiscard]] std::string header_title() const {
        return std::string(tr("trash.title")) + "  " + root_.native();
    }

    ftxui::ScreenInteractive& screen_;
    fs::path root_;
    TrashPlan plan_;
    std::vector<std::size_t> visible_;
    std::set<std::size_t> selected_;
    std::vector<std::size_t> pending_;
    std::vector<TrashOutcome> report_;
    std::string query_;
    std::string notice_;
    Page page_ = Page::list;
    TrashAction action_ = TrashAction::erase;
    std::optional<unsigned> age_;
    std::size_t cursor_ = 0;
    std::size_t detail_ = 0;
    VimState vim_;
    bool prompt_active_ = false;
    PromptKind prompt_kind_ = PromptKind::search;
    std::string prompt_text_;
};

class TrashPickerScreen final : public Screen {
public:
    TrashPickerScreen(ftxui::ScreenInteractive& screen, std::vector<TrashRoot> roots)
        : screen_(screen), roots_(std::move(roots)) {}

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        if (height <= 0) {
            return ftxui::text("");
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(tr("trash.locations_title")));
        if (height < 6) {
            lines.push_back(footer_notice(tr("common.window_back")));
            return ftxui::vbox(std::move(lines));
        }
        lines.push_back(footer_hint(trf("trash.locations_summary", roots_.size())));
        const auto capacity = page_capacity(height, 4);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && cursor_ >= visible ? cursor_ + 1 - visible : 0;
        std::vector<Element> rows;
        for (std::size_t index = first; index < roots_.size() && index - first < visible; ++index) {
            const auto& root = roots_[index];
            std::string text = root.home ? std::string(tr("trash.location_home")) :
                                           trf("trash.location_volume", root.mount.native());
            text += "  ";
            text += root.root.native();
            rows.push_back(list_row("● ", "", std::move(text), index == cursor_,
                                    root.home ? ftxui::Color::Green : ftxui::Color::White,
                                    ftxui::Color::GrayDark));
        }
        lines.push_back(flex_rows(std::move(rows)));
        lines.push_back(footer_line(tr("vim.trash.locations_keys")));
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(cursor_, static_cast<int>(roots_.size()),
                             page_capacity(view_size(screen_).height, 4), motion);
            }
            return {};
        }
        if (event == Event::Return || is_char(event, "l")) {
            if (!roots_.empty()) {
                return Transition::push(std::make_unique<TrashScreen>(screen_, roots_[cursor_].root));
            }
            return {};
        }
        if (is_char(event, "q") || is_char(event, "h") || event == Event::Escape ||
            event == Event::Backspace) {
            return Transition::pop();
        }
        return {};
    }

private:
    ftxui::ScreenInteractive& screen_;
    std::vector<TrashRoot> roots_;
    std::size_t cursor_ = 0;
    VimState vim_;
};

class JournalCleanupScreen final : public Screen {
public:
    JournalCleanupScreen(ftxui::ScreenInteractive& screen, fs::path journal_root,
                         JournalRunner runner = run_journal_command)
        : screen_(screen), journal_root_(std::move(journal_root)), runner_(std::move(runner)),
          plan_(preview_journal(journal_root_, {days()}, runner_)) {}

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 10) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }

        std::vector<Element> lines;
        lines.push_back(header_bar(trf("journal.title", days())));
        if (page_ == Page::report) {
            if (report_->state == JournalCleanupState::failed) {
                lines.push_back(footer_notice(trf("journal.error", report_->error)));
            } else {
                const auto freed = report_->before_bytes > report_->after_bytes ?
                                       report_->before_bytes - report_->after_bytes : 0;
                lines.push_back(footer_line(
                    trf("journal.result", preen::format_bytes(report_->before_bytes),
                        preen::format_bytes(report_->after_bytes), preen::format_bytes(freed)),
                    ftxui::Color::GreenLight));
                if (report_->state == JournalCleanupState::nothing_to_do) {
                    lines.push_back(footer_line(tr("journal.nothing"), ftxui::Color::Yellow));
                }
                lines.push_back(!report_->error.empty() ?
                    footer_notice(trf("journal.error", report_->error)) :
                    footer_hint(tr("journal.exited")));
            }
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("common.back")));
            return ftxui::vbox(std::move(lines));
        }
        if (!plan_.error.empty()) {
            lines.push_back(footer_notice(plan_.error));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("common.back")));
            return ftxui::vbox(std::move(lines));
        }

        lines.push_back(footer_hint(trf("journal.usage", preen::format_bytes(plan_.usage_bytes),
                                        preen::format_bytes(plan_.estimated_bytes))));
        lines.push_back(footer_line(trf("journal.policy", days()), ftxui::Color::Cyan));
        if (page_ == Page::confirmation) {
            lines.push_back(footer_line(
                trf("journal.confirm_summary", plan_.files.size(),
                    preen::format_bytes(plan_.estimated_bytes), days()),
                ftxui::Color::Yellow));
            lines.push_back(footer_line(tr("journal.auth"), ftxui::Color::Yellow));
        } else {
            lines.push_back(footer_hint(tr("journal.scope")));
            lines.push_back(plan_.files.empty() ?
                footer_line(trf("journal.none_older", days()), ftxui::Color::Yellow) :
                footer_hint(trf("journal.files", plan_.files.size(), days(),
                                preen::format_bytes(plan_.estimated_bytes))));
        }
        lines.push_back(footer_line(tr("journal.columns"), ftxui::Color::Cyan));

        const int reserved = page_ == Page::confirmation ? 7 : 8;
        const auto capacity = page_capacity(height, reserved);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        std::vector<Element> rows;
        for (std::size_t index = first;
             index < plan_.files.size() && index - first < visible; ++index) {
            const auto& file = plan_.files[index];
            rows.push_back(list_row(preen::ui::time_column(file.modified_at) + "  ",
                                    preen::ui::size_column(file.bytes),
                                    file.path.filename().native(), index == current_,
                                    ftxui::Color::White));
        }
        lines.push_back(flex_rows(std::move(rows)));
        if (page_ == Page::confirmation) {
            lines.push_back(action_bar(tr("journal.confirm_keys"), width));
        } else {
            lines.push_back(!notice_.empty() ? footer_notice(notice_) :
                                              footer_hint(tr("journal.keys")));
            lines.push_back(footer_line(tr("journal.back")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (is_char(event, "q")) {
            return Transition::pop(executed_);
        }
        if (event == Event::Escape || is_char(event, "h")) {
            if (page_ == Page::confirmation) {
                page_ = Page::policy;
                notice_.clear();
            } else {
                return Transition::pop(executed_);
            }
            return {};
        }
        if (page_ == Page::confirmation) {
            if (is_char(event, "y") && !plan_.files.empty()) {
                report_ = clean_journal(plan_, terminal_runner());
                page_ = Page::report;
                executed_ = true;
                notice_.clear();
                return {};
            }
            auto motion = vim_.feed(event);
            if (motion.handled && motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(plan_.files.size()),
                             page_capacity(view_size(screen_).height, 7), motion);
            }
            return {};
        }
        if (page_ == Page::report || !plan_.error.empty()) {
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(plan_.files.size()),
                             page_capacity(view_size(screen_).height, 8), motion);
            }
            return {};
        }
        if (is_char(event, "[")) {
            change_retention(-1);
        } else if (is_char(event, "]")) {
            change_retention(1);
        } else if (is_char(event, "d")) {
            if (plan_.files.empty()) {
                notice_ = tr("journal.nothing");
            } else {
                page_ = Page::confirmation;
                current_ = 0;
                notice_.clear();
            }
        }
        return {};
    }

private:
    enum class Page { policy, confirmation, report };

    static constexpr std::array<unsigned, 9> kRetentionDays{1, 3, 7, 14, 30, 60, 90, 180, 365};

    [[nodiscard]] unsigned days() const { return kRetentionDays[retention_index_]; }

    [[nodiscard]] std::size_t retention_index(unsigned days) const {
        std::size_t best = 0;
        for (std::size_t index = 0; index < kRetentionDays.size(); ++index) {
            if (kRetentionDays[index] <= days) {
                best = index;
            }
        }
        return best;
    }

    void change_retention(int delta) {
        const auto target = delta < 0 ?
            (retention_index_ == 0 ? retention_index_ : retention_index_ - 1) :
            std::min(retention_index_ + 1, kRetentionDays.size() - 1);
        if (target == retention_index_) {
            return;
        }
        retention_index_ = target;
        plan_ = preview_journal(journal_root_, {days()}, runner_);
        current_ = 0;
        page_ = Page::policy;
        notice_.clear();
    }

    JournalRunner terminal_runner() {
        return [this](std::span<const std::string> arguments, bool interactive) {
            if (!interactive) {
                return runner_(arguments, false);
            }
            executed_ = true;
            CommandOutput result{};
            auto restored = screen_.WithRestoredIO([&] {
                result = runner_(arguments, true);
                if (result.status != 0) {
                    std::fputs(tr("journal.return_after_failure").c_str(), stderr);
                    std::fputc('\n', stderr);
                    std::fflush(stderr);
                    int key;
                    do {
                        key = std::getchar();
                    } while (key != '\n' && key != EOF);
                }
            });
            restored();
            return result;
        };
    }

    ftxui::ScreenInteractive& screen_;
    fs::path journal_root_;
    JournalRunner runner_;
    // Declared before plan_: its initializer calls days().
    std::size_t retention_index_ = 4;
    JournalPlan plan_;
    std::optional<JournalCleanupReport> report_;
    std::size_t current_ = 0;
    Page page_ = Page::policy;
    bool executed_ = false;
    std::string notice_;
    VimState vim_;
};


class LogCleanupScreen final : public Screen {
public:
    LogCleanupScreen(ftxui::ScreenInteractive& screen, fs::path focus = {},
                     LogRunner runner = run_log_command, fs::path config_folder = {})
        : screen_(screen), focus_(std::move(focus)), runner_(std::move(runner)),
          config_folder_(std::move(config_folder)), plan_(preview_logs({days(), config_folder_})) {
        if (focus_.empty()) {
            return;
        }
        const auto canonical_focus = canonical_path(focus_);
        for (std::size_t index = 0; index < plan_.files.size(); ++index) {
            if (canonical_path(plan_.files[index].path) == canonical_focus) {
                current_ = index;
                break;
            }
        }
    }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 10) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }

        std::vector<Element> lines;
        lines.push_back(header_bar(plan_.adjustable_retention ? trf("log.title", days()) :
                                   trf("log.folder_title", config_folder_.native())));
        if (page_ == Page::report) {
            if (report_->state == LogCleanupState::failed && report_->removed_bytes == 0) {
                lines.push_back(footer_notice(trf("log.error", report_->error)));
            } else {
                lines.push_back(footer_line(
                    trf("log.result", preen::format_bytes(report_->before_bytes),
                        preen::format_bytes(report_->after_bytes),
                        preen::format_bytes(report_->removed_bytes)),
                    ftxui::Color::GreenLight));
                if (report_->state == LogCleanupState::nothing_to_do) {
                    lines.push_back(footer_line(tr("log.nothing"), ftxui::Color::Yellow));
                }
                lines.push_back(!report_->error.empty() ?
                    footer_notice(trf("log.error", report_->error)) :
                    footer_hint(tr("log.exited")));
            }
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("common.back")));
            return ftxui::vbox(std::move(lines));
        }
        if (!plan_.error.empty()) {
            lines.push_back(footer_notice(plan_.error));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("common.back")));
            return ftxui::vbox(std::move(lines));
        }

        const auto cleanable = static_cast<std::size_t>(std::ranges::count_if(
            plan_.files, [](const auto& file) { return file.reclaimable_bytes != 0; }));
        const auto targets = cleanable + plan_.image_count();
        const auto scope = tr(plan_.clipse_images ? "log.clipboard_scope" : "log.scope");
        lines.push_back(footer_hint(trf("log.summary", plan_.files.size() + plan_.image_count(),
                                        preen::format_bytes(plan_.total_bytes),
                                        preen::format_bytes(plan_.estimated_bytes))));
        if (page_ == Page::confirmation) {
            const auto bytes = preen::format_bytes(plan_.estimated_bytes);
            const auto summary = plan_.image_count() != 0 ?
                trf("log.mixed_confirm", cleanable, plan_.image_count(), bytes) :
                trf("log.confirm_summary", cleanable, bytes);
            lines.push_back(footer_line(summary, ftxui::Color::Yellow));
            lines.push_back(footer_line(config_folder_.empty() ? tr("log.auth") : scope,
                                        ftxui::Color::Yellow));
        } else {
            lines.push_back(footer_hint(scope));
            lines.push_back(targets == 0 ?
                footer_line(tr(plan_.adjustable_retention ? "log.none_older" : "log.nothing"),
                            ftxui::Color::Yellow) :
                footer_hint(trf("log.files", targets,
                                preen::format_bytes(plan_.estimated_bytes))));
        }
        lines.push_back(footer_line(tr(plan_.clipse_images ? "log.folder_columns" : "log.columns"),
                                    ftxui::Color::Cyan));

        const int reserved = page_ == Page::confirmation ? 7 : 8;
        const auto capacity = page_capacity(height, reserved);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        std::vector<Element> rows;
        for (std::size_t index = first;
             index < ui::log_row_count(plan_) && index - first < visible; ++index) {
            auto row = ui::log_row(plan_, index);
            rows.push_back(text_row(std::move(row.text), index == current_,
                                    row.error ? ftxui::Color::RedLight : ftxui::Color::White));
        }
        lines.push_back(flex_rows(std::move(rows)));
        if (page_ == Page::confirmation) {
            lines.push_back(action_bar(tr("log.confirm_keys"), width));
        } else {
            lines.push_back(!notice_.empty() ? footer_notice(notice_) :
                footer_hint(tr(plan_.adjustable_retention ? "log.keys" : "log.fixed_keys")));
            lines.push_back(footer_line(tr("log.back")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (is_char(event, "q")) {
            return Transition::pop(executed_);
        }
        if (event == Event::Escape || is_char(event, "h")) {
            if (page_ == Page::confirmation) {
                page_ = Page::policy;
                notice_.clear();
            } else {
                return Transition::pop(executed_);
            }
            return {};
        }
        if (page_ == Page::confirmation) {
            if (is_char(event, "y") && cleanable_count() != 0) {
                report_ = clean_logs(plan_, terminal_runner());
                executed_ = true;
                page_ = Page::report;
                notice_.clear();
                return {};
            }
            auto motion = vim_.feed(event);
            if (motion.handled && motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(ui::log_row_count(plan_)),
                             page_capacity(view_size(screen_).height, 7), motion);
            }
            return {};
        }
        if (page_ == Page::report || !plan_.error.empty()) {
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(ui::log_row_count(plan_)),
                             page_capacity(view_size(screen_).height, 8), motion);
            }
            return {};
        }
        if (is_char(event, "[")) {
            change_retention(-1);
        } else if (is_char(event, "]")) {
            change_retention(1);
        } else if (is_char(event, "d")) {
            if (cleanable_count() == 0) {
                notice_ = tr(plan_.adjustable_retention ? "log.none_older" : "log.nothing");
            } else {
                page_ = Page::confirmation;
                current_ = 0;
                notice_.clear();
            }
        }
        return {};
    }

private:
    enum class Page { policy, confirmation, report };

    static constexpr std::array<unsigned, 9> kRetentionDays{1, 3, 7, 14, 30, 60, 90, 180, 365};

    [[nodiscard]] unsigned days() const { return kRetentionDays[retention_index_]; }

    [[nodiscard]] std::size_t retention_index(unsigned days) const {
        std::size_t best = 0;
        for (std::size_t index = 0; index < kRetentionDays.size(); ++index) {
            if (kRetentionDays[index] <= days) {
                best = index;
            }
        }
        return best;
    }

    [[nodiscard]] std::size_t cleanable_count() const {
        return plan_.image_count() + static_cast<std::size_t>(std::ranges::count_if(
            plan_.files, [](const auto& file) { return file.reclaimable_bytes != 0; }));
    }

    static fs::path canonical_path(const fs::path& path) {
        std::error_code error;
        auto canonical = fs::weakly_canonical(path, error);
        return error ? path : canonical;
    }

    void change_retention(int delta) {
        if (!plan_.adjustable_retention) {
            return;
        }
        const auto index = retention_index(days());
        const auto target = delta < 0 ?
            (index == 0 ? index : index - 1) :
            std::min(index + 1, kRetentionDays.size() - 1);
        if (target == index) {
            return;
        }
        retention_index_ = target;
        plan_ = preview_logs({days(), config_folder_});
        current_ = 0;
        page_ = Page::policy;
        notice_.clear();
    }

    LogRunner terminal_runner() {
        return [this](std::span<const std::string> arguments, bool interactive) {
            if (!interactive) {
                return runner_(arguments, false);
            }
            CommandOutput result{};
            auto restored = screen_.WithRestoredIO([&] {
                result = runner_(arguments, true);
                if (result.status != 0) {
                    std::fputs(tr("log.return_after_failure").c_str(), stderr);
                    std::fputc('\n', stderr);
                    std::fflush(stderr);
                    int key;
                    do {
                        key = std::getchar();
                    } while (key != '\n' && key != EOF);
                }
            });
            restored();
            return result;
        };
    }

    ftxui::ScreenInteractive& screen_;
    fs::path focus_;
    LogRunner runner_;
    fs::path config_folder_;
    // Declared before plan_: its initializer calls days().
    std::size_t retention_index_ = 4;
    LogPlan plan_;
    std::optional<LogCleanupReport> report_;
    std::size_t current_ = 0;
    Page page_ = Page::policy;
    bool executed_ = false;
    std::string notice_;
    VimState vim_;
};

class SystemLogCleanupScreen final : public Screen {
public:
    SystemLogCleanupScreen(ftxui::ScreenInteractive& screen, fs::path journal_root,
                           fs::path focus = {})
        : screen_(screen), journal_root_(std::move(journal_root)),
          focus_(std::move(focus)) {
        std::error_code error;
        if (!focus_.empty() && fs::is_regular_file(focus_, error)) {
            current_ = 1;
        }
    }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 8) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(tr("logs.menu_title")));
        lines.push_back(footer_hint(tr("logs.menu_scope")));
        const std::array<std::pair<std::string, std::string>, 2> entries{{
            {tr("logs.menu_journal"), tr("logs.menu_journal_hint")},
            {tr("logs.menu_files"), tr("logs.menu_files_hint")},
        }};
        std::vector<Element> rows;
        for (std::size_t index = 0; index < entries.size(); ++index) {
            rows.push_back(list_row("", "", entries[index].first + "  ·  " + entries[index].second,
                                    index == current_));
        }
        lines.push_back(flex_rows(std::move(rows)));
        lines.push_back(footer_line(tr("logs.menu_keys")));
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(current_, 2, page_capacity(view_size(screen_).height, 4), motion);
            }
            return {};
        }
        if (event == Event::Return || is_char(event, "l")) {
            if (current_ == 0) {
                return Transition::push(std::make_unique<JournalCleanupScreen>(
                    screen_, journal_root_));
            }
            return Transition::push(std::make_unique<LogCleanupScreen>(screen_, focus_));
        }
        if (is_char(event, "q") || is_char(event, "h") || event == Event::Escape ||
            event == Event::Backspace) {
            return Transition::pop();
        }
        return {};
    }

private:
    ftxui::ScreenInteractive& screen_;
    fs::path journal_root_;
    fs::path focus_;
    std::size_t current_ = 0;
    VimState vim_;
};

class BrowseScreen final : public Screen {
public:
    BrowseScreen(ftxui::ScreenInteractive& screen, const std::vector<DiskSource>& sources,
                 std::size_t source, bool can_return_to_overview)
        : screen_(screen), sources_(sources), source_(source),
          can_return_to_overview_(can_return_to_overview), job_(screen) {
        root_ = sources_[source_].root;
    }

    [[nodiscard]] bool can_open_help() const override { return !filter_active_; }

    void OnResume(bool refresh) override {
        if (refresh || !started_) {
            started_ = true;
            start_scan(root_);
        }
    }

    [[nodiscard]] std::string header_title() const {
        return std::string(preen::ui::source_label(sources_[source_])) + "  " +
               root_.native();
    }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 7) {
            return ftxui::vbox({footer_notice(tr("common.window_quit"))});
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(header_title()));
        if (job_.pending()) {
            lines.push_back(footer_hint(trf("scan.visited", job_.visited())));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("vim.scan.cancel_keys")));
            return ftxui::vbox(std::move(lines));
        }

        const std::string_view status = result_.cancelled ? std::string_view(tr("scan.partial")) :
                                                            std::string_view{};
        std::string summary = trf("scan.summary", status,
                                  preen::format_bytes(result_.allocated_bytes),
                                  result_.issues.size());
        if (!filter_.empty()) {
            summary += "  ·  " + trf("list.filtered", filter_);
        }
        summary += "  ·  " + sort_label(sort_);
        lines.push_back(footer_hint(std::move(summary)));
        lines.push_back(footer_line(issues_visible_ ? tr("scan.errors") : tr("scan.columns"),
                                    issues_visible_ ? ftxui::Color::RedLight :
                                                      ftxui::Color::Cyan));

        const auto capacity = page_capacity(height, 5);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && selection_ >= visible ? selection_ + 1 - visible : 0;
        const auto rows = row_count();
        const bool pane_fits = detail_pane_fits(width) && !issues_visible_ && rows != 0;
        const int text_width = pane_fits ? std::max(4, width - detail_pane_width - 16) : 0;
        std::vector<Element> row_elements;
        for (std::size_t index = first; index < rows && index - first < visible; ++index) {
            const auto source_index = visible_[index];
            if (issues_visible_) {
                const auto& issue = result_.issues[source_index];
                std::string line = issue.path.native() + "  (" + issue.error.message() + ")";
                row_elements.push_back(text_row(std::move(line), index == selection_,
                                                ftxui::Color::RedLight));
            } else {
                const auto& entry = result_.entries[source_index];
                const bool cleanable = !cleanup_path(entry.name).empty();
                std::error_code error;
                const bool directory = fs::is_directory(root_ / entry.name, error);
                row_elements.push_back(list_row(cleanable ? "[ ] " : "    ",
                                                preen::ui::size_column(entry.allocated_bytes),
                                                entry.name.native(), index == selection_,
                                                directory ? ftxui::Color::Yellow :
                                                            ftxui::Color::White,
                                                cleanable ? ftxui::Color::Green :
                                                            ftxui::Color::GrayDark,
                                                text_width));
            }
        }

        std::string hint;
        if (sources_[source_].category == DiskCategory::application_cache) {
            hint = tr(can_clean_config_logs() ? "scan.config_log_hint" : "scan.cache_hint");
        } else if (sources_[source_].category == DiskCategory::trash) {
            hint = tr("trash.open_hint");
        } else if (sources_[source_].category == DiskCategory::package_cache) {
            hint = tr(sources_[source_].package_backend == PackageBackend::apt
                          ? "apt.cache_hint" : "scan.pacman_hint");
        } else if (sources_[source_].category == DiskCategory::system_cache) {
            hint = tr("scan.system_cache_hint");
        } else if (sources_[source_].category == DiskCategory::system_logs) {
            hint = tr("log.open_hint");
        }
        std::optional<FileDetail> selected_detail;
        if (!issues_visible_ && rows != 0 && selection_ < rows) {
            const auto& entry = result_.entries[visible_[selection_]];
            selected_detail = read_file_detail(root_ / entry.name, entry.allocated_bytes);
        }
        const bool detail_visible = detail_pane_fits(width) && height >= 14 &&
                                    selected_detail.has_value();
        auto list = flex_rows(std::move(row_elements));
        if (detail_visible) {
            auto fields = detail_fields(*selected_detail);
            preview_cache_.ensure(*selected_detail, detail_preview_rows(fields, capacity));
            lines.push_back(ftxui::hbox({std::move(list) | ftxui::flex,
                                         detail_pane(std::move(fields), preview_cache_.preview,
                                                     capacity)}));
        } else {
            lines.push_back(std::move(list));
        }
        if (!notice_.empty()) {
            lines.push_back(footer_notice(notice_));
        } else if (rows == 0 && !filter_.empty()) {
            lines.push_back(footer_notice(tr("list.no_matches")));
        } else if (!detail_visible && selected_detail.has_value()) {
            lines.push_back(footer_hint(elide_text(detail_summary(*selected_detail),
                                                   std::max(1, width - 1))));
        } else {
            lines.push_back(footer_hint(hint.empty() ? std::string(" ") : hint));
        }
        lines.push_back(filter_active_ ? filter_bar("/", filter_text_) :
                                         footer_line(tr("vim.scan.keys")));
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            if (job_.ready()) {
                finish_scan();
            }
            return {};
        }
        if (filter_active_ && event == Event::Escape) {
            filter_ = filter_before_;
            filter_text_.clear();
            filter_active_ = false;
            selection_ = 0;
            rebuild_visible();
            return {};
        }
        if (handle_text_prompt(
                event, filter_active_, filter_text_,
                [this](std::string value) {
                    filter_ = std::move(value);
                    selection_ = 0;
                    rebuild_visible();
                },
                [this](const std::string& value) {
                    filter_ = value;
                    selection_ = 0;
                    rebuild_visible();
                })) {
            return {};
        }
        if (is_char(event, "q")) {
            return Transition::quit();
        }
        if (!filter_.empty() && event == Event::Escape) {
            filter_.clear();
            filter_text_.clear();
            selection_ = 0;
            rebuild_visible();
            return {};
        }
        if (job_.pending()) {
            if (event == Event::Escape) {
                job_.request_stop();
            }
            return {};
        }

        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(selection_, static_cast<int>(row_count()),
                             page_capacity(view_size(screen_).height, 5), motion);
            }
            return {};
        }
        if (event == Event::Tab) {
            if (!sources_.empty()) {
                source_ = (source_ + 1) % sources_.size();
                parents_.clear();
                start_scan(sources_[source_].root);
            }
        } else if (is_char(event, "/")) {
            vim_.reset();
            filter_before_ = filter_;
            filter_text_ = filter_;
            filter_active_ = true;
        } else if (is_char(event, "s")) {
            sort_ = sort_ == ListSort::size ? ListSort::name : ListSort::size;
            selection_ = 0;
            rebuild_visible();
        } else if (is_char(event, "n") && !filter_.empty() && row_count() != 0) {
            selection_ = (selection_ + 1) % row_count();
        } else if (is_char(event, "N") && !filter_.empty() && row_count() != 0) {
            selection_ = (selection_ + row_count() - 1) % row_count();
        } else if (is_char(event, "c")) {
            return open_cleanup(false);
        } else if (is_char(event, " ")) {
            return open_cleanup(true);
        } else if (is_char(event, "r")) {
            start_scan(root_);
        } else if (is_char(event, "e")) {
            issues_visible_ = !issues_visible_;
            selection_ = 0;
            notice_.clear();
            rebuild_visible();
        } else if (event == Event::Return || is_char(event, "l")) {
            return open_selected();
        } else if (event == Event::Backspace || is_char(event, "h")) {
            if (!parents_.empty()) {
                auto parent = std::move(parents_.back());
                parents_.pop_back();
                start_scan(std::move(parent));
            } else if (can_return_to_overview_) {
                return Transition::pop(false);
            }
        }
        return {};
    }

private:
    [[nodiscard]] std::size_t row_count() const { return visible_.size(); }

    void rebuild_visible() {
        visible_.clear();
        if (issues_visible_) {
            for (std::size_t index = 0; index < result_.issues.size(); ++index) {
                if (matches_filter(result_.issues[index].path.native(), filter_)) {
                    visible_.push_back(index);
                }
            }
        } else {
            for (std::size_t index = 0; index < result_.entries.size(); ++index) {
                if (matches_filter(result_.entries[index].name.native(), filter_)) {
                    visible_.push_back(index);
                }
            }
            if (sort_ == ListSort::size) {
                std::stable_sort(visible_.begin(), visible_.end(), [this](auto left, auto right) {
                    return result_.entries[left].allocated_bytes >
                           result_.entries[right].allocated_bytes;
                });
            } else {
                std::stable_sort(visible_.begin(), visible_.end(), [this](auto left, auto right) {
                    return preen::ui::folded(result_.entries[left].name.native()) <
                           preen::ui::folded(result_.entries[right].name.native());
                });
            }
        }
        if (selection_ >= visible_.size()) {
            selection_ = visible_.empty() ? 0 : visible_.size() - 1;
        }
    }

    void start_scan(fs::path root) {
        root_ = std::move(root);
        result_ = {};
        visible_.clear();
        filter_.clear();
        filter_text_.clear();
        filter_active_ = false;
        sort_ = ListSort::size;
        selection_ = 0;
        issues_visible_ = false;
        notice_.clear();
        job_.start(root_);
    }

    void finish_scan() {
        try {
            result_ = job_.take();
        } catch (const std::exception& error) {
            result_ = {};
            visible_.clear();
            notice_ = error.what();
            return;
        }
        rebuild_visible();
    }

    [[nodiscard]] fs::path cleanup_path(const fs::path& entry) const {
        if (sources_[source_].category != DiskCategory::application_cache) {
            return {};
        }
        const auto relative = (root_ / entry).lexically_relative(sources_[source_].root);
        return preen::user_cache_path_supported(relative, preen::default_cleanup_rules(),
                                                sources_[source_].cache_base) ?
                   relative :
                   fs::path{};
    }

    [[nodiscard]] bool can_clean_config_logs() const {
        const auto& source = sources_[source_];
        return source.category == DiskCategory::application_cache &&
               source.cache_base == CacheBase::config && has_config_log_rules(root_);
    }

    Transition open_cleanup(bool select_entry) {
        const auto& source = sources_[source_];
        if (source.category == DiskCategory::application_cache) {
            if (!select_entry && can_clean_config_logs()) {
                return Transition::push(std::make_unique<LogCleanupScreen>(
                    screen_, fs::path{}, run_log_command, root_));
            }
            fs::path focus;
            if (!issues_visible_ && !visible_.empty()) {
                focus = cleanup_path(result_.entries[visible_[selection_]].name);
            }
            if (focus.empty() && select_entry) {
                notice_ = tr("scan.select_checkbox");
                return {};
            }
            if (focus.empty()) {
                focus = cleanup_path({});
            }
            return Transition::push(std::make_unique<CacheCleanupScreen>(
                screen_, source.root, focus, select_entry, source.cache_base));
        }
        if (source.category == DiskCategory::trash && !select_entry) {
            const auto roots = discover_trash_roots();
            if (roots.size() > 1) {
                return Transition::push(std::make_unique<TrashPickerScreen>(screen_, roots));
            }
            return Transition::push(std::make_unique<TrashScreen>(
                screen_, roots.empty() ? source.root : roots.front().root));
        }
        if (source.category == DiskCategory::package_cache && !select_entry) {
            if (source.package_backend == PackageBackend::apt) {
                return Transition::push(std::make_unique<AptCacheScreen>(screen_));
            }
            return Transition::push(std::make_unique<PacmanCleanupScreen>(screen_));
        }
        if (source.category == DiskCategory::system_logs && !select_entry) {
            fs::path focus;
            if (!issues_visible_ && !visible_.empty()) {
                focus = root_ / result_.entries[visible_[selection_]].name;
            }
            return Transition::push(std::make_unique<SystemLogCleanupScreen>(
                screen_, source.root / "journal", std::move(focus)));
        }
        return {};
    }

    Transition open_selected() {
        if (issues_visible_ || visible_.empty()) {
            return {};
        }
        const auto& entry = result_.entries[visible_[selection_]];
        auto child = root_ / entry.name;
        std::error_code error;
        const auto status = fs::symlink_status(child, error);
        if (error) {
            notice_ = tr("scan.open_failed");
        } else if (!fs::is_directory(status)) {
            return Transition::push(std::make_unique<FileDetailsScreen>(
                screen_, child, status, entry.allocated_bytes));
        } else {
            parents_.push_back(root_);
            start_scan(std::move(child));
        }
        return {};
    }

    ftxui::ScreenInteractive& screen_;
    const std::vector<DiskSource>& sources_;
    std::size_t source_;
    bool can_return_to_overview_;
    bool started_ = false;
    fs::path root_;
    std::vector<fs::path> parents_;
    ScanResult result_;
    std::vector<std::size_t> visible_;
    std::size_t selection_ = 0;
    bool issues_visible_ = false;
    std::string filter_;
    std::string filter_before_;
    bool filter_active_ = false;
    std::string filter_text_;
    ListSort sort_ = ListSort::size;
    std::string notice_;
    ScanJob job_;
    PreviewCache preview_cache_;
    VimState vim_;
};

class AppFilesScreen final : public Screen {
public:
    AppFilesScreen(ftxui::ScreenInteractive& screen, preen::AppDataTarget target)
        : screen_(screen), target_(std::move(target)) {
        label_ = target_.label.empty() ?
                     std::string(tr(std::string("app.kind.") +
                                    std::string(preen::app_data_kind_id(target_.kind)))) :
                     target_.label;
    }

    ~AppFilesScreen() override { stop_scan(true); }

    void OnResume(bool) override {
        if (!started_) {
            start_scan();
        }
    }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(trf("app.files.title", target_.app_name + " · " + label_)));
        if (height < 7) {
            lines.push_back(footer_notice(tr("common.window_back")));
            return ftxui::vbox(std::move(lines));
        }
        if (loading_.load(std::memory_order_acquire)) {
            lines.push_back(footer_hint(tr("app.files.scanning")));
            lines.push_back(footer_hint(trf("app.files.progress",
                                            visited_.load(std::memory_order_relaxed))));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("app.files.report_keys")));
            return ftxui::vbox(std::move(lines));
        }
        if (files_.empty()) {
            lines.push_back(footer_notice(notice_.empty() ? tr("app.files.none") : notice_));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("app.files.keys")));
            return ftxui::vbox(std::move(lines));
        }
        if (page_ == Page::report) {
            render_report(lines);
        } else if (page_ == Page::confirm) {
            render_confirm(lines, height, width);
        } else {
            render_list(lines, height, width);
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (loading_.load(std::memory_order_acquire)) {
            if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
                return Transition::pop();
            }
            return {};
        }
        if (filter_active_ && event == Event::Escape) {
            filter_ = filter_before_;
            filter_text_.clear();
            filter_active_ = false;
            current_ = 0;
            rebuild_visible();
            return {};
        }
        if (handle_text_prompt(
                event, filter_active_, filter_text_,
                [this](std::string value) {
                    filter_ = std::move(value);
                    current_ = 0;
                    rebuild_visible();
                },
                [this](const std::string& value) {
                    filter_ = value;
                    current_ = 0;
                    rebuild_visible();
                })) {
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(row_count()),
                             page_capacity(view_size(screen_).height, reserved_rows()), motion);
            }
            return {};
        }

        if (page_ == Page::report) {
            if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
                const bool moved = std::ranges::any_of(report_.outcomes, [](const auto& outcome) {
                    return outcome.state == LargeFileTrashState::moved;
                });
                return Transition::pop(moved);
            }
            return {};
        }
        if (page_ == Page::confirm) {
            if (is_char(event, "y")) {
                execute();
            } else if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
                page_ = Page::list;
                current_ = confirm_cursor_;
            }
            return {};
        }

        if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
            return Transition::pop();
        }
        if (is_char(event, " ")) {
            toggle(current_);
        } else if (is_char(event, "a")) {
            notice_.clear();
            const bool mark = !std::ranges::all_of(visible_, [this](auto index) {
                return files_[index].protected_file || selected_[index];
            });
            for (const auto file : visible_) {
                if (!files_[file].protected_file) {
                    set_selected(file, mark);
                }
            }
        } else if (is_char(event, "d")) {
            confirm();
        } else if (is_char(event, "s")) {
            sort_ = sort_ == Sort::time_desc ? Sort::time_asc :
                    sort_ == Sort::time_asc ? Sort::size : sort_ == Sort::size ? Sort::name :
                                                                                 Sort::time_desc;
            rebuild_visible();
        } else if (is_char(event, "[")) {
            bucket_ = bucket_ == BucketFilter::all ? BucketFilter::week :
                      bucket_ == BucketFilter::week ? BucketFilter::month :
                      bucket_ == BucketFilter::month ? BucketFilter::half_year :
                      bucket_ == BucketFilter::half_year ? BucketFilter::older :
                                                          BucketFilter::all;
            current_ = 0;
            rebuild_visible();
        } else if (is_char(event, "]")) {
            bucket_ = bucket_ == BucketFilter::all ? BucketFilter::older :
                      bucket_ == BucketFilter::older ? BucketFilter::half_year :
                      bucket_ == BucketFilter::half_year ? BucketFilter::month :
                      bucket_ == BucketFilter::month ? BucketFilter::week :
                                                          BucketFilter::all;
            current_ = 0;
            rebuild_visible();
        } else if (is_char(event, "/")) {
            vim_.reset();
            filter_before_ = filter_;
            filter_text_ = filter_;
            filter_active_ = true;
        } else if (is_char(event, "r")) {
            start_scan();
        }
        return {};
    }

private:
    enum class Page { list, confirm, report };
    enum class Sort { time_desc, time_asc, size, name };
    enum class BucketFilter { all, week, month, half_year, older };

    [[nodiscard]] std::size_t row_count() const {
        switch (page_) {
        case Page::list:
            return visible_.size();
        case Page::confirm:
            return confirmed_.size();
        case Page::report:
            return report_.outcomes.size();
        }
        return 0;
    }

    [[nodiscard]] int reserved_rows() const {
        if (page_ == Page::confirm) {
            return 5;
        }
        if (page_ == Page::report) {
            return 4;
        }
        return target_.kind == preen::AppDataKind::chat_history ? 5 : 4;
    }

    static std::string bucket_label(preen::AppTimeBucket bucket, bool compact) {
        const auto prefix = compact ? "app.files.bucket.short." : "app.files.bucket.";
        return std::string(tr(std::string(prefix) +
                              std::string(preen::app_time_bucket_id(bucket))));
    }

    static std::string file_date(std::int64_t seconds) {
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

    [[nodiscard]] bool bucket_matches(const preen::AppFile& file) const {
        if (bucket_ == BucketFilter::all) {
            return true;
        }
        const auto bucket = preen::app_time_bucket(file.modified, now_);
        switch (bucket_) {
        case BucketFilter::all:
            return true;
        case BucketFilter::week:
            return bucket == preen::AppTimeBucket::within_7_days;
        case BucketFilter::month:
            return bucket == preen::AppTimeBucket::within_1_month;
        case BucketFilter::half_year:
            return bucket == preen::AppTimeBucket::within_6_months;
        case BucketFilter::older:
            return bucket == preen::AppTimeBucket::older;
        }
        return true;
    }

    [[nodiscard]] std::string bucket_filter_label() const {
        switch (bucket_) {
        case BucketFilter::all:
            return std::string(tr("app.files.bucket.all"));
        case BucketFilter::week:
            return bucket_label(preen::AppTimeBucket::within_7_days, false);
        case BucketFilter::month:
            return bucket_label(preen::AppTimeBucket::within_1_month, false);
        case BucketFilter::half_year:
            return bucket_label(preen::AppTimeBucket::within_6_months, false);
        case BucketFilter::older:
            return bucket_label(preen::AppTimeBucket::older, false);
        }
        return {};
    }

    [[nodiscard]] std::string sort_label() const {
        switch (sort_) {
        case Sort::time_desc:
            return std::string(tr("app.files.sort.time_desc"));
        case Sort::time_asc:
            return std::string(tr("app.files.sort.time_asc"));
        case Sort::size:
            return std::string(tr("app.files.sort.size"));
        case Sort::name:
            return std::string(tr("app.files.sort.name"));
        }
        return {};
    }

    void rebuild_visible() {
        visible_.clear();
        for (std::size_t index = 0; index < files_.size(); ++index) {
            if (bucket_matches(files_[index]) &&
                matches_filter(files_[index].path.native(), filter_)) {
                visible_.push_back(index);
            }
        }
        switch (sort_) {
        case Sort::time_desc:
            std::stable_sort(visible_.begin(), visible_.end(), [this](auto left, auto right) {
                return files_[left].modified > files_[right].modified;
            });
            break;
        case Sort::time_asc:
            std::stable_sort(visible_.begin(), visible_.end(), [this](auto left, auto right) {
                return files_[left].modified < files_[right].modified;
            });
            break;
        case Sort::size:
            std::stable_sort(visible_.begin(), visible_.end(), [this](auto left, auto right) {
                return files_[left].allocated_bytes > files_[right].allocated_bytes;
            });
            break;
        case Sort::name:
            std::stable_sort(visible_.begin(), visible_.end(), [this](auto left, auto right) {
                return files_[left].path.native() < files_[right].path.native();
            });
            break;
        }
        if (current_ >= visible_.size()) {
            current_ = visible_.empty() ? 0 : visible_.size() - 1;
        }
    }

    void render_list(std::vector<Element>& lines, int height, int width) {
        if (target_.kind == preen::AppDataKind::chat_history) {
            lines.push_back(footer_notice(tr("app.files.encrypted")));
        }
        std::string summary = trf("app.files.summary", files_.size(), visible_.size(),
                                  selected_count_, preen::format_bytes(selected_bytes_));
        summary += "  ·  " + bucket_filter_label() + "  ·  " + sort_label();
        if (!filter_.empty()) {
            summary += "  ·  " + trf("app.files.filter", filter_);
        }
        if (!notice_.empty()) {
            summary = notice_;
        }
        lines.push_back(notice_.empty() ? footer_hint(std::move(summary)) :
                                          footer_notice(notice_));
        const auto capacity = page_capacity(height, reserved_rows());
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        const int text_width = std::max(4, width - 40);
        std::vector<Element> rows;
        for (std::size_t i = first; i < visible_.size() && i - first < visible; ++i) {
            const auto& file = files_[visible_[i]];
            const std::string marker = file.protected_file ? "[!] " :
                                       selected_[visible_[i]] ? "[x] " : "[ ] ";
            const auto marker_color = file.protected_file ? ftxui::Color::Red :
                                      selected_[visible_[i]] ? ftxui::Color::Green :
                                                               ftxui::Color::GrayDark;
            const auto bucket = preen::app_time_bucket(file.modified, now_);
            const auto color = bucket == preen::AppTimeBucket::within_7_days ?
                                   ftxui::Color::Green :
                               bucket == preen::AppTimeBucket::within_1_month ?
                                   ftxui::Color::Yellow :
                               bucket == preen::AppTimeBucket::within_6_months ?
                                   ftxui::Color::GrayLight :
                                   ftxui::Color::RedLight;
            std::string text = bucket_label(bucket, true) + "  " + file_date(file.modified) +
                               "  " + file.relative_path.native();
            rows.push_back(list_row(marker, preen::ui::size_column(file.allocated_bytes),
                                    std::move(text), i == current_, color, marker_color,
                                    text_width));
        }
        std::optional<FileDetail> detail;
        std::optional<FilePreview> preview;
        std::vector<DetailField> fields;
        if (current_ < visible_.size()) {
            const auto& file = files_[visible_[current_]];
            FileDetail info;
            info.path = file.path;
            info.size = static_cast<std::uint64_t>(std::max<std::int64_t>(0, file.size));
            info.modified = file.modified;
            info.regular = true;
            detail = info;
            fields = detail_fields(info);
            fields.push_back({std::string(tr("app.files.age")),
                              bucket_label(preen::app_time_bucket(file.modified, now_), false),
                              ftxui::Color::Cyan});
            if (file.protected_file) {
                fields.push_back({std::string(tr("app.files.database")),
                                  tr("app.files.encrypted_preview"),
                                  ftxui::Color::Yellow, true});
            }
            if (!file.protected_file && detail_pane_fits(width)) {
                preview_cache_.ensure(info, std::max(0, capacity - 8));
                preview = preview_cache_.preview;
            }
        }
        auto list = flex_rows(std::move(rows));
        if (detail_pane_fits(width) && detail.has_value()) {
            lines.push_back(ftxui::hbox(
                {std::move(list) | ftxui::flex,
                 detail_pane(std::move(fields), preview, std::max(3, capacity))}));
        } else {
            lines.push_back(std::move(list));
        }
        if (detail.has_value() && !detail_pane_fits(width)) {
            std::string line = detail_summary(*detail);
            lines.push_back(footer_hint(elide_text(line, std::max(1, width - 1))));
        }
        lines.push_back(filter_active_ ? filter_bar("/", filter_text_) :
                                         footer_line(tr("app.files.keys")));
    }

    void render_confirm(std::vector<Element>& lines, int height, int width) {
        lines.push_back(footer_notice(tr("app.files.confirm_warning")));
        lines.push_back(footer_hint(tr("app.files.confirm")));
        const auto capacity = page_capacity(height, 5);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        const int text_width = std::max(4, width - 24);
        std::vector<Element> rows;
        for (std::size_t i = first; i < confirmed_.size() && i - first < visible; ++i) {
            const auto& file = files_[confirmed_[i]];
            std::string text = bucket_label(preen::app_time_bucket(file.modified, now_), true) +
                               "  " + file_date(file.modified) + "  " +
                               file.relative_path.native();
            rows.push_back(list_row("", preen::ui::size_column(file.allocated_bytes),
                                    std::move(text), i == current_, ftxui::Color::White,
                                    ftxui::Color::GrayDark, text_width));
        }
        lines.push_back(flex_rows(std::move(rows)));
        lines.push_back(action_bar(tr("app.files.confirm"), width));
        lines.push_back(footer_line(tr("app.files.confirm_keys")));
    }

    void render_report(std::vector<Element>& lines) {
        const auto moved = static_cast<std::size_t>(
            std::ranges::count_if(report_.outcomes, [](const auto& outcome) {
                return outcome.state == LargeFileTrashState::moved;
            }));
        lines.push_back(footer_line(trf("app.files.result", moved, report_.outcomes.size()),
                                    moved == report_.outcomes.size() ?
                                        ftxui::Color::GreenLight :
                                        ftxui::Color::YellowLight));
        lines.push_back(footer_hint(tr("app.files.result_note")));
        const auto capacity = page_capacity(view_size(screen_).height, 4);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        std::vector<Element> rows;
        for (std::size_t i = first; i < report_.outcomes.size() && i - first < visible; ++i) {
            const auto& outcome = report_.outcomes[i];
            std::string text = std::string(tr(outcome.state == LargeFileTrashState::moved ?
                                                  "app.files.moved" :
                                              outcome.state == LargeFileTrashState::skipped ?
                                                  "app.files.skipped" :
                                                  "app.files.failed")) +
                               "  " + outcome.path.native();
            if (outcome.error) {
                text += "  (" + outcome.error.message() + ")";
            }
            const auto color = outcome.state == LargeFileTrashState::moved ?
                                   ftxui::Color::GreenLight :
                               outcome.state == LargeFileTrashState::skipped ?
                                   ftxui::Color::YellowLight :
                                   ftxui::Color::RedLight;
            rows.push_back(text_row(std::move(text), i == current_, color));
        }
        lines.push_back(flex_rows(std::move(rows)));
        lines.push_back(footer_line(tr("app.files.report_keys")));
    }

    void set_selected(std::size_t index, bool value) {
        if (index >= selected_.size() || selected_[index] == value) {
            return;
        }
        selected_[index] = value;
        if (value) {
            ++selected_count_;
            selected_bytes_ += files_[index].allocated_bytes;
        } else {
            --selected_count_;
            selected_bytes_ -= files_[index].allocated_bytes;
        }
    }

    void toggle(std::size_t index) {
        if (index >= visible_.size()) {
            return;
        }
        notice_.clear();
        const auto file = visible_[index];
        if (files_[file].protected_file) {
            notice_ = tr("app.files.protected_selection");
            return;
        }
        set_selected(file, !selected_[file]);
    }

    void confirm() {
        if (selected_count_ == 0) {
            notice_ = tr("app.files.no_selection");
            return;
        }
        if (preen::app_is_running(target_.processes)) {
            notice_ = trf("app.running", target_.app_name);
            return;
        }
        confirmed_.clear();
        for (std::size_t index = 0; index < selected_.size(); ++index) {
            if (selected_[index]) {
                confirmed_.push_back(index);
            }
        }
        notice_.clear();
        confirm_cursor_ = current_;
        current_ = 0;
        page_ = Page::confirm;
    }

    void execute() {
        if (preen::app_is_running(target_.processes)) {
            notice_ = trf("app.running", target_.app_name);
            page_ = Page::list;
            return;
        }
        std::vector<preen::AppFile> selected;
        selected.reserve(confirmed_.size());
        for (const auto index : confirmed_) {
            selected.push_back(files_[index]);
        }
        report_ = preen::trash_app_files(selected, target_.processes);
        page_ = Page::report;
        current_ = 0;
    }

    void start_scan() {
        stop_scan(true);
        files_.clear();
        visible_.clear();
        selected_.clear();
        confirmed_.clear();
        report_ = {};
        selected_count_ = 0;
        selected_bytes_ = 0;
        current_ = 0;
        confirm_cursor_ = 0;
        page_ = Page::list;
        notice_.clear();
        filter_.clear();
        filter_text_.clear();
        filter_active_ = false;
        bucket_ = BucketFilter::all;
        sort_ = Sort::time_desc;
        now_ = static_cast<std::int64_t>(std::time(nullptr));
        visited_.store(0, std::memory_order_relaxed);
        loading_.store(true, std::memory_order_release);
        started_ = true;
        worker_ = std::jthread([this](std::stop_token stop) {
            std::uint64_t last_post = 0;
            auto listing = preen::list_app_files(
                target_, stop, [this, &last_post](std::uint64_t visited) {
                    visited_.store(visited, std::memory_order_relaxed);
                    if (visited - last_post >= 512) {
                        last_post = visited;
                        screen_.PostEvent(Event::Custom);
                    }
                });
            if (stop.stop_requested()) {
                loading_.store(false, std::memory_order_release);
                screen_.PostEvent(Event::Custom);
                return;
            }
            files_ = std::move(listing.files);
            selected_.assign(files_.size(), false);
            if (listing.cancelled) {
                notice_ = tr("scan.partial");
            }
            if (!listing.issues.empty()) {
                notice_ = trf("app.files.issues", listing.issues.size());
            }
            rebuild_visible();
            loading_.store(false, std::memory_order_release);
            screen_.PostEvent(Event::Custom);
        });
    }

    void stop_scan(bool join) {
        if (worker_.joinable()) {
            worker_.request_stop();
            if (join) {
                worker_.join();
            }
        }
    }

    ftxui::ScreenInteractive& screen_;
    preen::AppDataTarget target_;
    std::string label_;
    std::vector<preen::AppFile> files_;
    std::vector<std::size_t> visible_;
    std::vector<bool> selected_;
    std::size_t selected_count_ = 0;
    std::uint64_t selected_bytes_ = 0;
    std::size_t current_ = 0;
    std::size_t confirm_cursor_ = 0;
    std::vector<std::size_t> confirmed_;
    LargeFileTrashResult report_;
    Page page_ = Page::list;
    Sort sort_ = Sort::time_desc;
    BucketFilter bucket_ = BucketFilter::all;
    std::string filter_;
    std::string filter_before_;
    bool filter_active_ = false;
    std::string filter_text_;
    std::string notice_;
    std::int64_t now_ = 0;
    std::atomic<bool> loading_{true};
    std::atomic<std::uint64_t> visited_{0};
    bool started_ = false;
    std::jthread worker_;
    VimState vim_;
    PreviewCache preview_cache_;
};

class AppCleanupScreen final : public Screen {
public:
    explicit AppCleanupScreen(ftxui::ScreenInteractive& screen) : screen_(screen) {}

    ~AppCleanupScreen() override { stop_scan(true); }

    void OnResume(bool refresh) override {
        if (!started_ || refresh) {
            start_scan();
        }
    }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(tr("app.title")));
        if (height < 7) {
            lines.push_back(footer_notice(tr("common.window_back")));
            return ftxui::vbox(std::move(lines));
        }

        if (loading_.load(std::memory_order_acquire)) {
            lines.push_back(footer_hint(tr("app.scanning")));
            const auto total = total_.load(std::memory_order_relaxed);
            if (total != 0) {
                lines.push_back(footer_hint(trf("app.progress", done_.load(std::memory_order_relaxed),
                                                total)));
            }
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("app.report_keys")));
            return ftxui::vbox(std::move(lines));
        }

        if (targets_.empty()) {
            lines.push_back(footer_notice(notice_.empty() ? tr("app.none") : notice_));
            lines.push_back(ftxui::filler());
            lines.push_back(footer_line(tr("app.keys")));
            return ftxui::vbox(std::move(lines));
        }

        if (page_ == Page::report) {
            render_report(lines);
        } else if (page_ == Page::confirm) {
            render_confirm(lines, height, width);
        } else {
            render_list(lines, height, width);
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (loading_.load(std::memory_order_acquire)) {
            if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
                return Transition::pop();
            }
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(row_count()), page_capacity(
                                 view_size(screen_).height, page_reserved_rows()), motion);
            }
            return {};
        }

        if (page_ == Page::report) {
            if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
                return Transition::pop();
            }
            return {};
        }
        if (page_ == Page::confirm) {
            if (is_char(event, "y")) {
                execute();
            } else if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
                page_ = Page::list;
                current_ = confirm_cursor_;
            }
            return {};
        }

        if (is_char(event, "l") || event == Event::Return) {
            if (current_ < targets_.size()) {
                return Transition::push(std::make_unique<AppFilesScreen>(screen_, targets_[current_]));
            }
            return {};
        }
        if (event == Event::Escape || is_char(event, "q") || is_char(event, "h")) {
            return Transition::pop();
        }
        if (is_char(event, " ")) {
            toggle(current_);
        } else if (is_char(event, "a")) {
            notice_.clear();
            const bool mark = !std::ranges::all_of(selected_, [](bool value) { return value; });
            for (std::size_t index = 0; index < selected_.size(); ++index) {
                set_selected(index, mark);
            }
        } else if (is_char(event, "d")) {
            confirm();
        } else if (is_char(event, "r")) {
            start_scan();
        }
        return {};
    }

private:
    enum class Page { list, confirm, report };

    [[nodiscard]] std::size_t row_count() const {
        switch (page_) {
        case Page::list:
            return targets_.size();
        case Page::confirm:
            return confirmed_.size();
        case Page::report:
            return report_.size();
        }
        return 0;
    }

    [[nodiscard]] int page_reserved_rows() const {
        switch (page_) {
        case Page::list:
            return running_apps().empty() ? 5 : 6;
        case Page::confirm:
            return 6;
        case Page::report:
            return 5;
        }
        return 5;
    }

    static std::string kind_label(preen::AppDataKind kind) {
        return std::string(tr(std::string("app.kind.") +
                              std::string(preen::app_data_kind_id(kind))));
    }

    static ftxui::Color kind_color(preen::AppDataKind kind) {
        switch (kind) {
        case preen::AppDataKind::chat_history:
            return ftxui::Color::RedLight;
        case preen::AppDataKind::chat_media:
            return ftxui::Color::Yellow;
        case preen::AppDataKind::cache:
            return ftxui::Color::Green;
        case preen::AppDataKind::logs:
            return ftxui::Color::GrayLight;
        case preen::AppDataKind::other:
            return ftxui::Color::White;
        }
        return ftxui::Color::White;
    }

    static std::string target_label(const preen::AppDataTarget& target) {
        return target.label.empty() ? kind_label(target.kind) : target.label;
    }

    static std::string target_text(const preen::AppDataTarget& target) {
        std::string text = target.app_name + "  ·  " + target_label(target);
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

    std::string running_apps() const {
        std::set<std::string> names;
        for (std::size_t index = 0; index < targets_.size(); ++index) {
            if (selected_[index] && targets_[index].running) {
                names.insert(targets_[index].app_name);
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
    }

    void render_list(std::vector<Element>& lines, int height, int width) {
        lines.push_back(footer_hint(tr("app.subtitle")));
        std::string summary = trf("app.summary", selected_count_,
                                  preen::format_bytes(estimated_));
        std::size_t issues = 0;
        for (const auto& target : targets_) {
            issues += target.issues;
        }
        if (issues != 0) {
            summary += "  ·  " + trf("app.issues", issues);
        }
        lines.push_back(notice_.empty() ? footer_hint(std::move(summary)) :
                                          footer_notice(notice_));
        const auto running = running_apps();
        const auto capacity = page_capacity(height, running.empty() ? 5 : 6);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        const int text_width = std::max(4, width - 16);
        std::vector<Element> rows;
        for (std::size_t i = first; i < targets_.size() && i - first < visible; ++i) {
            const auto& target = targets_[i];
            const std::string marker = selected_[i] ? "[x] " : "[ ] ";
            const auto marker_color = selected_[i] ? ftxui::Color::Green :
                                                     ftxui::Color::GrayDark;
            rows.push_back(list_row(marker, preen::ui::size_column(target.estimated_bytes),
                                    target_text(target), i == current_, kind_color(target.kind),
                                    marker_color, text_width));
        }
        lines.push_back(flex_rows(std::move(rows)));
        if (!running.empty()) {
            lines.push_back(footer_notice(trf("app.running", running)));
        }
        lines.push_back(footer_line(tr("app.keys")));
    }

    void render_confirm(std::vector<Element>& lines, int height, int width) {
        lines.push_back(footer_notice(tr("app.confirm_warning")));
        lines.push_back(footer_hint(tr("app.confirm")));
        const auto capacity = page_capacity(height, 6);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        const int text_width = std::max(4, width - 16);
        std::vector<Element> rows;
        for (std::size_t i = first; i < confirmed_.size() && i - first < visible; ++i) {
            const auto& target = targets_[confirmed_[i]];
            rows.push_back(list_row("", preen::ui::size_column(target.estimated_bytes),
                                    target_text(target), i == current_, kind_color(target.kind),
                                    ftxui::Color::GrayDark, text_width));
        }
        lines.push_back(flex_rows(std::move(rows)));
        lines.push_back(action_bar(tr("app.confirm"), width));
        lines.push_back(footer_line(tr("app.confirm_keys")));
    }

    void render_report(std::vector<Element>& lines) {
        const auto removed = static_cast<std::size_t>(
            std::ranges::count_if(report_, [](const auto& outcome) {
                return outcome.state == CleanupState::removed;
            }));
        lines.push_back(footer_line(trf("app.result", removed, report_.size()),
                                    removed == report_.size() ? ftxui::Color::GreenLight :
                                                                ftxui::Color::YellowLight));
        lines.push_back(footer_hint(tr("app.result_note")));
        const auto capacity = page_capacity(view_size(screen_).height, 5);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        std::vector<Element> rows;
        for (std::size_t i = first; i < report_.size() && i - first < visible; ++i) {
            const auto& outcome = report_[i];
            std::string text = std::string(preen::ui::cleanup_outcome_label(outcome.state)) +
                               "  " + outcome.relative_path.native();
            if (outcome.error) {
                text += "  (" + outcome.error.message() + ")";
            }
            const auto color = outcome.state == CleanupState::removed ?
                                   ftxui::Color::GreenLight :
                               outcome.state == CleanupState::skipped ?
                                   ftxui::Color::YellowLight :
                                   ftxui::Color::RedLight;
            rows.push_back(text_row(std::move(text), i == current_, color));
        }
        lines.push_back(flex_rows(std::move(rows)));
        lines.push_back(footer_line(tr("app.report_keys")));
    }

    void set_selected(std::size_t index, bool value) {
        if (index >= selected_.size() || selected_[index] == value) {
            return;
        }
        selected_[index] = value;
        if (value) {
            ++selected_count_;
            estimated_ += targets_[index].estimated_bytes;
        } else {
            --selected_count_;
            estimated_ -= targets_[index].estimated_bytes;
        }
    }

    void toggle(std::size_t index) {
        if (index < selected_.size()) {
            notice_.clear();
            set_selected(index, !selected_[index]);
        }
    }

    void confirm() {
        if (selected_count_ == 0) {
            notice_ = tr("app.no_selection");
            return;
        }
        if (const auto running = running_apps(); !running.empty()) {
            notice_ = trf("app.running", running);
            return;
        }
        confirmed_.clear();
        for (std::size_t index = 0; index < selected_.size(); ++index) {
            if (selected_[index]) {
                confirmed_.push_back(index);
            }
        }
        notice_.clear();
        confirm_cursor_ = current_;
        current_ = 0;
        page_ = Page::confirm;
    }

    void execute() {
        CleanupReport report;
        for (const auto index : confirmed_) {
            auto part = preen::clean_app_data(targets_[index]);
            report.insert(report.end(), std::make_move_iterator(part.begin()),
                          std::make_move_iterator(part.end()));
        }
        report_ = std::move(report);
        page_ = Page::report;
        current_ = 0;
    }

    void start_scan() {
        stop_scan(true);
        targets_.clear();
        selected_.clear();
        confirmed_.clear();
        report_.clear();
        selected_count_ = 0;
        estimated_ = 0;
        current_ = 0;
        confirm_cursor_ = 0;
        page_ = Page::list;
        notice_.clear();
        done_.store(0, std::memory_order_relaxed);
        total_.store(0, std::memory_order_relaxed);
        loading_.store(true, std::memory_order_release);
        started_ = true;
        worker_ = std::jthread([this](std::stop_token stop) {
            std::vector<preen::AppDataTarget> found;
            std::string error;
            try {
                found = preen::scan_app_data(
                    preen::default_app_rules(), home_directory(), stop,
                    [this](std::size_t done, std::size_t total) {
                        done_.store(done, std::memory_order_relaxed);
                        total_.store(total, std::memory_order_relaxed);
                        screen_.PostEvent(Event::Custom);
                    });
            } catch (const std::exception& failure) {
                error = failure.what();
            }
            if (stop.stop_requested()) {
                loading_.store(false, std::memory_order_release);
                screen_.PostEvent(Event::Custom);
                return;
            }
            targets_ = std::move(found);
            selected_.assign(targets_.size(), false);
            if (!error.empty()) {
                notice_ = trf("app.error", error);
            }
            loading_.store(false, std::memory_order_release);
            screen_.PostEvent(Event::Custom);
        });
    }

    void stop_scan(bool join) {
        if (worker_.joinable()) {
            worker_.request_stop();
            if (join) {
                worker_.join();
            }
        }
    }

    ftxui::ScreenInteractive& screen_;
    std::vector<preen::AppDataTarget> targets_;
    std::vector<bool> selected_;
    std::size_t selected_count_ = 0;
    std::uint64_t estimated_ = 0;
    std::size_t current_ = 0;
    std::size_t confirm_cursor_ = 0;
    std::vector<std::size_t> confirmed_;
    CleanupReport report_;
    Page page_ = Page::list;
    std::string notice_;
    std::atomic<bool> loading_{true};
    std::atomic<std::size_t> done_{0};
    std::atomic<std::size_t> total_{0};
    bool started_ = false;
    std::jthread worker_;
    VimState vim_;
};

class SystemCacheScreen final : public Screen {
public:
    SystemCacheScreen(ftxui::ScreenInteractive& screen,
                      SystemCacheRunner runner = run_system_cache_command)
        : screen_(screen), runner_(std::move(runner)), entries_(discover_system_caches()),
          selected_(entries_.size()) {}

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        const int width = size.width;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 8) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }

        std::vector<Element> lines;
        lines.push_back(header_bar(tr("system_cache.title")));
        if (page_ == Page::report) {
            const auto cleaned = static_cast<std::size_t>(
                std::ranges::count_if(*report_, [](const auto& outcome) { return outcome.cleaned; }));
            lines.push_back(footer_line(trf("system_cache.result", cleaned, report_->size()),
                                        cleaned == report_->size() ? ftxui::Color::GreenLight :
                                                                     ftxui::Color::YellowLight));
            lines.push_back(footer_hint(tr("system_cache.report_keys")));
        } else if (page_ == Page::confirm) {
            lines.push_back(footer_line(
                trf("system_cache.confirm_summary", selected_count_, preen::format_bytes(estimated_)),
                ftxui::Color::Yellow));
            lines.push_back(footer_line(tr("system_cache.confirm"), ftxui::Color::Yellow));
            lines.push_back(footer_hint(tr("system_cache.auth")));
        } else {
            lines.push_back(footer_hint(
                trf("system_cache.summary", selected_count_, preen::format_bytes(estimated_))));
            lines.push_back(footer_line(tr("system_cache.columns"), ftxui::Color::Cyan));
        }

        const auto capacity = page_capacity(height, page_ == Page::list ? 6 : 5);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto rows = row_count();
        const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
        std::vector<Element> row_elements;
        for (std::size_t index = first; index < rows && index - first < visible; ++index) {
            if (page_ == Page::report) {
                const auto& outcome = (*report_)[index];
                std::string text = std::string(outcome.cleaned ? tr("system_cache.cleaned") :
                                                                tr("system_cache.failed"));
                text += "  " + system_cache_label(outcome.id);
                if (!outcome.error.empty()) {
                    text += "  (" + outcome.error + ")";
                }
                row_elements.push_back(text_row(std::move(text), index == current_,
                                                outcome.cleaned ? ftxui::Color::GreenLight :
                                                                  ftxui::Color::RedLight));
            } else if (page_ == Page::confirm) {
                const auto& entry = entries_[confirmed_[index]];
                row_elements.push_back(list_row("", preen::ui::size_column(entry.bytes),
                                                system_cache_label(entry.id) + "  " +
                                                    entry.path.native(),
                                                index == current_, ftxui::Color::White));
            } else {
                const auto& entry = entries_[index];
                const std::string marker = selected_[index] ? "[x] " : "[ ] ";
                std::string text = system_cache_label(entry.id) + "  " + entry.path.native();
                if (entry.issues != 0) {
                    text += "  (" + trf("system_cache.issues", entry.issues) + ")";
                }
                row_elements.push_back(list_row(marker, preen::ui::size_column(entry.bytes),
                                                std::move(text), index == current_,
                                                ftxui::Color::White,
                                                selected_[index] ? ftxui::Color::Green :
                                                                   ftxui::Color::GrayDark));
            }
        }
        lines.push_back(flex_rows(std::move(row_elements)));
        if (entries_.empty() && page_ == Page::list) {
            lines.push_back(footer_line(tr("system_cache.nothing"), ftxui::Color::Yellow));
        }
        if (page_ == Page::confirm) {
            lines.push_back(action_bar(tr("system_cache.confirm_keys"), width));
        } else if (page_ == Page::report) {
            lines.push_back(footer_line(tr("system_cache.report_keys")));
        } else {
            lines.push_back(notice_.empty() ? footer_line(tr("system_cache.keys")) :
                                              footer_notice(notice_));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (is_char(event, "q")) {
            return Transition::pop(executed_);
        }
        if (event == Event::Escape || is_char(event, "h")) {
            if (page_ == Page::confirm) {
                page_ = Page::list;
                current_ = confirm_cursor_;
                notice_.clear();
            } else {
                return Transition::pop(executed_);
            }
            return {};
        }
        if (page_ == Page::report) {
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(row_count()),
                             page_capacity(view_size(screen_).height,
                                           page_ == Page::list ? 6 : 5),
                             motion);
            }
            return {};
        }
        if (page_ == Page::confirm) {
            if (is_char(event, "y") && !confirmed_.empty()) {
                execute();
            }
            return {};
        }
        if (is_char(event, " ")) {
            toggle(current_);
        } else if (is_char(event, "a")) {
            const bool mark = !std::ranges::all_of(selected_, [](bool value) { return value; });
            for (std::size_t index = 0; index < selected_.size(); ++index) {
                set_selected(index, mark);
            }
        } else if (is_char(event, "d")) {
            confirm();
        }
        return {};
    }

private:
    enum class Page { list, confirm, report };

    [[nodiscard]] std::size_t row_count() const {
        switch (page_) {
        case Page::list:
            return entries_.size();
        case Page::confirm:
            return confirmed_.size();
        case Page::report:
            return report_ ? report_->size() : 0;
        }
        return 0;
    }

    void set_selected(std::size_t index, bool value) {
        if (index >= selected_.size() || selected_[index] == value) {
            return;
        }
        selected_[index] = value;
        if (value) {
            ++selected_count_;
            estimated_ += entries_[index].bytes;
        } else {
            --selected_count_;
            estimated_ -= entries_[index].bytes;
        }
    }

    void toggle(std::size_t index) {
        if (index < selected_.size()) {
            set_selected(index, !selected_[index]);
        }
    }

    void confirm() {
        if (selected_count_ == 0) {
            notice_ = tr("system_cache.no_selection");
            return;
        }
        confirmed_.clear();
        for (std::size_t index = 0; index < selected_.size(); ++index) {
            if (selected_[index]) {
                confirmed_.push_back(index);
            }
        }
        notice_.clear();
        confirm_cursor_ = current_;
        current_ = 0;
        page_ = Page::confirm;
    }

    void execute() {
        std::vector<SystemCacheEntry> chosen;
        for (const auto index : confirmed_) {
            chosen.push_back(entries_[index]);
        }
        report_ = clean_system_caches(chosen, terminal_runner());
        page_ = Page::report;
        current_ = 0;
        executed_ = true;
    }

    SystemCacheRunner terminal_runner() {
        return [this](std::span<const std::string> arguments, bool interactive) {
            if (!interactive) {
                return runner_(arguments, false);
            }
            executed_ = true;
            CommandOutput result{};
            auto restored = screen_.WithRestoredIO([&] {
                result = runner_(arguments, true);
                if (result.status != 0) {
                    std::fputs(tr("system_cache.return_after_failure").c_str(), stderr);
                    std::fputc('\n', stderr);
                    std::fflush(stderr);
                    int key;
                    do {
                        key = std::getchar();
                    } while (key != '\n' && key != EOF);
                }
            });
            restored();
            return result;
        };
    }

    ftxui::ScreenInteractive& screen_;
    SystemCacheRunner runner_;
    std::vector<SystemCacheEntry> entries_;
    std::vector<bool> selected_;
    std::size_t selected_count_ = 0;
    std::uint64_t estimated_ = 0;
    std::size_t current_ = 0;
    std::size_t confirm_cursor_ = 0;
    std::vector<std::size_t> confirmed_;
    std::optional<std::vector<SystemCacheOutcome>> report_;
    Page page_ = Page::list;
    std::string notice_;
    bool executed_ = false;
    VimState vim_;
};

class OverviewScreen final : public Screen {
public:
    OverviewScreen(ftxui::ScreenInteractive& screen, const std::vector<DiskSource>& sources)
        : screen_(screen), sources_(sources), usage_(sources.size()) {}

    ~OverviewScreen() override { stop_scan(true); }

    void OnResume(bool) override {
        current_ = 0;
        start_scan();
    }

    void OnPause() override { stop_scan(true); }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        if (height <= 0) {
            return ftxui::text("");
        }
        std::vector<Element> lines;
        lines.push_back(header_bar(tr("overview.title")));
        if (height >= 6) {
            std::string columns(preen::ui::overview_prefix_width, ' ');
            columns += tr("overview.usage");
            columns = padded(std::move(columns),
                             static_cast<int>(preen::ui::overview_text_column));
            columns += tr("overview.category");
            lines.push_back(footer_line(std::move(columns), ftxui::Color::Cyan));
            const auto capacity = page_capacity(height, 4);
            const auto visible = static_cast<std::size_t>(capacity);
            const auto first = visible != 0 && current_ >= visible ? current_ + 1 - visible : 0;
            std::vector<Element> row_elements;
            {
                const std::lock_guard lock(mutex_);
                for (std::size_t i = first; i < row_count() && i - first < visible; ++i) {
                    if (i >= sources_.size()) {
                        // Keep the usage column empty but reserve its width so
                        // the category text lines up with the storage rows.
                        std::string text;
                        if (i == sources_.size()) {
                            text = std::string(tr("source.app_data")) + "  " +
                                   tr("app.overview_hint");
                        } else if (i == sources_.size() + 1) {
                            text = std::string(tr("source.installed_software")) + "  " +
                                   tr("installed.overview_hint");
                        } else {
                            text = std::string(tr("source.large_files")) + "  " +
                                   home_directory().native();
                        }
                        row_elements.push_back(list_row(
                            "● ", std::string(preen::ui::overview_usage_width, ' '),
                            std::move(text), i == current_, ftxui::Color::White,
                            ftxui::Color::Yellow));
                        continue;
                    }
                    std::string marker;
                    std::string size_text(preen::ui::overview_usage_width, ' ');
                    std::string text;
                    auto marker_color = ftxui::Color::GrayDark;
                    if (!usage_[i]) {
                        if (stopping_) {
                            marker = "✗ ";
                            marker_color = ftxui::Color::Red;
                            text = tr("overview.not_scanned");
                        } else if (i == active_) {
                            marker = "◌ ";
                            marker_color = ftxui::Color::Yellow;
                            text = tr("overview.scanning");
                        } else {
                            marker = "· ";
                            marker_color = ftxui::Color::GrayDark;
                            text = tr("overview.waiting");
                        }
                    } else if (usage_[i]->missing) {
                        marker = "✗ ";
                        marker_color = ftxui::Color::Red;
                        text = tr("overview.not_found");
                    } else {
                        marker = "● ";
                        marker_color = ftxui::Color::Green;
                        size_text = preen::ui::overview_usage_column(
                            usage_[i]->bytes, usage_[i]->partial);
                    }
                    if (!text.empty()) {
                        text += "  ";
                    }
                    text += preen::ui::source_label(sources_[i]);
                    text += "  ";
                    if (sources_[i].category == DiskCategory::trash && sources_[i].roots.size() > 1) {
                        text += trf("trash.overview_locations", sources_[i].roots.size());
                    } else {
                        text += sources_[i].root.native();
                    }
                    row_elements.push_back(list_row(std::move(marker), std::move(size_text),
                                                    std::move(text), i == current_,
                                                    ftxui::Color::White, marker_color));
                }
            }
            lines.push_back(flex_rows(std::move(row_elements)));
            lines.push_back(footer_hint(tr("overview.note")));
            lines.push_back(footer_line(tr("vim.overview.keys")));
        }
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(current_, static_cast<int>(row_count()), 1, motion);
            }
            return {};
        }
        if (event == Event::Escape) {
            stopping_ = true;
            stop_scan(false);
            return {};
        }
        if (event == Event::Return || is_char(event, "l")) {
            if (current_ == sources_.size()) {
                return Transition::push(std::make_unique<AppCleanupScreen>(screen_));
            }
            if (current_ == sources_.size() + 1) {
                return Transition::push(std::make_unique<InstalledSoftwareScreen>(screen_));
            }
            if (current_ == sources_.size() + 2) {
                return Transition::push(std::make_unique<LargeFilesScreen>(screen_,
                                                                           home_directory()));
            }
            if (sources_.empty()) {
                return {};
            }
            const auto selected = current_;
            if (sources_[selected].category == DiskCategory::system_cache) {
                return Transition::push(std::make_unique<SystemCacheScreen>(screen_));
            }
            if (sources_[selected].category == DiskCategory::trash) {
                const auto roots = discover_trash_roots();
                if (roots.size() > 1) {
                    return Transition::push(std::make_unique<TrashPickerScreen>(screen_, roots));
                }
                return Transition::push(std::make_unique<TrashScreen>(
                    screen_, roots.empty() ? sources_[selected].root : roots.front().root));
            }
            return Transition::push(std::make_unique<BrowseScreen>(screen_, sources_, selected, true));
        }
        if (is_char(event, "q")) {
            return Transition::quit();
        }
        return {};
    }

private:
    struct Usage {
        std::uint64_t bytes;
        bool partial;
        bool missing;
    };

    [[nodiscard]] std::size_t row_count() const { return sources_.size() + 3; }

    void start_scan() {
        stop_scan(true);
        {
            const std::lock_guard lock(mutex_);
            usage_.assign(sources_.size(), std::nullopt);
            active_ = 0;
        }
        stopping_ = false;
        worker_ = std::jthread([this](std::stop_token stop) {
            try {
                for (std::size_t index = 0; index < sources_.size() && !stop.stop_requested(); ++index) {
                    const auto measured = measure_disk_source(sources_[index], stop);
                    {
                        const std::lock_guard lock(mutex_);
                        usage_[index] = Usage{measured.bytes, measured.partial, measured.missing};
                        active_ = index + 1;
                    }
                    screen_.PostEvent(Event::Custom);
                }
            } catch (...) {
            }
            screen_.PostEvent(Event::Custom);
        });
    }

    void stop_scan(bool join) {
        if (worker_.joinable()) {
            worker_.request_stop();
            if (join) {
                worker_.join();
            }
        }
    }

    ftxui::ScreenInteractive& screen_;
    const std::vector<DiskSource>& sources_;
    std::vector<std::optional<Usage>> usage_;
    std::mutex mutex_;
    std::size_t active_ = 0;
    std::size_t current_ = 0;
    bool stopping_ = false;
    std::jthread worker_;
    VimState vim_;
};


struct HelpEntry {
    std::string keys;
    std::string action;
};

struct HelpSection {
    std::string title;
    std::vector<HelpEntry> entries;
};

std::vector<HelpSection> help_sections() {
    return {
        {tr("help.section.common"), {
            {"j / k", tr("help.action.move")},
            {"gg / G", tr("help.action.jump")},
            {"Ctrl-d / Ctrl-u", tr("help.action.half_page")},
            {"Ctrl-f / Ctrl-b", tr("help.action.page")},
            {"5j / 3k", tr("help.action.count")},
            {"? / F1", tr("help.action.help")},
            {"A", tr("help.action.about")},
            {"F2", tr("help.action.theme")},
            {"T / F3", tr("help.action.theme_picker")},
            {"q", tr("help.action.quit")},
        }},
        {tr("help.section.overview"), {
            {"Enter / l", tr("help.action.open")},
            {"Specific software", tr("help.action.app_data")},
            {"Installed software", tr("help.action.installed")},
            {"Large files", tr("help.action.large_files")},
            {"Esc", tr("help.action.stop_scan")},
            {"q", tr("help.action.quit")},
        }},
        {tr("help.section.app"), {
            {"l / Enter", tr("help.action.files")},
            {"Space", tr("help.action.select")},
            {"a", tr("help.action.all")},
            {"[ / ]", tr("help.action.time_bucket")},
            {"s", tr("help.action.sort")},
            {"d", tr("help.action.confirm")},
            {"y", tr("help.action.apply")},
            {"r", tr("help.action.rescan")},
            {"h / q / Esc", tr("help.action.back")},
        }},
        {tr("help.section.browse"), {
            {"Enter / l", tr("help.action.open")},
            {"h / Backspace", tr("help.action.back")},
            {"Tab", tr("help.action.switch")},
            {"/", tr("help.action.filter")},
            {"s", tr("help.action.sort")},
            {"n / N", tr("help.action.match_jump")},
            {"e", tr("help.action.issues")},
            {"r", tr("help.action.rescan")},
            {"Space", tr("help.action.cleanup")},
            {"c", tr("help.action.cleanup")},
        }},
        {tr("help.section.cache"), {
            {"Space", tr("help.action.select")},
            {"a", tr("help.action.all")},
            {"/", tr("help.action.filter")},
            {"s", tr("help.action.sort")},
            {"n / N", tr("help.action.match_jump")},
            {"l / Enter", tr("help.action.open")},
            {"h", tr("help.action.back")},
            {"d", tr("help.action.confirm")},
            {"y", tr("help.action.apply")},
            {"e", tr("help.action.issues")},
            {"q / Esc", tr("help.action.back")},
        }},
        {tr("help.section.installed"), {
            {"Space", tr("help.action.select")},
            {"a", tr("help.action.all")},
            {"/", tr("help.action.filter")},
            {"[ / ]", tr("help.action.unused_days")},
            {"d", tr("help.action.confirm")},
            {"y", tr("help.action.apply")},
            {"r", tr("help.action.rescan")},
            {"h / q / Esc", tr("help.action.back")},
        }},
        {tr("help.section.pacman"), {
            {"Space", tr("help.action.select")},
            {"a", tr("help.action.all")},
            {"/", tr("help.action.filter")},
            {"s", tr("help.action.sort")},
            {"n / N", tr("help.action.match_jump")},
            {"l / Enter", tr("help.action.open")},
            {"[ / ]", tr("help.action.retention")},
            {"d", tr("help.action.confirm")},
            {"y", tr("help.action.apply")},
            {"h", tr("help.action.back")},
            {"q", tr("help.action.quit")},
        }},
        {tr("help.section.trash"), {
            {"Enter / l", tr("help.action.open")},
            {"Space", tr("help.action.select")},
            {"a", tr("help.action.all")},
            {"/", tr("help.action.search")},
            {"e", tr("help.action.issues")},
            {"D", tr("help.action.age")},
            {"E", tr("help.action.empty")},
            {"d", tr("help.action.delete")},
            {"r", tr("help.action.restore")},
            {"y", tr("help.action.apply")},
            {"h / q", tr("help.action.back")},
        }},
        {tr("help.section.large"), {
            {"Space", tr("help.action.select")},
            {"a", tr("help.action.all")},
            {"d", tr("help.action.trash_files")},
            {"y", tr("help.action.apply")},
            {"[ / ]", tr("help.action.threshold")},
            {"/", tr("help.action.filter")},
            {"e", tr("help.action.issues")},
            {"r", tr("help.action.rescan")},
            {"Enter / l", tr("help.action.open")},
            {"q / h / Esc", tr("help.action.back")},
        }},
        {tr("help.section.journal"), {
            {"[ / ] or j / k", tr("help.action.retention_days")},
            {"d", tr("help.action.confirm")},
            {"y", tr("help.action.apply")},
            {"h / Esc", tr("help.action.back")},
            {"q", tr("help.action.quit")},
        }},
        {tr("help.section.log"), {
            {"j / k", tr("help.action.move")},
            {"[ / ]", tr("help.action.retention_days")},
            {"d", tr("help.action.confirm")},
            {"y", tr("help.action.apply")},
            {"h / Esc", tr("help.action.back")},
            {"q", tr("help.action.quit")},
        }},
        {tr("help.section.prompt"), {
            {"Enter", tr("help.action.accept")},
            {"Esc", tr("help.action.cancel")},
            {"Backspace", tr("help.action.delete_char")},
            {"F1", tr("help.action.help")},
        }},
    };
}

struct HelpLine {
    bool section = false;
    std::string text;
    std::string keys;
    std::string action;
};

std::vector<HelpLine> build_help_lines() {
    std::vector<HelpLine> lines;
    for (const auto& section : help_sections()) {
        if (!lines.empty()) {
            lines.push_back({});
        }
        lines.push_back({true, section.title, {}, {}});
        for (const auto& entry : section.entries) {
            lines.push_back({false, {}, entry.keys, entry.action});
        }
    }
    return lines;
}

class HelpScreen final : public Screen {
public:
    explicit HelpScreen(ftxui::ScreenInteractive& screen)
        : screen_(screen), lines_(build_help_lines()) {}

    [[nodiscard]] bool is_help() const override { return true; }
    [[nodiscard]] bool can_open_help() const override { return false; }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        if (height <= 0) {
            return ftxui::text("");
        }

        std::vector<Element> lines;
        lines.push_back(header_bar(tr("help.title")));
        if (height < 6) {
            lines.push_back(footer_notice(tr("common.window_back")));
            return ftxui::vbox(std::move(lines));
        }
        lines.push_back(footer_hint(tr("help.subtitle")));

        const int capacity = page_capacity(height, 3);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto total = lines_.size();
        const auto max_offset = total > visible ? total - visible : 0;
        offset_ = std::min(offset_, max_offset);

        std::vector<Element> body;
        for (std::size_t i = offset_; i < total && i - offset_ < visible; ++i) {
            const auto& line = lines_[i];
            if (line.section) {
                body.push_back(section_bar(line.text, size.width));
            } else if (line.keys.empty()) {
                body.push_back(blank_line());
            } else {
                body.push_back(ftxui::hbox({
                    ftxui::text(padded(line.keys, 24)) | ftxui::bold |
                        fg(ftxui::Color::YellowLight),
                    ftxui::text(line.action) | fg(ftxui::Color::White),
                    ftxui::filler(),
                }));
            }
        }
        lines.push_back(flex_rows(std::move(body)));
        lines.push_back(footer_line(tr("help.keys")));
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (event == Event::Escape || event == Event::F1 || is_char(event, "q") ||
            is_char(event, "?") || is_char(event, "h")) {
            return Transition::pop(false);
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                const int capacity = page_capacity(view_size(screen_).height, 3);
                apply_motion(offset_, static_cast<int>(lines_.size()), capacity, motion);
                const auto visible = static_cast<std::size_t>(capacity);
                const auto max_offset = lines_.size() > visible ? lines_.size() - visible : 0;
                offset_ = std::min(offset_, max_offset);
            }
            return {};
        }
        return {};
    }

private:
    ftxui::ScreenInteractive& screen_;
    std::vector<HelpLine> lines_;
    std::size_t offset_ = 0;
    VimState vim_;
};

struct AboutLine {
    enum class Kind { section, field, blank };
    Kind kind = Kind::blank;
    std::string label;
    std::string value;
    bool keep_tail = false;
};

std::vector<AboutLine> build_about_lines() {
    std::vector<AboutLine> lines;
    for (const auto& section : about_sections()) {
        if (!lines.empty()) {
            lines.push_back({});
        }
        lines.push_back({AboutLine::Kind::section, section.title, {}, false});
        for (const auto& field : section.fields) {
            lines.push_back(
                {AboutLine::Kind::field, field.label, field.value, field.keep_tail});
        }
    }
    return lines;
}

class AboutScreen final : public Screen {
public:
    explicit AboutScreen(ftxui::ScreenInteractive& screen)
        : screen_(screen), lines_(build_about_lines()) {}

    [[nodiscard]] bool is_about() const override { return true; }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        if (height <= 0) {
            return ftxui::text("");
        }

        std::vector<Element> output;
        output.push_back(header_bar(tr("about.title")));
        if (height < 8) {
            output.push_back(footer_notice(tr("common.window_back")));
            return ftxui::vbox(std::move(output));
        }
        output.push_back(footer_hint(" " + std::string(tr("about.tagline"))));
        output.push_back(action_bar(" " + std::string(tr("about.star")) + "  ·  " +
                                        std::string(tr("about.star_url")) + " ",
                                    size.width));

        const int capacity = page_capacity(height, 4);
        const auto visible = static_cast<std::size_t>(capacity);
        const auto total = lines_.size();
        const auto max_offset = total > visible ? total - visible : 0;
        offset_ = std::min(offset_, max_offset);

        std::vector<Element> body;
        for (std::size_t index = offset_; index < total && index - offset_ < visible; ++index) {
            const auto& line = lines_[index];
            if (line.kind == AboutLine::Kind::section) {
                body.push_back(section_bar(line.label, size.width));
            } else if (line.kind == AboutLine::Kind::blank) {
                body.push_back(blank_line());
            } else {
                constexpr int label_width = 13;
                const int value_width = std::max(1, size.width - label_width - 3);
                body.push_back(ftxui::hbox({
                    ftxui::text("  " + padded(line.label, label_width)) | ftxui::bold |
                        fg(ftxui::Color::YellowLight),
                    ftxui::text(elide_text(line.value, value_width, line.keep_tail)) |
                        fg(ftxui::Color::White),
                    ftxui::filler(),
                }));
            }
        }
        output.push_back(flex_rows(std::move(body)));
        output.push_back(footer_line(tr("about.keys")));
        return ftxui::vbox(std::move(output));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (event == Event::Escape || is_char(event, "q") || is_char(event, "A")) {
            return Transition::pop(false);
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                const int capacity = page_capacity(view_size(screen_).height, 4);
                apply_motion(offset_, static_cast<int>(lines_.size()), capacity, motion);
                const auto visible = static_cast<std::size_t>(capacity);
                const auto max_offset = lines_.size() > visible ? lines_.size() - visible : 0;
                offset_ = std::min(offset_, max_offset);
            }
            return {};
        }
        return {};
    }

private:
    ftxui::ScreenInteractive& screen_;
    std::vector<AboutLine> lines_;
    std::size_t offset_ = 0;
    VimState vim_;
};

class ThemePickerScreen final : public Screen {
public:
    explicit ThemePickerScreen(ftxui::ScreenInteractive& screen)
        : screen_(screen), original_choice_(theme_choice()), selected_(theme_choice_index()) {}

    [[nodiscard]] bool is_theme_picker() const override { return true; }

    Element Render() override {
        const auto size = view_size(screen_);
        const int height = size.height;
        if (height <= 0) {
            return ftxui::text("");
        }
        if (height < 7) {
            return ftxui::vbox({footer_notice(tr("common.window_back"))});
        }

        std::vector<Element> lines;
        lines.push_back(header_bar(tr("theme.title")));
        lines.push_back(notice_.empty() ? footer_hint(tr("theme.subtitle")) :
                                          footer_notice(notice_));
        for (std::size_t index = 0; index < kThemeChoices.size(); ++index) {
            const auto choice = kThemeChoices[index];
            std::string text(theme_option_label(choice));
            if (choice == "auto") {
                text += "  (" + trf("theme.auto_detail", theme_label()) + ")";
            }
            lines.push_back(list_row(index == selected_ ? "● " : "  ", "", std::move(text),
                                     index == selected_, ftxui::Color::White,
                                     index == selected_ ? ftxui::Color::Green :
                                                          ftxui::Color::GrayDark));
        }
        lines.push_back(ftxui::filler());
        lines.push_back(footer_line(tr("theme.keys")));
        return ftxui::vbox(std::move(lines));
    }

    Transition OnEvent(const Event& event) override {
        if (event == Event::Custom) {
            return {};
        }
        if (event == Event::Escape || event == Event::F3 || is_char(event, "q") ||
            is_char(event, "T")) {
            set_theme(original_choice_);
            return Transition::pop(false);
        }
        if (event == Event::F2) {
            selected_ = (selected_ + 1) % kThemeChoices.size();
            preview();
            return {};
        }
        auto motion = vim_.feed(event);
        if (motion.handled) {
            if (motion.kind != VimState::Kind::none) {
                apply_motion(selected_, static_cast<int>(kThemeChoices.size()), 4, motion);
                preview();
            }
            return {};
        }
        if (event == Event::Return) {
            set_theme(kThemeChoices[selected_]);
            return Transition::pop(false);
        }
        if (is_char(event, "s")) {
            set_theme(kThemeChoices[selected_]);
            auto settings = load_settings(settings_path());
            settings.theme = std::string(kThemeChoices[selected_]);
            if (save_settings(settings, settings_path())) {
                return Transition::pop(false);
            }
            notice_ = tr("theme.save_failed");
        }
        return {};
    }

private:
    void preview() {
        set_theme(kThemeChoices[selected_]);
    }

    ftxui::ScreenInteractive& screen_;
    std::string original_choice_;
    std::size_t selected_ = 1;
    std::string notice_;
    VimState vim_;
};

class App {
public:
    explicit App(ftxui::ScreenInteractive& screen) : screen_(screen) {}

    void start(std::unique_ptr<Screen> initial) {
        stack_.push_back(std::move(initial));
        bool resumed = false;
        auto renderer = ftxui::Renderer([this, &resumed] {
            if (!resumed) {
                // FTXUI installs its task sender inside Loop(); starting the
                // initial scan from the first render guarantees completion
                // events are not posted into a not-yet-running loop.
                resumed = true;
                stack_.back()->OnResume(false);
            }
            return stack_.back()->Render();
        });
        auto root = renderer | ftxui::CatchEvent([this](Event event) {
            if (stack_.empty()) {
                return true;
            }
            if (event == Event::F2 && !stack_.back()->is_theme_picker()) {
                cycle_theme();
                screen_.PostEvent(Event::Custom);
                return true;
            }
            if (event == Event::F3 ||
                (is_char(event, "T") && stack_.back()->can_open_help())) {
                if (!stack_.back()->is_theme_picker()) {
                    open_theme_picker();
                    return true;
                }
            }
            if (!stack_.back()->is_help()) {
                if (event == Event::F1) {
                    open_help();
                    return true;
                }
                if (is_char(event, "?") && stack_.back()->can_open_help()) {
                    open_help();
                    return true;
                }
            }
            if (is_char(event, "A") && !stack_.back()->is_about() &&
                (stack_.back()->can_open_help() || stack_.back()->is_help())) {
                open_about();
                return true;
            }
            auto transition = stack_.back()->OnEvent(event);
            apply(std::move(transition));
            return true;
        });
        try {
            screen_.Loop(root);
        } catch (...) {
            stack_.clear();
            throw;
        }
        // Stop screen workers before the caller's source list goes away.
        stack_.clear();
    }

private:
    void open_help() {
        stack_.back()->OnPause();
        stack_.push_back(std::make_unique<HelpScreen>(screen_));
        stack_.back()->OnResume(false);
    }

    void open_about() {
        stack_.back()->OnPause();
        stack_.push_back(std::make_unique<AboutScreen>(screen_));
        stack_.back()->OnResume(false);
    }

    void open_theme_picker() {
        stack_.back()->OnPause();
        stack_.push_back(std::make_unique<ThemePickerScreen>(screen_));
        stack_.back()->OnResume(false);
    }

    void apply(Transition transition) {
        switch (transition.kind) {
        case Transition::Kind::none:
            break;
        case Transition::Kind::quit:
            screen_.Exit();
            break;
        case Transition::Kind::push:
            stack_.back()->OnPause();
            stack_.push_back(std::move(transition.next));
            stack_.back()->OnResume(false);
            break;
        case Transition::Kind::pop:
            if (stack_.size() <= 1) {
                screen_.Exit();
                break;
            }
            stack_.pop_back();
            stack_.back()->OnResume(transition.refresh_parent);
            // Let a screen that kept a background scan running while another
            // screen was open consume its completion.
            screen_.PostEvent(Event::Custom);
            break;
        }
    }

    ftxui::ScreenInteractive& screen_;
    std::vector<std::unique_ptr<Screen>> stack_;
};

}  // namespace

int run_ftxui(const std::optional<std::filesystem::path>& directory, std::string_view theme_name) {
    if (!set_theme(theme_name)) {
        throw std::invalid_argument(tr("tui.bad_theme"));
    }
    auto screen = ftxui::ScreenInteractive::Fullscreen();
    screen.TrackMouse(false);

    std::vector<DiskSource> sources;
    if (directory) {
        sources.push_back({DiskCategory::directory, *directory});
    } else {
        sources = discover_disk_sources();
    }

    // Declare the app after the sources so workers are joined while the
    // referenced source list is still alive.
    App app(screen);
    if (directory) {
        app.start(std::make_unique<BrowseScreen>(screen, sources, 0, false));
    } else {
        app.start(std::make_unique<OverviewScreen>(screen, sources));
    }
    return 0;
}

}  // namespace preen::tui
