#pragma once

#include "preen/log_cleanup.hpp"

namespace preen {

ClipseImagePlan preview_clipse_images(const std::filesystem::path& folder, unsigned retention_days,
                                     std::time_t now);
CleanupReport clean_clipse_images(const std::filesystem::path& folder, const ClipseImagePlan& plan,
                                  std::time_t now, std::string& error);

}  // namespace preen
