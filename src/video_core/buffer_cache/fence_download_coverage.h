// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <limits>
#include <optional>
#include <utility>

#include <boost/container/small_vector.hpp>

#include "common/common_types.h"
#include "common/range_sets.inc"

namespace VideoCommon {

// ForEachDownloadRange rounds each query out to tracked pages. Several disjoint writes on
// one page therefore enumerate the same dirty bytes repeatedly. Consume each page once per
// sorted range set. Separate AccumulateFlushes groups need separate cursors, since their
// addresses can go backwards. This cursor must never outlive a single walk under the lock.
class FenceDownloadCursor {
public:
    template <typename Ranges, typename Func>
    void Visit(DAddr begin, u64 size, const Ranges& modified, Func&& visit) {
        if (size == 0) {
            return;
        }
        const DAddr max_addr = (std::numeric_limits<DAddr>::max)();
        const DAddr end = size > max_addr - begin ? max_addr : begin + size;
        const DAddr first = (std::max)(begin, next);
        if (first >= end) {
            return;
        }
        next = end;
        modified.ForEachInRange(first, end - first, std::forward<Func>(visit));
    }

private:
    DAddr next{};
};

// Called under the buffer cache lock after promoting ahead marks. A new write can punch a
// hole in an older download. Waiting on that fence alone would leave part of the read stale.
// Fence order is not address order, and one dirty run can straddle several downloads.
template <typename ModifiedRanges>
[[nodiscard]] std::optional<size_t> CoveringFenceDownload(
    DAddr begin, u64 length, const ModifiedRanges& modified,
    const Common::RangeSet<DAddr>& uncommitted,
    const std::deque<Common::RangeSet<DAddr>>& pending) {
    if (pending.empty() || uncommitted.Intersects(begin, length)) {
        return std::nullopt;
    }
    std::optional<size_t> newest;
    bool complete = true;
    boost::container::small_vector<std::pair<DAddr, DAddr>, 4> spans;
    modified.ForEachInRange(begin, length, [&](DAddr lower, DAddr upper) {
        if (!complete) {
            return;
        }
        spans.clear();
        for (size_t index = 0; index < pending.size(); ++index) {
            pending[index].ForEachInRange(lower, upper - lower, [&](DAddr start, DAddr end) {
                spans.emplace_back(start, end);
                newest = (std::max)(newest.value_or(0), index);
            });
        }
        std::ranges::sort(spans);
        DAddr next = lower;
        for (const auto& [start, end] : spans) {
            if (start > next) {
                break;
            }
            next = (std::max)(next, end);
        }
        complete = next >= upper;
    });
    return complete ? newest : std::nullopt;
}

} // namespace VideoCommon
