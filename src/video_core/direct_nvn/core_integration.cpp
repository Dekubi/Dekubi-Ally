// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "video_core/direct_nvn/core_integration.h"

#include <chrono>
#include <cstdlib>
#include <thread>
#include <exception>
#include <limits>
#include <map>

#include "common/logging.h"
#include "common/settings.h"
#include "core/arm/symbols.h"
#include "core/core.h"
#include "core/hle/kernel/k_process.h"
#include "core/loader/loader.h"
#include "core/memory.h"

namespace VideoCore::DirectNvn {

bool IsDirectNvnEnabled() noexcept {
    if (Settings::values.direct_nvn.GetValue()) {
        return true;
    }
    const char* env = std::getenv("DEKUBI_DIRECT_NVN");
    return env != nullptr && env[0] == '1';
}

CoreMemoryGuestView::CoreMemoryGuestView(Core::Memory::Memory& memory) : m_memory{memory} {}

const u8* CoreMemoryGuestView::TryGetSpan(u64 vaddr, std::size_t size) const {
    return m_memory.IsValidVirtualAddressRange(vaddr, size) ? m_memory.GetSpan(vaddr, size)
                                                            : nullptr;
}

bool CoreMemoryGuestView::ReadBytes(u64 vaddr, void* dst, std::size_t size) const {
    if (size == 0) {
        return true;
    }
    if (dst == nullptr || size > (std::numeric_limits<u64>::max)() - vaddr) {
        return false;
    }
    if (!m_memory.IsValidVirtualAddressRange(vaddr, size)) {
        return false;
    }
    return m_memory.ReadBlockUnsafe(vaddr, dst, size);
}

bool CoreMemoryGuestView::WriteBytes(u64 vaddr, const void* src, std::size_t size) {
    if (size == 0) {
        return true;
    }
    if (src == nullptr || size > (std::numeric_limits<u64>::max)() - vaddr) {
        return false;
    }
    if (!m_memory.IsValidVirtualAddressRange(vaddr, size)) {
        return false;
    }
    return m_memory.WriteBlockUnsafe(vaddr, src, size);
}

DirectNvnSession::DirectNvnSession(const Vulkan::Device& device,
                                   Vulkan::MemoryAllocator& allocator, u64 trampoline_base,
                                   std::mutex* submit_mutex)
    : m_runtime{device, allocator, submit_mutex}, m_table{trampoline_base}, m_dispatcher{m_table} {
    if (const char* diag = std::getenv("DEKUBI_DIRECT_NVN_DIAG_TRAPS");
        diag != nullptr && diag[0] == '1') {
        m_table.EnableDiagTraps(true);
        LOG_WARNING(Render_Vulkan,
                    "DirectNVN: diagnostic unimplemented-proc trap mode enabled (non-production)");
    }
    if (const char* trace = std::getenv("DEKUBI_DIRECT_NVN_TRACE");
        trace != nullptr && trace[0] >= '1' && trace[0] <= '9') {
        // 1 traces from the start, a larger number from that many presented frames on.
        const u64 after = std::strtoull(trace, nullptr, 10);
        m_dispatcher.EnableCallTrace(true, after > 1 ? after : 0);
        LOG_INFO(Render_Vulkan, "DirectNVN: call trace logging enabled");
    }
}

bool DirectNvnSession::FindAndHookBootstrapLoaders(Core::System& system) {
    auto* process = system.ApplicationProcess();
    if (process == nullptr || !process->Is64Bit()) {
        return false;
    }
    std::map<VAddr, std::string> modules;
    if (system.GetAppLoader().ReadNSOModules(modules) != Loader::ResultStatus::Success) {
        return false;
    }
    auto& memory = system.ApplicationMemory();
    bool found_any = false;
    for (const auto& [base, name] : modules) {
        const auto syms = Core::Symbols::GetSymbols(base, memory, true);
        LOG_INFO(Render_Vulkan, "DirectNVN: scanned NSO '{}' at {:#x} ({} dynamic symbols)", name,
                 base, syms.size());
        if (const auto it = syms.find("nvnBootstrapLoader");
            it != syms.end() && it->second.first != 0) {
            m_bootstrap_vaddr = base + it->second.first;
            found_any = true;
            LOG_INFO(Render_Vulkan, "DirectNVN: found nvnBootstrapLoader in '{}' at {:#x}", name,
                     m_bootstrap_vaddr);
        }
        if (const auto it = syms.find("nvnBootstrapLoaderInternal");
            it != syms.end() && it->second.first != 0) {
            m_bootstrap_internal_vaddr = base + it->second.first;
            found_any = true;
            LOG_INFO(Render_Vulkan,
                     "DirectNVN: found nvnBootstrapLoaderInternal in '{}' at {:#x}", name,
                     m_bootstrap_internal_vaddr);
        }
        // Diagnostic: inspect game modules (main/subsdk*) for graphics API symbols (nvn/vk/gfx)
        if (name != "sdk" && name != "rtld") {
            u32 logged = 0;
            for (const auto& [sym_name, sym_info] : syms) {
                if (sym_name.find("nvn") != std::string::npos ||
                    sym_name.find("NVN") != std::string::npos ||
                    sym_name.find("vkCreate") != std::string::npos ||
                    sym_name.find("vkGet") != std::string::npos) {
                    if (logged < 20) {
                        LOG_INFO(Render_Vulkan, "DirectNVN: app gfx symbol in '{}': '{}' +{:#x}",
                                 name, sym_name, sym_info.first);
                    }
                    ++logged;
                }
            }
        }
    }
    return found_any;
}

std::optional<u64> DirectNvnSession::FindBootstrapLoaderInProcess(Core::System& system) {
    auto* process = system.ApplicationProcess();
    if (process == nullptr || !process->Is64Bit()) {
        return std::nullopt;
    }
    std::map<VAddr, std::string> modules;
    if (system.GetAppLoader().ReadNSOModules(modules) != Loader::ResultStatus::Success) {
        return std::nullopt;
    }
    auto& memory = system.ApplicationMemory();
    for (const auto& [base, name] : modules) {
        const auto syms = Core::Symbols::GetSymbols(base, memory, true);
        const auto it = syms.find("nvnBootstrapLoader");
        if (it != syms.end() && it->second.first != 0) {
            return base + it->second.first;
        }
    }
    return std::nullopt;
}

std::optional<u32> DirectNvnSession::ReadCodeOverride(u64 vaddr) const noexcept {
    if ((m_bootstrap_vaddr != 0 && vaddr == m_bootstrap_vaddr) ||
        (m_bootstrap_internal_vaddr != 0 && vaddr == m_bootstrap_internal_vaddr)) {
        return TrampolineTable::kBrkInstruction;
    }
    if (m_table.ContainsAny(vaddr)) {
        const u64 offset = vaddr - m_table.BaseAddress();
        if ((offset % TrampolineTable::kSlotStride) == 0) {
            return TrampolineTable::kBrkInstruction;
        }
        if ((offset % TrampolineTable::kSlotStride) == 4) {
            return TrampolineTable::kRetInstruction;
        }
    }
    return std::nullopt;
}

bool DirectNvnSession::DispatchTrap(u64 pc, GuestRegisters& regs, Core::Memory::Memory& memory) {
    const bool is_bootstrap =
        (m_bootstrap_vaddr != 0 && pc == m_bootstrap_vaddr) ||
        (m_bootstrap_internal_vaddr != 0 && pc == m_bootstrap_internal_vaddr);
    if (!is_bootstrap && !m_table.ContainsAny(pc)) {
        return false;
    }
    CoreMemoryGuestView view{memory};
    // An exception here would unwind through the JIT and abort the emulator.
    try {
        std::chrono::steady_clock::time_point present_time{};
        bool handled = false;
        {
            std::scoped_lock lock{m_trap_mutex};
            handled = DispatchTrapLocked(pc, is_bootstrap, regs, view);
            present_time = m_runtime.TakePresentTime();
        }
        // Other guest threads keep calling NVN while the presenting one waits for its interval.
        if (present_time > std::chrono::steady_clock::now()) {
            std::this_thread::sleep_until(present_time);
        }
        return handled;
    } catch (const std::exception& ex) {
        LOG_CRITICAL(Render_Vulkan, "DirectNVN: {} failed: {}",
                     TrampolineTable::ProcName(m_table.ProcIdFromPC(pc)), ex.what());
        regs.SetX(0, 0);
        regs.SetPC(regs.GetX(30));
        return true;
    }
}

bool DirectNvnSession::DispatchTrapLocked(u64 pc, bool is_bootstrap, GuestRegisters& regs,
                                          CoreMemoryGuestView& view) {
    if (is_bootstrap) {
        if (pc == m_bootstrap_internal_vaddr) {
            LOG_INFO(Render_Vulkan,
                     "DirectNVN: trapped nvnBootstrapLoaderInternal at {:#x} (x0={:#x})", pc,
                     regs.GetX(0));
        }
        return m_dispatcher.DispatchProc(ProcId::BootstrapLoader, regs, view, m_runtime);
    }
    return m_dispatcher.DispatchAtPC(pc, regs, view, m_runtime);
}

} // namespace VideoCore::DirectNvn
