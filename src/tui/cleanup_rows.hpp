#pragma once

#include "preen/cache_cleanup.hpp"

#include <cstdint>
#include <filesystem>
#include <iterator>
#include <map>
#include <vector>

namespace preen::ui {

struct CandidateRow {
    std::filesystem::path name;
    bool folder = false;
    bool directory = false;
    std::vector<std::size_t> members;
    std::uint64_t bytes = 0;
};

inline std::vector<CandidateRow> rows_in(const std::vector<CleanupCandidate>& candidates,
                                         const std::filesystem::path& folder) {
    std::map<std::filesystem::path, CandidateRow> by_name;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto relative = candidates[i].relative_path.lexically_relative(folder);
        if (relative.empty() || *relative.begin() == "..") {
            continue;
        }
        const auto name = *relative.begin();
        auto& row = by_name[name];
        row.folder = std::next(relative.begin()) != relative.end();
        row.directory = row.directory || candidates[i].directory;
        row.members.push_back(i);
        row.bytes += candidates[i].estimated_bytes;
    }
    std::vector<CandidateRow> rows;
    for (auto& [name, row] : by_name) {
        row.name = name;
        rows.push_back(std::move(row));
    }
    return rows;
}

}  // namespace preen::ui
