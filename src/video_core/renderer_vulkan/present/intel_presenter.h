// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <memory>

namespace Vulkan {
class Device;
class Scheduler;
struct Frame;

namespace Temporal {
/// Windows DXGI owns presentation while this session is active. All methods run on
/// the renderer thread with the ordinary presentation queue drained.
class IntelPresenter {
public:
    IntelPresenter(const Device& device, Scheduler& scheduler);
    ~IntelPresenter();
    bool Ready() const;
    bool Submit(Frame& frame, void* window, bool& consumed);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace Temporal
} // namespace Vulkan
