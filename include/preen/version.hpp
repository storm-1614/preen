#pragma once

#include <string>
#include <string_view>

// Version metadata is injected by CMake from the project version, release suffix, and
// the Git revision recorded at configure time. The fallbacks keep the header
// usable by tooling that compiles a translation unit outside CMake.
#ifndef PREEN_VERSION
#define PREEN_VERSION "0.0.0"
#endif
#ifndef PREEN_GIT_REVISION
#define PREEN_GIT_REVISION ""
#endif

namespace preen {

inline constexpr std::string_view version = PREEN_VERSION;
inline constexpr std::string_view revision = PREEN_GIT_REVISION;

// One-line identity printed by `preen -v` / `preen --version`. Keep this
// language-neutral and stable: scripts parse it.
[[nodiscard]] inline std::string version_line() {
    std::string line = "preen ";
    line += version;
    return line;
}

}  // namespace preen
