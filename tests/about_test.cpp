#include "preen/about.hpp"
#include "preen/i18n.hpp"
#include "preen/version.hpp"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

const preen::AboutField* find_field(const preen::AboutSection& section, const std::string& label) {
    for (const auto& field : section.fields) {
        if (field.label == label) {
            return &field;
        }
    }
    return nullptr;
}

}  // namespace

int main() {
    try {
        preen::set_ui_language("en");
        const auto sections = preen::about_sections();
        require(sections.size() == 2, "about page should have two sections");
        require(sections[0].title == "Application", "first section should be Application");
        require(sections[1].title == "Files", "second section should be Files");

        const auto* version = find_field(sections[0], "Version");
        require(version != nullptr && version->value == preen::version,
                "about page should show the build version");
        const auto* license = find_field(sections[0], "License");
        require(license != nullptr && license->value == "MIT",
                "about page should show the MIT license");
        const auto* project = find_field(sections[0], "Project");
        require(project != nullptr &&
                    project->value == "https://github.com/storm-1614/preen",
                "about page should link the project repository");

        const auto* rules = find_field(sections[1], "Rules");
        require(rules != nullptr && !rules->value.empty() && rules->keep_tail,
                "about page should show the rules directory");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
