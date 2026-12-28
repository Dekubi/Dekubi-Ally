// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <limits>

#include "common/common_types.h"

namespace VideoCommon {

// A bounded variant of Lichii's learned read-back pages. Remember the page number, never a
// buffer, a GPU tick or guest data. A collision only costs a prediction. The normal read path
// is authoritative whether the prediction succeeds, expires or misses.
class ReadbackHistory {
public:
    static constexpr size_t Capacity = 512;
    static constexpr u64 Lifetime = 128;
    static constexpr u32 Budget = 32;

    void Remember(u64 page, u64 last_read) {
        slots[page % Capacity] = {page, last_read};
    }

    // A rotating output may be idle for longer than the usual preflush mark. Give it just
    // one extra copy on reuse. A page repurposed for a busy buffer must not stay armed.
    [[nodiscard]] bool Take(u64 page, u64 frame) {
        auto& slot = slots[page % Capacity];
        if (slot.page != page) {
            return false;
        }
        slot.page = Empty;
        if (frame - slot.last_read >= Lifetime) {
            return false;
        }
        if (frame != budget_frame) {
            budget_frame = frame;
            copies = 0;
        }
        if (copies == Budget) {
            return false;
        }
        ++copies;
        return true;
    }

private:
    static constexpr u64 Empty = std::numeric_limits<u64>::max();
    struct Slot {
        u64 page{Empty};
        u64 last_read{};
    };
    std::array<Slot, Capacity> slots{};
    u64 budget_frame{};
    u32 copies{};
};

} // namespace VideoCommon
