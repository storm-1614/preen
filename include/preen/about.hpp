#pragma once

#include <string>
#include <vector>

namespace preen {

// One label/value row on the About page. `keep_tail` asks the frontend to
// elide long paths from the left so the meaningful end stays visible.
struct AboutField {
    std::string label;
    std::string value;
    bool keep_tail = false;
};

struct AboutSection {
    std::string title;
    std::vector<AboutField> fields;
};

// Localized About-page content shared by the terminal frontends. Values are
// resolved when this is called so a language change is reflected the next time
// the page opens.
[[nodiscard]] std::vector<AboutSection> about_sections();

}  // namespace preen
