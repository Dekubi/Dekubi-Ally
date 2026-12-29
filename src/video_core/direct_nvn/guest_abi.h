// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/common_types.h"
#include "video_core/direct_nvn/nvn_types.h"

namespace VideoCore::DirectNvn {

class DirectNvnRuntime;

/// Abstract guest virtual memory view.
/// Enforces strict separation between guest VAddr and host pointers: implementations
/// perform safe page-walked reads/writes (never assuming contiguous host backing).
class GuestMemoryView {
public:
    virtual ~GuestMemoryView() = default;

    virtual bool ReadBytes(u64 vaddr, void* dst, std::size_t size) const = 0;
    virtual bool WriteBytes(u64 vaddr, const void* src, std::size_t size) = 0;
    /// The bytes in place, or null when they are not in one piece in host memory.
    virtual const u8* TryGetSpan(u64 vaddr, std::size_t size) const {
        return nullptr;
    }

    template <typename T>
    bool Read(u64 vaddr, T& out) const {
        return ReadBytes(vaddr, &out, sizeof(T));
    }

    template <typename T>
    bool Write(u64 vaddr, const T& value) {
        return WriteBytes(vaddr, &value, sizeof(T));
    }

    std::string ReadCString(u64 vaddr, std::size_t max_len = 256) const;
};

/// Abstract ARM64 AAPCS64 register file view for guest-to-host ABI marshaling.
class GuestRegisters {
public:
    virtual ~GuestRegisters() = default;

    virtual u64 GetX(int index) const = 0;
    virtual void SetX(int index, u64 value) = 0;
    virtual u64 GetSP() const = 0;
    virtual u64 GetPC() const = 0;
    virtual void SetPC(u64 pc) = 0;
    virtual f32 GetF32(int index) const = 0;
    virtual void SetF32(int index, f32 value) = 0;
    virtual f64 GetF64(int index) const = 0;
    virtual void SetF64(int index, f64 value) = 0;
};

/// Synthetic guest-executable ARM64 trampoline table.
/// Each NVN ProcId occupies an 8-byte slot: [BRK #0 (0xD4200000); RET (0xD65F03C0)]
/// (or SVC mode for blocking kernel-context traps).
class TrampolineTable {
public:
    static constexpr u64 kSlotStride = 8;
    static constexpr u32 kBrkInstruction = 0xD4200000U; // BRK #0
    static constexpr u32 kRetInstruction = 0xD65F03C0U; // RET
    static constexpr u32 kMaxDiagTraps = 1024;

    explicit TrampolineTable(u64 stub_base_vaddr);

    u64 BaseAddress() const noexcept { return m_stub_base; }
    u64 EndAddress() const noexcept {
        return m_stub_base + static_cast<u64>(ProcId::Count) * kSlotStride;
    }

    u64 DiagTrapBase() const noexcept { return EndAddress(); }
    u64 DiagTrapEnd() const noexcept {
        return DiagTrapBase() + static_cast<u64>(kMaxDiagTraps) * kSlotStride;
    }

    bool Contains(u64 pc) const noexcept {
        return pc >= m_stub_base && pc < EndAddress();
    }

    bool ContainsDiagTrap(u64 pc) const noexcept {
        return m_diag_traps_enabled && pc >= DiagTrapBase() && pc < DiagTrapEnd();
    }

    bool ContainsAny(u64 pc) const noexcept {
        return Contains(pc) || ContainsDiagTrap(pc);
    }

    void EnableDiagTraps(bool enable) noexcept { m_diag_traps_enabled = enable; }
    bool DiagTrapsEnabled() const noexcept { return m_diag_traps_enabled; }

    u64 RegisterDiagTrap(std::string_view name);
    std::string_view DiagTrapName(u64 pc) const noexcept;

    u64 StubAddressFor(ProcId id) const noexcept;
    ProcId ProcIdFromPC(u64 pc) const noexcept;

    /// Populates guest memory at [BaseAddress(), EndAddress()) with ARM64 stub instructions.
    bool WriteStubsToGuestMemory(GuestMemoryView& memory) const;

    /// Resolves a public NVN function name to its ProcId (returns ProcId::Unknown if unsupported).
    static ProcId ResolveProcName(std::string_view name) noexcept;
    static std::string_view ProcName(ProcId id) noexcept;

private:
    u64 m_stub_base;
    bool m_diag_traps_enabled = false;
    std::vector<std::string> m_diag_names;
    std::unordered_map<std::string, u32> m_diag_indices;
};

/// Unpacks ARM64 AAPCS64 arguments, invokes DirectNvnRuntime, writes x0/v0 return value,
/// and advances PC to x30 (LR).
class GuestAbiDispatcher {
public:
    explicit GuestAbiDispatcher(TrampolineTable& table);

    /// Traces every NVN call once the game has presented `after_presents` frames.
    void EnableCallTrace(bool enable, u64 after_presents = 0) noexcept {
        m_call_trace = enable;
        m_trace_after_presents = after_presents;
    }
    bool CallTraceEnabled() const noexcept { return m_call_trace; }

    /// Handles a trap at `pc` inside the trampoline table.
    /// Returns true if `pc` belonged to the Direct NVN trampoline table and was dispatched.
    bool DispatchAtPC(u64 pc, GuestRegisters& regs, GuestMemoryView& memory,
                      DirectNvnRuntime& runtime);

    /// Directly dispatches a known ProcId (useful for unit tests and SVC paths). Takes the locks
    /// the call needs, so guest threads may call this at the same time.
    bool DispatchProc(ProcId id, GuestRegisters& regs, GuestMemoryView& memory,
                      DirectNvnRuntime& runtime);

private:
    bool Handle(ProcId id, GuestRegisters& regs, GuestMemoryView& memory, DirectNvnRuntime& runtime);

    // Always in this order. A thread with only m_tables must not take m_calls or the runtime's own
    // mutex, as a replay holds both for many milliseconds.
    std::mutex m_calls;         // everything the runtime does not do in parallel, such as replay
    std::shared_mutex m_tables; // which objects exist, but for buffers, textures and command buffers:
                                // to add or remove one, hold it alone
    TrampolineTable& m_table;
    bool m_call_trace = false;
    u64 m_trace_after_presents = 0;
};

} // namespace VideoCore::DirectNvn
