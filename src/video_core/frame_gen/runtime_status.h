// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace VideoCore::FrameGen {
// Render-thread selection, read by the status bar and overlay.
enum class Backend : std::uint8_t { Inactive, Lsfg, OpticalFlow, FidelityFX, XeFG, DlssG };
inline std::atomic<Backend> active_backend{Backend::Inactive};

// Count presents accepted by the Vulkan queue. This deliberately does not estimate
// displayed FPS by multiplying the guest rate by the configured interpolation factor.
struct Rates {
    float real{};
    float generated{};
};
inline std::atomic<Rates> queued_rates{};

class PresentCounter {
public:
    using Clock = std::chrono::steady_clock;

    void Record(bool generated, Clock::time_point now) {
        const auto interval = now - start;
        if (start == Clock::time_point{} || interval > std::chrono::seconds{2}) {
            Reset();
            start = now;
            return;
        }
        ++(generated ? extra : real);
        if (interval >= std::chrono::seconds{1}) {
            const float seconds = std::chrono::duration<float>(interval).count();
            queued_rates.store({static_cast<float>(real) / seconds,
                                static_cast<float>(extra) / seconds},
                               std::memory_order_relaxed);
            start = now;
            real = extra = 0;
        }
    }

    void Reset() {
        real = extra = 0;
        start = {};
        queued_rates.store(Rates{}, std::memory_order_relaxed);
    }

private:
    Clock::time_point start{};
    std::uint32_t real{};
    std::uint32_t extra{};
};
} // namespace VideoCore::FrameGen
