#pragma once

#include "preen/scan.hpp"

#include <ctime>
#include <memory>
#include <optional>
#include <span>

namespace preen {

enum class TrashAction { restore, erase };

struct TrashItem {
    std::filesystem::path name;
    std::filesystem::path original;
    std::string deletion_date;
    std::optional<std::time_t> deleted_at;
    std::uint64_t allocated_bytes = 0;
};

struct TrashOutcome {
    std::filesystem::path name;
    std::error_code error;
    std::filesystem::path retained_path;
    bool changed = false;
};

namespace detail { struct TrashSnapshot; }

class TrashPlan {
public:
    [[nodiscard]] const std::vector<TrashItem>& items() const noexcept { return items_; }
    [[nodiscard]] const std::vector<ScanIssue>& issues() const noexcept { return issues_; }

private:
    std::vector<TrashItem> items_;
    std::vector<ScanIssue> issues_;
    std::shared_ptr<const detail::TrashSnapshot> snapshot_;

    friend TrashPlan preview_trash(const std::filesystem::path&);
    friend std::vector<TrashOutcome> apply_trash(const TrashPlan&, TrashAction, std::span<const std::size_t>);
};

[[nodiscard]] TrashPlan preview_trash(const std::filesystem::path& trash_root);
[[nodiscard]] std::vector<std::size_t> trash_older_than(const TrashPlan& plan, unsigned days,
                                                        std::time_t now = std::time(nullptr));
[[nodiscard]] std::vector<TrashOutcome> apply_trash(const TrashPlan& plan, TrashAction action,
                                                   std::span<const std::size_t> selected);

}  // namespace preen
