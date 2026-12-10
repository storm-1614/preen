#include "preen/cache_cleanup.hpp"
#include "preen/i18n.hpp"
#include "preen/settings.hpp"
#include "preen/version.hpp"
#include "tui_run.hpp"

#include <algorithm>
#include <cctype>
#include <clocale>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;
using preen::tr;

enum class Frontend { ncurses, ftxui };

#ifdef PREEN_HAVE_FTXUI
constexpr Frontend kDefaultFrontend = Frontend::ftxui;
#else
constexpr Frontend kDefaultFrontend = Frontend::ncurses;
#endif

struct Options {
    Frontend frontend = kDefaultFrontend;
    std::optional<fs::path> directory;
    std::string theme = "dark";
    bool help = false;
};

// Version output must not depend on user settings or translation catalogs, so
// answer it before either is loaded. `--` ends option parsing.
bool print_version_if_requested(int argc, char** argv) {
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--") {
            break;
        }
        if (argument == "--version" || argument == "-v") {
            std::cout << preen::version_line() << '\n';
            return true;
        }
    }
    return false;
}

std::string folded(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return result;
}

bool known_theme(std::string_view name) {
    const auto value = folded(name);
    return value == "auto" || value == "dark" || value == "light" || value == "mono" ||
           value == "default";
}

std::optional<Frontend> frontend_from(std::string_view name) {
    const auto value = folded(name);
    if (value == "ftxui") {
        return Frontend::ftxui;
    }
    if (value == "default") {
        return kDefaultFrontend;
    }
    if (value == "ncurses" || value == "curses") {
        return Frontend::ncurses;
    }
    return std::nullopt;
}

Options parse_options(int argc, char** argv, const preen::UserSettings& settings) {
    Options options;
    if (const auto frontend = frontend_from(settings.frontend)) {
        options.frontend = *frontend;
    }
    if (!settings.theme.empty()) {
        options.theme = settings.theme;
    }
    bool explicit_frontend = false;
    bool explicit_theme = false;
    bool positional_only = false;

    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (!positional_only && argument == "--") {
            positional_only = true;
        } else if (!positional_only && (argument == "--help" || argument == "-h")) {
            options.help = true;
        } else if (!positional_only && (argument == "--ftxui" || argument == "--preview")) {
            options.frontend = Frontend::ftxui;
            explicit_frontend = true;
        } else if (!positional_only && argument.starts_with("--theme=")) {
            options.theme = std::string(argument.substr(8));
            explicit_theme = true;
        } else if (!positional_only && argument == "--theme") {
            if (index + 1 >= argc) {
                throw std::invalid_argument(std::string(tr("tui.bad_theme")));
            }
            options.theme = argv[++index];
            explicit_theme = true;
        } else if (!positional_only && argument == "--ncurses") {
            options.frontend = Frontend::ncurses;
            explicit_frontend = true;
        } else if (!positional_only && argument.starts_with("--ui=")) {
            const auto value = frontend_from(argument.substr(5));
            if (!value) {
                throw std::invalid_argument(std::string(tr("tui.bad_frontend")));
            }
            options.frontend = *value;
            explicit_frontend = true;
        } else if (!positional_only && argument == "--ui") {
            if (index + 1 >= argc) {
                throw std::invalid_argument(std::string(tr("tui.bad_frontend")));
            }
            const auto value = frontend_from(argv[++index]);
            if (!value) {
                throw std::invalid_argument(std::string(tr("tui.bad_frontend")));
            }
            options.frontend = *value;
            explicit_frontend = true;
        } else if (!positional_only && argument.starts_with('-')) {
            throw std::invalid_argument(std::string(tr("tui.usage")));
        } else if (options.directory) {
            throw std::invalid_argument(std::string(tr("tui.usage")));
        } else {
            options.directory = fs::path(argument);
        }
    }

    if (!explicit_frontend) {
        if (const auto* value = std::getenv("PREEN_TUI"); value != nullptr) {
            if (const auto frontend = frontend_from(value)) {
                options.frontend = *frontend;
            }
        }
    }
    if (!explicit_theme) {
        if (const auto* value = std::getenv("PREEN_THEME"); value != nullptr && *value != '\0') {
            options.theme = value;
        }
    }
    return options;
}

}  // namespace

int main(int argc, char** argv) {
    if (print_version_if_requested(argc, argv)) {
        return 0;
    }
    std::setlocale(LC_ALL, "");
    try {
        auto settings = preen::load_settings(preen::settings_path());
        if (!known_theme(settings.theme)) {
            settings.theme = "dark";
        }
        const auto* environment_language = std::getenv("PREEN_LANG");
        const std::string requested_language =
            environment_language != nullptr && *environment_language != '\0'
                ? environment_language : settings.language;
        if (!requested_language.empty()) {
            preen::set_ui_language(requested_language);
        }
        preen::set_enabled_rule_ids(settings.rules);

        const auto language = preen::ui_language();
        if (language == "en" || language.starts_with("en-")) {
            std::setlocale(LC_MESSAGES, "C");
        }

        const auto options = parse_options(argc, argv, settings);
        if (options.help) {
            std::cout << tr("tui.usage") << '\n';
#ifdef PREEN_HAVE_FTXUI
            std::cout << tr("tui.default_ftxui") << '\n';
#else
            std::cout << tr("tui.default_ncurses") << '\n';
#endif
            return 0;
        }
        if (!options.directory) {
            (void)preen::default_cleanup_rules();
        }

        if (options.frontend == Frontend::ftxui) {
#ifdef PREEN_HAVE_FTXUI
            return preen::tui::run_ftxui(options.directory, options.theme);
#else
            std::cerr << tr("tui.ftxui_unavailable") << '\n';
            return 2;
#endif
        }
        return preen::tui::run_ncurses(options.directory);
    } catch (const std::invalid_argument& error) {
        std::cerr << error.what() << '\n';
        return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
