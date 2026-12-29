// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "common/common_types.h"
#include "video_core/direct_nvn/direct_nvn_runtime.h"
#include "video_core/direct_nvn/guest_abi.h"

namespace Core {
class System;
namespace Memory {
class Memory;
}
} // namespace Core

namespace Vulkan {
class Device;
class MemoryAllocator;
} // namespace Vulkan

namespace VideoCore::DirectNvn {

/// Returns true when Direct NVN is opted in via Settings::values.direct_nvn or DEKUBI_DIRECT_NVN=1.
[[nodiscard]] bool IsDirectNvnEnabled() noexcept;

/// Safe page-walked GuestMemoryView over Core::Memory::Memory.
/// Never assumes contiguous host pointers across guest 4 KiB pages.
class CoreMemoryGuestView final : public GuestMemoryView {
public:
    explicit CoreMemoryGuestView(Core::Memory::Memory& memory);

    bool ReadBytes(u64 vaddr, void* dst, std::size_t size) const override;
    const u8* TryGetSpan(u64 vaddr, std::size_t size) const override;
    bool WriteBytes(u64 vaddr, const void* src, std::size_t size) override;

private:
    Core::Memory::Memory& m_memory;
};

/// Opt-in Direct NVN session adapter co-hosted inside the emulator when Settings::values.direct_nvn
/// is enabled. Leaves the default LLE GPU renderer completely untouched when disabled.
///
/// Lifetime & synchronization contract when co-hosted with RendererVulkan:
/// 1. DirectNvnSession must be destroyed strictly BEFORE gpu_core / RendererVulkan shutdown.
/// 2. Multi-core guest traps are serialized via m_trap_mutex; when Direct NVN owns presentation,
///    RendererVulkan::Composite/scheduler must not concurrently submit to Device::GetGraphicsQueue.
class DirectNvnSession {
public:
    static constexpr u64 kDefaultTrampolineBase = 0x7F'F000'0000ULL;

    DirectNvnSession(const Vulkan::Device& device, Vulkan::MemoryAllocator& allocator,
                     u64 trampoline_base = kDefaultTrampolineBase,
                     std::mutex* submit_mutex = nullptr);

    /// Scans loaded NSO modules for `nvnBootstrapLoader` (and `nvnBootstrapLoaderInternal`) via
    /// Core::Symbols::GetSymbols, hooking all found bootstrap addresses.
    bool FindAndHookBootstrapLoaders(Core::System& system);
    static std::optional<u64> FindBootstrapLoaderInProcess(Core::System& system);

    void SetBootstrapLoaderAddress(u64 vaddr) noexcept { m_bootstrap_vaddr = vaddr; }
    void SetBootstrapInternalAddress(u64 vaddr) noexcept { m_bootstrap_internal_vaddr = vaddr; }
    u64 BootstrapLoaderAddress() const noexcept { return m_bootstrap_vaddr; }

    /// Returns synthetic ARM64 instruction for trampoline/bootstrap addresses without touching
    /// guest RAM (zero ASLR collision).
    std::optional<u32> ReadCodeOverride(u64 vaddr) const noexcept;

    bool DispatchTrap(u64 pc, GuestRegisters& regs, Core::Memory::Memory& memory);

    TrampolineTable& Trampolines() noexcept { return m_table; }
    DirectNvnRuntime& Runtime() noexcept { return m_runtime; }

private:
    bool DispatchTrapLocked(u64 pc, bool is_bootstrap, GuestRegisters& regs,
                            CoreMemoryGuestView& view);

    std::mutex m_trap_mutex;
    u64 m_bootstrap_vaddr = 0;
    u64 m_bootstrap_internal_vaddr = 0;
    DirectNvnRuntime m_runtime;
    TrampolineTable m_table;
    GuestAbiDispatcher m_dispatcher;
};

} // namespace VideoCore::DirectNvn
