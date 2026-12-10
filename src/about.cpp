#include "preen/about.hpp"

#include "preen/cleanup_rules.hpp"
#include "preen/i18n.hpp"
#include "preen/settings.hpp"
#include "preen/version.hpp"

#include <string>
#include <utility>
#include <vector>

namespace preen {

std::vector<AboutSection> about_sections() {
    std::vector<AboutSection> sections;

    AboutSection application{std::string(tr("about.section.application")), {}};
    application.fields.push_back({std::string(tr("about.version")), std::string(version)});
    if (!revision.empty()) {
        application.fields.push_back({std::string(tr("about.revision")), std::string(revision)});
    }
    application.fields.push_back({std::string(tr("about.license")), "MIT"});
    application.fields.push_back(
        {std::string(tr("about.project")), "https://github.com/storm-1614/preen"});
    sections.push_back(std::move(application));

    AboutSection files{std::string(tr("about.section.files")), {}};
    if (const auto path = settings_path(); !path.empty()) {
        files.fields.push_back({std::string(tr("about.config")), path.native(), true});
    }
    files.fields.push_back(
        {std::string(tr("about.rules")), default_rules_directory().native(), true});
    sections.push_back(std::move(files));

    return sections;
}

}  // namespace preen
