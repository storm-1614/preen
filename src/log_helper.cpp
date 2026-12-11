#include "preen/cleanup_rules.hpp"
#include "preen/i18n.hpp"
#include "preen/log_cleanup.hpp"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;

bool under_var_log(const fs::path& root) {
    std::error_code error;
    const auto canonical = fs::weakly_canonical(root, error);
    if (error) {
        return false;
    }
    const auto relative = canonical.lexically_relative("/var/log");
    if (relative.empty() || *relative.begin() == "..") {
        return false;
    }
    return true;
}

std::optional<unsigned> parse_days(std::string_view text) {
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

int usage() {
    std::cerr << preen::tr("log.helper_usage") << '\n';
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace preen;

    bool truncate = false;
    std::optional<std::string> rule_id;
    std::optional<fs::path> file;
    std::optional<unsigned> days;
    std::optional<fs::path> rules_directory;

    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        const auto next = [&]() -> const char* {
            if (index + 1 >= argc) {
                return nullptr;
            }
            return argv[++index];
        };
        if (argument == "--truncate") {
            truncate = true;
        } else if (argument == "--rule") {
            const auto* value = next();
            if (value == nullptr) {
                return usage();
            }
            rule_id = value;
        } else if (argument == "--file") {
            const auto* value = next();
            if (value == nullptr) {
                return usage();
            }
            file = fs::path(value);
        } else if (argument == "--days") {
            const auto* value = next();
            if (value == nullptr) {
                return usage();
            }
            days = parse_days(value);
            if (!days) {
                return usage();
            }
        } else if (argument == "--rules-dir") {
            const auto* value = next();
            if (value == nullptr) {
                return usage();
            }
            rules_directory = fs::path(value);
        } else {
            return usage();
        }
    }

    if (!truncate || !rule_id || !file || !days || !rules_directory) {
        return usage();
    }

    try {
        const auto rules = load_cleanup_rules(*rules_directory);
        const auto found = std::ranges::find_if(rules.logs, [&](const auto& rule) {
            return rule.id == *rule_id;
        });
        if (found == rules.logs.end()) {
            std::cerr << trf("log.helper_unknown_rule", *rule_id) << '\n';
            return 1;
        }
        if (found->user_config || !under_var_log(found->root)) {
            std::cerr << trf("log.helper_outside_root", found->root.native()) << '\n';
            return 1;
        }

        std::string match_error;
        if (!log_file_matches_rule(*found, *file, match_error)) {
            std::cerr << trf("log.file_error", file->native(), match_error) << '\n';
            return 1;
        }

        const auto result = truncate_log_file(*file, *found, *days);
        if (!result.error.empty()) {
            std::cerr << trf("log.file_error", file->native(), result.error) << '\n';
            return 1;
        }
        std::cout << "removed=" << result.removed_bytes << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
