#pragma once

#include "preen/command.hpp"

#include <span>
#include <string>

namespace preen {

// Runs an absolute command with an explicit environment. Interactive commands
// inherit the terminal and restore the default SIGINT/SIGQUIT dispositions;
// non-interactive commands capture stdout and stderr.
[[nodiscard]] CommandOutput run_process(std::span<const std::string> arguments, bool interactive,
                                        std::span<const std::string> environment);

}  // namespace preen
