#include "preen/i18n.hpp"

#include <cstdlib>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <toml++/toml.hpp>

namespace preen {
namespace {

namespace fs = std::filesystem;
using Messages = std::map<std::string, std::string, std::less<>>;

struct Catalog {
    std::string language = "en";
    Messages messages;
};

std::optional<std::string> language_override;

std::string normalize_language(std::string_view raw) {
    std::string language;
    for (char ch : raw) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) {
            return "en";
        }
        language += ch;
    }
    if (language.empty() || language.starts_with('-') || language.ends_with('-') ||
        language.find("--") != language.npos) {
        return "en";
    }
    return language;
}

std::string requested_language() {
    if (language_override) {
        return normalize_language(*language_override);
    }
    const auto* raw = std::getenv("PREEN_LANG");
    if (raw == nullptr || *raw == '\0') {
        return "en";
    }
    return normalize_language(raw);
}

void load_messages(Catalog& catalog, const fs::path& file, const std::string& locale) {
    const auto translations = toml::parse_file(file.native());
    for (const auto& [key, node] : translations) {
        const auto text = node.value_exact<std::string>();
        if (!text || text->empty() || text->find('\0') != text->npos) {
            throw std::runtime_error("Invalid translation " + std::string(key.str()) +
                                     " in " + file.native());
        }
        catalog.messages.insert_or_assign(std::string(key.str()), *text);
    }
    catalog.language = locale;
}

fs::path i18n_directory() {
    if (const auto* override_dir = std::getenv("PREEN_I18N_DIR");
        override_dir != nullptr && *override_dir != '\0') {
        return override_dir;
    }
#ifdef PREEN_SOURCE_I18N_DIR
    // Prefer the checkout for build-tree runs, but keep installed binaries
    // working when the source tree is no longer present.
    std::error_code source_error;
    if (fs::is_directory(PREEN_SOURCE_I18N_DIR, source_error)) {
        return PREEN_SOURCE_I18N_DIR;
    }
#endif
    return PREEN_I18N_DIR;
}

const Catalog& messages() {
    static const auto active = [] {
        const fs::path directory = i18n_directory();
        Catalog catalog;
        load_messages(catalog, directory / "en.toml", "en");

        const auto locale = requested_language();
        const auto load_if_present = [&](const std::string& tag) {
            const auto file = directory / (tag + ".toml");
            if (tag != "en" && fs::is_regular_file(file)) {
                load_messages(catalog, file, tag);
            }
        };
        for (auto separator = locale.find('-'); separator != locale.npos;
             separator = locale.find('-', separator + 1)) {
            load_if_present(locale.substr(0, separator));
        }
        load_if_present(locale);
        return catalog;
    }();
    return active;
}

}  // namespace

void set_ui_language(std::string_view language) {
    language_override = std::string(language);
}

std::string_view ui_language() {
    return messages().language;
}

const std::string& tr(std::string_view key) {
    const auto& catalog = messages().messages;
    const auto entry = catalog.find(key);
    if (entry == catalog.end()) {
        throw std::logic_error("Unknown message key " + std::string(key));
    }
    return entry->second;
}

}  // namespace preen
