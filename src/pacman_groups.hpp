#pragma once

#include "preen/pacman_cleanup.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace preen::ui {

struct PackageGroup {
    std::string name;
    std::uint64_t estimated_bytes = 0;
    std::vector<std::size_t> archives;
};

inline std::vector<PackageGroup> package_groups(const PacmanPlan& plan) {
    std::map<std::string, PackageGroup> by_name;
    for (std::size_t i = 0; i < plan.candidates.size(); ++i) {
        const auto& candidate = plan.candidates[i];
        auto& group = by_name[candidate.package];
        group.estimated_bytes += candidate.estimated_bytes;
        group.archives.push_back(i);
    }
    std::vector<PackageGroup> groups;
    for (auto& [name, group] : by_name) {
        group.name = name;
        groups.push_back(std::move(group));
    }
    return groups;
}

}  // namespace preen::ui
