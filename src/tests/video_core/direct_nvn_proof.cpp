// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#define VMA_IMPLEMENTATION
#include "video_core/vulkan_common/vma.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "core/frontend/emu_window.h"
#include "dynarmic/interface/A64/a64.h"
#include "tests/video_core/direct_nvn_proof_shaders.h"
#include "video_core/direct_nvn/direct_nvn_runtime.h"
#include "video_core/direct_nvn/guest_abi.h"
#include "video_core/direct_nvn/shader_translator.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace {

using namespace VideoCore::DirectNvn;
namespace vk = Vulkan::vk;

/// Contiguous virtual guest RAM backed by a page-chunked map to verify non-contiguous
/// guest VAddr != host pointer separation.
class SyntheticGuestMemory final : public GuestMemoryView {
public:
    static constexpr u64 kPageSize = 4096;

    bool ReadBytes(u64 vaddr, void* dst, std::size_t size) const override {
        auto* out = static_cast<u8*>(dst);
        std::size_t remaining = size;
        u64 cur = vaddr;
        while (remaining > 0) {
            const u64 page = cur & ~(kPageSize - 1);
            const std::size_t off = static_cast<std::size_t>(cur - page);
            const std::size_t chunk = std::min(remaining, static_cast<std::size_t>(kPageSize - off));
            const auto it = m_pages.find(page);
            if (it == m_pages.end()) {
                std::memset(out, 0, chunk);
            } else {
                std::memcpy(out, it->second.data() + off, chunk);
            }
            out += chunk;
            cur += chunk;
            remaining -= chunk;
        }
        return true;
    }

    bool WriteBytes(u64 vaddr, const void* src, std::size_t size) override {
        const auto* in = static_cast<const u8*>(src);
        std::size_t remaining = size;
        u64 cur = vaddr;
        while (remaining > 0) {
            const u64 page = cur & ~(kPageSize - 1);
            const std::size_t off = static_cast<std::size_t>(cur - page);
            const std::size_t chunk = std::min(remaining, static_cast<std::size_t>(kPageSize - off));
            auto& buf = m_pages[page];
            if (buf.empty()) {
                buf.resize(kPageSize, 0);
            }
            std::memcpy(buf.data() + off, in, chunk);
            in += chunk;
            cur += chunk;
            remaining -= chunk;
        }
        return true;
    }

    u64 WriteCString(u64 vaddr, std::string_view str) {
        WriteBytes(vaddr, str.data(), str.size());
        const u8 nul = 0;
        WriteBytes(vaddr + str.size(), &nul, 1);
        return vaddr;
    }

private:
    std::map<u64, std::vector<u8>> m_pages;
};

class DynarmicGuestRegisters final : public GuestRegisters {
public:
    explicit DynarmicGuestRegisters(Dynarmic::A64::Jit& jit) : m_jit{jit} {}

    u64 GetX(int index) const override {
        return m_jit.GetRegister(static_cast<std::size_t>(index));
    }
    void SetX(int index, u64 value) override {
        m_jit.SetRegister(static_cast<std::size_t>(index), value);
    }
    u64 GetSP() const override { return m_jit.GetSP(); }
    u64 GetPC() const override { return m_jit.GetPC(); }
    void SetPC(u64 pc) override { m_jit.SetPC(pc); }

    f32 GetF32(int index) const override {
        const auto vec = m_jit.GetVector(static_cast<std::size_t>(index));
        const u32 bits = static_cast<u32>(vec[0] & 0xFFFFFFFFULL);
        f32 out = 0.0f;
        std::memcpy(&out, &bits, sizeof(out));
        return out;
    }
    void SetF32(int index, f32 value) override {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        m_jit.SetVector(static_cast<std::size_t>(index), {bits, 0});
    }
    f64 GetF64(int index) const override {
        const auto vec = m_jit.GetVector(static_cast<std::size_t>(index));
        f64 out = 0.0;
        std::memcpy(&out, &vec[0], sizeof(out));
        return out;
    }
    void SetF64(int index, f64 value) override {
        u64 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        m_jit.SetVector(static_cast<std::size_t>(index), {bits, 0});
    }

private:
    Dynarmic::A64::Jit& m_jit;
};

/// Real Dynarmic A64 guest execution harness wiring BRK trampolines to GuestAbiDispatcher.
class SyntheticGuestRunner final : public Dynarmic::A64::UserCallbacks {
public:
    static constexpr u64 kCodeBase = 0x1000'0000ULL;
    static constexpr u64 kStubBase = 0x1100'0000ULL;
    static constexpr u64 kStackTop = 0x1200'0000ULL;
    static constexpr u64 kHaltAddr = 0x10FF'FF00ULL;

    SyntheticGuestRunner(SyntheticGuestMemory& mem, DirectNvnRuntime& runtime)
        : m_mem{mem}, m_runtime{runtime}, m_table{kStubBase}, m_dispatcher{m_table} {
        REQUIRE(m_table.WriteStubsToGuestMemory(m_mem));
        // Halt sentinel: SVC #0x1
        const u32 svc_halt = 0xD4000021U;
        REQUIRE(m_mem.Write(kHaltAddr, svc_halt));

        Dynarmic::A64::UserConfig cfg{};
        cfg.callbacks = this;
        cfg.enable_cycle_counting = false;
        m_jit = std::make_unique<Dynarmic::A64::Jit>(cfg);
    }

    /// Executes a real ARM64 BLR call to `func_vaddr` inside Dynarmic::A64::Jit!
    u64 CallArm64(u64 func_vaddr, u64 x0 = 0, u64 x1 = 0, u64 x2 = 0, u64 x3 = 0, u64 x4 = 0,
                  u64 x5 = 0, std::optional<f32> s0 = std::nullopt) {
        // Tiny ARM64 caller sequence at kCodeBase:
        //   BLR x16
        //   SVC #1 (halt)
        const std::array<u32, 2> caller_insns{
            0xD63F0200U, // BLR x16
            0xD4000021U, // SVC #1
        };
        REQUIRE(m_mem.WriteBytes(kCodeBase, caller_insns.data(), sizeof(caller_insns)));
        m_jit->ClearCache();
        m_jit->Reset();
        m_jit->SetPC(kCodeBase);
        m_jit->SetSP(kStackTop);
        m_jit->SetRegister(0, x0);
        m_jit->SetRegister(1, x1);
        m_jit->SetRegister(2, x2);
        m_jit->SetRegister(3, x3);
        m_jit->SetRegister(4, x4);
        m_jit->SetRegister(5, x5);
        m_jit->SetRegister(16, func_vaddr);
        m_jit->SetRegister(30, kHaltAddr);
        if (s0.has_value()) {
            u32 bits = 0;
            std::memcpy(&bits, &(*s0), sizeof(bits));
            m_jit->SetVector(0, {bits, 0});
        }
        m_jit->Run();
        return m_jit->GetRegister(0);
    }

    u64 BootstrapAddr() const { return m_table.StubAddressFor(ProcId::BootstrapLoader); }

    std::optional<u32> MemoryReadCode(u64 vaddr) override {
        u32 word = 0;
        m_mem.Read(vaddr, word);
        return word;
    }
    u64 MemoryRead(u64 vaddr, std::size_t size) override {
        u64 val = 0;
        m_mem.ReadBytes(vaddr, &val, size);
        return val;
    }
    Dynarmic::A64::Vector MemoryRead128(u64 vaddr) override {
        Dynarmic::A64::Vector v{};
        m_mem.ReadBytes(vaddr, v.data(), 16);
        return v;
    }
    void MemoryWrite(u64 vaddr, u64 value, std::size_t size) override {
        m_mem.WriteBytes(vaddr, &value, size);
    }
    void MemoryWrite128(u64 vaddr, Dynarmic::A64::Vector value) override {
        m_mem.WriteBytes(vaddr, value.data(), 16);
    }
    void CallSVC(u32) override { m_jit->HaltExecution(); }
    void ExceptionRaised(u64 pc, Dynarmic::A64::Exception exception) override {
        REQUIRE(exception == Dynarmic::A64::Exception::Breakpoint);
        DynarmicGuestRegisters regs{*m_jit};
        const bool handled = m_dispatcher.DispatchAtPC(pc, regs, m_mem, m_runtime);
        REQUIRE(handled);
    }
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return 10000; }
    u64 GetCNTPCT() override { return 0; }

    TrampolineTable& Table() noexcept { return m_table; }

private:
    SyntheticGuestMemory& m_mem;
    DirectNvnRuntime& m_runtime;
    TrampolineTable m_table;
    GuestAbiDispatcher m_dispatcher;
    std::unique_ptr<Dynarmic::A64::Jit> m_jit;
};

struct HeadlessVulkanFixture {
    std::shared_ptr<Common::DynamicLibrary> library;
    vk::InstanceDispatch dld{};
    vk::Instance instance;
    std::unique_ptr<Vulkan::Device> device;
    std::unique_ptr<Vulkan::MemoryAllocator> allocator;
    bool available = false;

    HeadlessVulkanFixture() {
        try {
            library = Vulkan::OpenLibrary(nullptr);
            if (!library || !library->IsOpen()) {
                return;
            }
            instance = Vulkan::CreateInstance(*library, dld, VK_API_VERSION_1_1,
                                              Core::Frontend::WindowSystemType::Headless, false);
            const auto physical_devices = instance.EnumeratePhysicalDevices();
            if (physical_devices.empty()) {
                return;
            }
            device = std::make_unique<Vulkan::Device>(*instance,
                                                      vk::PhysicalDevice(physical_devices[0], dld),
                                                      VkSurfaceKHR{VK_NULL_HANDLE}, dld);
            allocator = std::make_unique<Vulkan::MemoryAllocator>(*device);
            available = true;
        } catch (const std::exception&) {
            available = false;
        }
    }
};

struct Vertex {
    f32 x, y, z;
    f32 r, g, b, a;
    f32 u, v;
};
static_assert(sizeof(Vertex) == 36);

struct UboData {
    f32 tint[4];
    f32 mode_ctrl[4];
};
static_assert(sizeof(UboData) == 32);

} // namespace

TEST_CASE("Direct NVN guest ABI, narrow bool masking, and memory pool isolation",
          "[direct_nvn][abi]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN Vulkan test: no headless Vulkan device available");
        return;
    }

    SyntheticGuestMemory mem;
    DirectNvnRuntime runtime(*vk.device, *vk.allocator);
    SyntheticGuestRunner guest(mem, runtime);

    constexpr u64 kStrings = 0x2000'0000ULL;
    constexpr u64 kObjects = 0x2100'0000ULL;
    constexpr u64 kPoolStorage = 0x3000'0000ULL;

    const u64 s_get_proc = mem.WriteCString(kStrings + 0x00, "nvnDeviceGetProcAddress");
    const u64 s_dev_b_def = mem.WriteCString(kStrings + 0x40, "nvnDeviceBuilderSetDefaults");
    const u64 s_dev_init = mem.WriteCString(kStrings + 0x80, "nvnDeviceInitialize");
    const u64 s_unsupported = mem.WriteCString(kStrings + 0xC0, "nvnDefinitelyUnsupportedProc");
    const u64 s_ds_def = mem.WriteCString(kStrings + 0x100, "nvnDepthStencilStateSetDefaults");
    const u64 s_ds_test =
        mem.WriteCString(kStrings + 0x140, "nvnDepthStencilStateSetDepthTestEnable");
    const u64 s_mp_def = mem.WriteCString(kStrings + 0x180, "nvnMemoryPoolBuilderSetDefaults");
    const u64 s_mp_dev = mem.WriteCString(kStrings + 0x1C0, "nvnMemoryPoolBuilderSetDevice");
    const u64 s_mp_stor = mem.WriteCString(kStrings + 0x200, "nvnMemoryPoolBuilderSetStorage");
    const u64 s_mp_flags = mem.WriteCString(kStrings + 0x240, "nvnMemoryPoolBuilderSetFlags");
    const u64 s_mp_init = mem.WriteCString(kStrings + 0x280, "nvnMemoryPoolInitialize");
    const u64 s_mp_addr = mem.WriteCString(kStrings + 0x2C0, "nvnMemoryPoolGetBufferAddress");
    const u64 s_mp_fin = mem.WriteCString(kStrings + 0x300, "nvnMemoryPoolFinalize");

    // 1. Bootstrap lookup via real ARM64 Dynarmic execution
    const u64 fn_get_proc = guest.CallArm64(guest.BootstrapAddr(), s_get_proc);
    REQUIRE(fn_get_proc != 0);

    // 2. Unsupported proc returns 0 and logs/counts explicitly (no silent stubs)
    const u64 fn_bad = guest.CallArm64(fn_get_proc, 0, s_unsupported);
    REQUIRE(fn_bad == 0);
    REQUIRE(runtime.Stats().unsupported_proc_lookups == 1);

    // 3. Device init
    const u64 fn_dev_b_def = guest.CallArm64(fn_get_proc, 0, s_dev_b_def);
    const u64 fn_dev_init = guest.CallArm64(fn_get_proc, 0, s_dev_init);
    const u64 dev_builder = kObjects + 0x000;
    const u64 device = kObjects + 0x100;
    guest.CallArm64(fn_dev_b_def, dev_builder);
    REQUIRE(guest.CallArm64(fn_dev_init, device, dev_builder) == NVN_TRUE);

    // 4. Narrow NVNboolean masking with dirty upper 56 bits in x1
    const u64 fn_ds_def = guest.CallArm64(fn_get_proc, device, s_ds_def);
    const u64 fn_ds_test = guest.CallArm64(fn_get_proc, device, s_ds_test);
    const u64 ds_state = kObjects + 0x200;
    guest.CallArm64(fn_ds_def, ds_state);
    guest.CallArm64(fn_ds_test, ds_state, 0xDEADBEEF12345600ULL); // low byte == 0 -> false!
    DepthStencilStatePod ds_pod{};
    REQUIRE(mem.Read(ds_state, ds_pod));
    REQUIRE(ds_pod.depth_test_enable == 0);
    guest.CallArm64(fn_ds_test, ds_state, 0xDEADBEEF12345601ULL); // low byte == 1 -> true!
    REQUIRE(mem.Read(ds_state, ds_pod));
    REQUIRE(ds_pod.depth_test_enable == 1);

    // 5. Memory pool interval table & address-space separation
    const u64 fn_mp_def = guest.CallArm64(fn_get_proc, device, s_mp_def);
    const u64 fn_mp_dev = guest.CallArm64(fn_get_proc, device, s_mp_dev);
    const u64 fn_mp_stor = guest.CallArm64(fn_get_proc, device, s_mp_stor);
    const u64 fn_mp_flags = guest.CallArm64(fn_get_proc, device, s_mp_flags);
    const u64 fn_mp_init = guest.CallArm64(fn_get_proc, device, s_mp_init);
    const u64 fn_mp_addr = guest.CallArm64(fn_get_proc, device, s_mp_addr);
    const u64 fn_mp_fin = guest.CallArm64(fn_get_proc, device, s_mp_fin);

    const u64 mp_builder = kObjects + 0x300;
    const u64 mp = kObjects + 0x400;
    guest.CallArm64(fn_mp_def, mp_builder);
    guest.CallArm64(fn_mp_dev, mp_builder, device);
    guest.CallArm64(fn_mp_stor, mp_builder, kPoolStorage, 4096);
    guest.CallArm64(fn_mp_flags, mp_builder,
                    static_cast<u32>(MemoryPoolFlags::CpuCached) |
                        static_cast<u32>(MemoryPoolFlags::GpuCached));
    REQUIRE(guest.CallArm64(fn_mp_init, mp, mp_builder) == NVN_TRUE);

    const u64 gpu_addr = guest.CallArm64(fn_mp_addr, mp);
    REQUIRE(gpu_addr != 0);
    REQUIRE(gpu_addr != kPoolStorage); // Distinct GPU VA vs guest CPU VA

    const auto ok_res = runtime.ResolveGpuAddress(gpu_addr + 256, 128);
    REQUIRE(ok_res.has_value());
    REQUIRE(ok_res->offset == 256);
    REQUIRE_FALSE(runtime.ResolveGpuAddress(gpu_addr + 4096, 4).has_value()); // Out of bounds
    REQUIRE_FALSE(
        runtime.ResolveGpuAddress(gpu_addr + 256, ~u64{0} - 128).has_value()); // u64 overflow

    // Verify FlushMappedRange / InvalidateMappedRange reject u64 wrap-around safely (no OOB)
    const u64 fn_mp_flush =
        guest.CallArm64(fn_get_proc, device, mem.WriteCString(kStrings + 0x340, "nvnMemoryPoolFlushMappedRange"));
    guest.CallArm64(fn_mp_flush, mp, 0x100, ~u64{0} - 0x80ULL); // must be rejected cleanly

    // Finalize and verify use-after-finalize returns 0 / nullopt
    guest.CallArm64(fn_mp_fin, mp);
    REQUIRE_FALSE(runtime.ResolveGpuAddress(gpu_addr, 4).has_value());
    REQUIRE(guest.CallArm64(fn_mp_addr, mp) == 0);
}

TEST_CASE("Direct NVN end-to-end ARM64-to-Vulkan rendering proof bypassing GPU emulation",
          "[direct_nvn][vulkan]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN Vulkan rendering proof: no headless Vulkan device available");
        return;
    }

    SyntheticGuestMemory mem;
    DirectNvnRuntime runtime(*vk.device, *vk.allocator);
    SyntheticGuestRunner guest(mem, runtime);

    // String table helper
    u64 next_str = 0x2000'0000ULL;
    auto put_str = [&](std::string_view s) {
        const u64 addr = next_str;
        mem.WriteCString(addr, s);
        next_str += ((s.size() + 8) & ~std::size_t{7});
        return addr;
    };

    const u64 fn_get_proc =
        guest.CallArm64(guest.BootstrapAddr(), put_str("nvnDeviceGetProcAddress"));
    REQUIRE(fn_get_proc != 0);

    u64 device = 0x2100'0100ULL;
    auto resolve = [&](std::string_view name) {
        const u64 p = guest.CallArm64(fn_get_proc, device, put_str(name));
        REQUIRE(p != 0);
        return p;
    };

    // Resolve all NVN entry points through guest ARM64 calls
    const u64 fn_dev_b_def = resolve("nvnDeviceBuilderSetDefaults");
    const u64 fn_dev_init = resolve("nvnDeviceInitialize");
    const u64 fn_q_b_def = resolve("nvnQueueBuilderSetDefaults");
    const u64 fn_q_b_dev = resolve("nvnQueueBuilderSetDevice");
    const u64 fn_q_init = resolve("nvnQueueInitialize");
    const u64 fn_q_submit = resolve("nvnQueueSubmitCommands");
    const u64 fn_q_fence = resolve("nvnQueueFenceSync");
    const u64 fn_q_present = resolve("nvnQueuePresentTexture");
    const u64 fn_q_finish = resolve("nvnQueueFinish");
    const u64 fn_sync_init = resolve("nvnSyncInitialize");
    const u64 fn_sync_wait = resolve("nvnSyncWait");
    const u64 fn_mp_b_def = resolve("nvnMemoryPoolBuilderSetDefaults");
    const u64 fn_mp_b_dev = resolve("nvnMemoryPoolBuilderSetDevice");
    const u64 fn_mp_b_stor = resolve("nvnMemoryPoolBuilderSetStorage");
    const u64 fn_mp_b_flags = resolve("nvnMemoryPoolBuilderSetFlags");
    const u64 fn_mp_init = resolve("nvnMemoryPoolInitialize");
    const u64 fn_mp_flush = resolve("nvnMemoryPoolFlushMappedRange");
    const u64 fn_buf_b_def = resolve("nvnBufferBuilderSetDefaults");
    const u64 fn_buf_b_dev = resolve("nvnBufferBuilderSetDevice");
    const u64 fn_buf_b_stor = resolve("nvnBufferBuilderSetStorage");
    const u64 fn_buf_init = resolve("nvnBufferInitialize");
    const u64 fn_buf_addr = resolve("nvnBufferGetAddress");
    const u64 fn_tex_b_def = resolve("nvnTextureBuilderSetDefaults");
    const u64 fn_tex_b_dev = resolve("nvnTextureBuilderSetDevice");
    const u64 fn_tex_b_tgt = resolve("nvnTextureBuilderSetTarget");
    const u64 fn_tex_b_fmt = resolve("nvnTextureBuilderSetFormat");
    const u64 fn_tex_b_sz = resolve("nvnTextureBuilderSetSize2D");
    const u64 fn_tex_b_stor = resolve("nvnTextureBuilderSetStorage");
    const u64 fn_tex_init = resolve("nvnTextureInitialize");
    const u64 fn_smp_b_def = resolve("nvnSamplerBuilderSetDefaults");
    const u64 fn_smp_b_dev = resolve("nvnSamplerBuilderSetDevice");
    const u64 fn_smp_b_flt = resolve("nvnSamplerBuilderSetMinMagFilter");
    const u64 fn_smp_b_wrap = resolve("nvnSamplerBuilderSetWrapMode");
    const u64 fn_smp_init = resolve("nvnSamplerInitialize");
    const u64 fn_win_b_def = resolve("nvnWindowBuilderSetDefaults");
    const u64 fn_win_b_dev = resolve("nvnWindowBuilderSetDevice");
    const u64 fn_win_b_tex = resolve("nvnWindowBuilderSetTextures");
    const u64 fn_win_init = resolve("nvnWindowInitialize");
    const u64 fn_win_acq = resolve("nvnWindowAcquireTexture");
    const u64 fn_prog_init = resolve("nvnProgramInitialize");
    const u64 fn_prog_set = resolve("nvnProgramSetShaders");
    const u64 fn_blend_def = resolve("nvnBlendStateSetDefaults");
    const u64 fn_blend_fn = resolve("nvnBlendStateSetBlendFunc");
    const u64 fn_blend_eq = resolve("nvnBlendStateSetBlendEquation");
    const u64 fn_color_def = resolve("nvnColorStateSetDefaults");
    const u64 fn_color_en = resolve("nvnColorStateSetBlendEnable");
    const u64 fn_ds_def = resolve("nvnDepthStencilStateSetDefaults");
    const u64 fn_ds_test = resolve("nvnDepthStencilStateSetDepthTestEnable");
    const u64 fn_ds_write = resolve("nvnDepthStencilStateSetDepthWriteEnable");
    const u64 fn_ds_fn = resolve("nvnDepthStencilStateSetDepthFunc");
    const u64 fn_va_def = resolve("nvnVertexAttribStateSetDefaults");
    const u64 fn_va_fmt = resolve("nvnVertexAttribStateSetFormat");
    const u64 fn_va_str = resolve("nvnVertexAttribStateSetStreamIndex");
    const u64 fn_vs_def = resolve("nvnVertexStreamStateSetDefaults");
    const u64 fn_vs_stride = resolve("nvnVertexStreamStateSetStride");
    const u64 fn_cb_init = resolve("nvnCommandBufferInitialize");
    const u64 fn_cb_begin = resolve("nvnCommandBufferBeginRecording");
    const u64 fn_cb_end = resolve("nvnCommandBufferEndRecording");
    const u64 fn_cb_rt = resolve("nvnCommandBufferSetRenderTargets");
    const u64 fn_cb_vp = resolve("nvnCommandBufferSetViewport");
    const u64 fn_cb_sc = resolve("nvnCommandBufferSetScissor");
    const u64 fn_cb_cc = resolve("nvnCommandBufferClearColor");
    const u64 fn_cb_cd = resolve("nvnCommandBufferClearDepthStencil");
    const u64 fn_cb_prog = resolve("nvnCommandBufferBindProgram");
    const u64 fn_cb_va = resolve("nvnCommandBufferBindVertexAttribState");
    const u64 fn_cb_vs = resolve("nvnCommandBufferBindVertexStreamState");
    const u64 fn_cb_vb = resolve("nvnCommandBufferBindVertexBuffer");
    const u64 fn_cb_ubo = resolve("nvnCommandBufferBindUniformBuffer");
    const u64 fn_cb_tex = resolve("nvnCommandBufferBindTexture");
    const u64 fn_cb_blend = resolve("nvnCommandBufferBindBlendState");
    const u64 fn_cb_color = resolve("nvnCommandBufferBindColorState");
    const u64 fn_cb_ds = resolve("nvnCommandBufferBindDepthStencilState");
    const u64 fn_cb_draw = resolve("nvnCommandBufferDrawArrays");
    const u64 fn_cb_draw_el = resolve("nvnCommandBufferDrawElements");
    const u64 fn_cb_copy_bt = resolve("nvnCommandBufferCopyBufferToTexture");

    // Guest object layout
    const u64 dev_builder = 0x2100'0000ULL;
    const u64 q_builder = 0x2100'0200ULL;
    const u64 queue = 0x2100'0300ULL;
    const u64 sync_obj = 0x2100'0400ULL;
    const u64 mp_builder = 0x2100'0500ULL;
    const u64 pool = 0x2100'0600ULL;
    const u64 buf_builder = 0x2100'0700ULL;
    const u64 vbo = 0x2100'0800ULL;
    const u64 ibo = 0x2100'0900ULL;
    const u64 ubo_solid = 0x2100'0A00ULL;
    const u64 ubo_tex = 0x2100'0B00ULL;
    const u64 tex_upload_buf = 0x2100'0C00ULL;
    const u64 tex_builder = 0x2100'0D00ULL;
    const u64 color_rt = 0x2100'0E00ULL;
    const u64 depth_rt = 0x2100'0F00ULL;
    const u64 checker_tex = 0x2100'1000ULL;
    const u64 smp_builder = 0x2100'1100ULL;
    const u64 sampler = 0x2100'1200ULL;
    const u64 win_builder = 0x2100'1300ULL;
    const u64 window = 0x2100'1400ULL;
    const u64 program = 0x2100'1500ULL;
    const u64 cmd_buf = 0x2100'1600ULL;

    // 1. Device, Queue, Sync
    guest.CallArm64(fn_dev_b_def, dev_builder);
    REQUIRE(guest.CallArm64(fn_dev_init, device, dev_builder) == NVN_TRUE);
    guest.CallArm64(fn_q_b_def, q_builder);
    guest.CallArm64(fn_q_b_dev, q_builder, device);
    REQUIRE(guest.CallArm64(fn_q_init, queue, q_builder) == NVN_TRUE);
    REQUIRE(guest.CallArm64(fn_sync_init, sync_obj, device) == NVN_TRUE);

    // 2. Populate guest memory pool storage (64 KiB) with vertices, indices, UBOs, and 2x2 texture
    constexpr u64 kPoolBase = 0x3000'0000ULL;
    constexpr u64 kPoolSize = 65536ULL;

    // Vertices:
    // [0..2]  Draw 1: Red triangle at z = 0.8 covering left/center
    // [3..6]  Draw 2: Indexed textured quad at z = 0.5 covering center-right (occludes Draw 1!)
    // [7..9]  Draw 3: Full-screen yellow triangle at z = 0.9 (occluded by Draw 1 & Draw 2!)
    // [10..13] Draw 4: Semi-transparent blue quad (alpha=0.5) over red triangle (blend test!)
    const std::array<Vertex, 14> verts{{
        // Draw 1: Red triangle (z=0.8)
        {-0.95f, -0.90f, 0.8f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        {0.30f, -0.90f, 0.8f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        {-0.95f, 0.90f, 0.8f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        // Draw 2: Indexed textured quad (z=0.5), x in [-0.3, 0.7], y in [-0.5, 0.5]
        {-0.30f, -0.50f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f},
        {0.70f, -0.50f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f},
        {0.70f, 0.50f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f},
        {-0.30f, 0.50f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f},
        // Draw 3: Far yellow triangle (z=0.9) covering entire viewport
        {-1.0f, -1.0f, 0.9f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        {3.0f, -1.0f, 0.9f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        {-1.0f, 3.0f, 0.9f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        // Draw 4: Alpha-blended blue quad (alpha=0.5) over pure-red patch [-0.85,-0.45]x[-0.2,0.2]
        {-0.85f, -0.20f, 0.2f, 0.0f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f},
        {-0.45f, -0.20f, 0.2f, 0.0f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f},
        {-0.45f, 0.20f, 0.2f, 0.0f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f},
        {-0.85f, 0.20f, 0.2f, 0.0f, 0.0f, 1.0f, 0.5f, 0.0f, 0.0f},
    }};
    const std::array<u16, 12> indices{
        // Quad 1 (Draw 2): vertices 3,4,5,6
        3, 4, 5, 3, 5, 6,
        // Quad 2 (Draw 4): vertices 10,11,12,13
        10, 11, 12, 10, 12, 13,
    };
    const UboData ubo_solid_data{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}};
    const UboData ubo_tex_data{{1.0f, 1.0f, 1.0f, 1.0f}, {1.0f, 0.0f, 0.0f, 0.0f}};
    // 2x2 RGBA8 checkerboard: (0,0)=white, (1,0)=green, (0,1)=green, (1,1)=white
    const std::array<u8, 16> checker_pixels{
        255, 255, 255, 255, 0, 255, 0, 255,
        0,   255, 0,   255, 255, 255, 255, 255,
    };

    constexpr u64 kVboOff = 0x0000;
    constexpr u64 kIboOff = 0x1000;
    constexpr u64 kUboSolidOff = 0x2000;
    constexpr u64 kUboTexOff = 0x2200;
    constexpr u64 kTexDataOff = 0x3000;

    mem.WriteBytes(kPoolBase + kVboOff, verts.data(), sizeof(verts));
    mem.WriteBytes(kPoolBase + kIboOff, indices.data(), sizeof(indices));
    mem.WriteBytes(kPoolBase + kUboSolidOff, &ubo_solid_data, sizeof(ubo_solid_data));
    mem.WriteBytes(kPoolBase + kUboTexOff, &ubo_tex_data, sizeof(ubo_tex_data));
    mem.WriteBytes(kPoolBase + kTexDataOff, checker_pixels.data(), sizeof(checker_pixels));

    guest.CallArm64(fn_mp_b_def, mp_builder);
    guest.CallArm64(fn_mp_b_dev, mp_builder, device);
    guest.CallArm64(fn_mp_b_stor, mp_builder, kPoolBase, kPoolSize);
    guest.CallArm64(fn_mp_b_flags, mp_builder,
                    static_cast<u32>(MemoryPoolFlags::CpuCached) |
                        static_cast<u32>(MemoryPoolFlags::GpuCached));
    REQUIRE(guest.CallArm64(fn_mp_init, pool, mp_builder) == NVN_TRUE);
    guest.CallArm64(fn_mp_flush, pool, 0, kPoolSize);

    auto make_buf = [&](u64 bobj, u64 off, u64 sz) {
        guest.CallArm64(fn_buf_b_def, buf_builder);
        guest.CallArm64(fn_buf_b_dev, buf_builder, device);
        guest.CallArm64(fn_buf_b_stor, buf_builder, pool, off, sz);
        REQUIRE(guest.CallArm64(fn_buf_init, bobj, buf_builder) == NVN_TRUE);
        return guest.CallArm64(fn_buf_addr, bobj);
    };
    const u64 vbo_gpu = make_buf(vbo, kVboOff, sizeof(verts));
    const u64 ibo_gpu = make_buf(ibo, kIboOff, sizeof(indices));
    const u64 ubo_solid_gpu = make_buf(ubo_solid, kUboSolidOff, 256);
    const u64 ubo_tex_gpu = make_buf(ubo_tex, kUboTexOff, 256);
    const u64 tex_src_gpu = make_buf(tex_upload_buf, kTexDataOff, sizeof(checker_pixels));

    // 3. Textures (64x64 RGBA8 color RT, 64x64 D32F depth RT, 2x2 RGBA8 checkerboard) + Sampler
    auto make_tex2d = [&](u64 tobj, Format fmt, u32 w, u32 h) {
        guest.CallArm64(fn_tex_b_def, tex_builder);
        guest.CallArm64(fn_tex_b_dev, tex_builder, device);
        guest.CallArm64(fn_tex_b_tgt, tex_builder, static_cast<u32>(TextureTarget::Target2D));
        guest.CallArm64(fn_tex_b_fmt, tex_builder, static_cast<u32>(fmt));
        guest.CallArm64(fn_tex_b_sz, tex_builder, w, h);
        guest.CallArm64(fn_tex_b_stor, tex_builder, pool, 0);
        REQUIRE(guest.CallArm64(fn_tex_init, tobj, tex_builder) == NVN_TRUE);
    };
    make_tex2d(color_rt, Format::RGBA8, 64, 64);
    make_tex2d(depth_rt, Format::Depth32F, 64, 64);
    make_tex2d(checker_tex, Format::RGBA8, 2, 2);

    guest.CallArm64(fn_smp_b_def, smp_builder);
    guest.CallArm64(fn_smp_b_dev, smp_builder, device);
    guest.CallArm64(fn_smp_b_flt, smp_builder, static_cast<u32>(MinFilter::Nearest),
                    static_cast<u32>(MagFilter::Nearest));
    guest.CallArm64(fn_smp_b_wrap, smp_builder, static_cast<u32>(WrapMode::ClampToEdge),
                    static_cast<u32>(WrapMode::ClampToEdge),
                    static_cast<u32>(WrapMode::ClampToEdge));
    REQUIRE(guest.CallArm64(fn_smp_init, sampler, smp_builder) == NVN_TRUE);

    // 4. Window (1 swapchain texture = color_rt)
    const u64 win_tex_array = 0x2200'0000ULL;
    mem.Write(win_tex_array, color_rt);
    guest.CallArm64(fn_win_b_def, win_builder);
    guest.CallArm64(fn_win_b_dev, win_builder, device);
    guest.CallArm64(fn_win_b_tex, win_builder, 1, win_tex_array);
    REQUIRE(guest.CallArm64(fn_win_init, window, win_builder) == NVN_TRUE);

    const u64 acq_index_addr = 0x2200'0100ULL;
    REQUIRE(guest.CallArm64(fn_win_acq, window, sync_obj, acq_index_addr) ==
            static_cast<u64>(WindowAcquireTextureResult::Success));
    s32 acquired_idx = -1;
    REQUIRE(mem.Read(acq_index_addr, acquired_idx));
    REQUIRE(acquired_idx == 0);

    // 5. Program with real spirv-val validated SPIR-V shaders
    const u64 vs_spv_vaddr = 0x2300'0000ULL;
    const u64 fs_spv_vaddr = 0x2301'0000ULL;
    const u64 vs_hdr_vaddr = 0x2302'0000ULL;
    const u64 fs_hdr_vaddr = 0x2302'0100ULL;
    const u64 stages_vaddr = 0x2302'0200ULL;
    mem.WriteBytes(vs_spv_vaddr, DirectNvnProofShaders::kProofVertSpirv,
                   sizeof(DirectNvnProofShaders::kProofVertSpirv));
    mem.WriteBytes(fs_spv_vaddr, DirectNvnProofShaders::kProofFragSpirv,
                   sizeof(DirectNvnProofShaders::kProofFragSpirv));
    const DirectSpirvShaderHeader vs_hdr{
        kDirectSpirvMagic, static_cast<u32>(ShaderStage::Vertex),
        static_cast<u32>(sizeof(DirectNvnProofShaders::kProofVertSpirv)), 0, vs_spv_vaddr};
    const DirectSpirvShaderHeader fs_hdr{
        kDirectSpirvMagic, static_cast<u32>(ShaderStage::Fragment),
        static_cast<u32>(sizeof(DirectNvnProofShaders::kProofFragSpirv)), 0, fs_spv_vaddr};
    mem.Write(vs_hdr_vaddr, vs_hdr);
    mem.Write(fs_hdr_vaddr, fs_hdr);
    const std::array<ShaderDataGuest, 2> stages{{{0, vs_hdr_vaddr}, {0, fs_hdr_vaddr}}};
    mem.WriteBytes(stages_vaddr, stages.data(), sizeof(stages));

    REQUIRE(guest.CallArm64(fn_prog_init, program, device) == NVN_TRUE);
    REQUIRE(guest.CallArm64(fn_prog_set, program, 2, stages_vaddr) == NVN_TRUE);

    // 6. State objects (Vertex Attribs, Vertex Stream, DepthStencil, Blend, Color)
    const u64 va_arr = 0x2400'0000ULL;
    for (u32 i = 0; i < 3; ++i) {
        guest.CallArm64(fn_va_def, va_arr + i * sizeof(VertexAttribStatePod));
        guest.CallArm64(fn_va_str, va_arr + i * sizeof(VertexAttribStatePod), 0);
    }
    guest.CallArm64(fn_va_fmt, va_arr + 0 * sizeof(VertexAttribStatePod),
                    static_cast<u32>(Format::RGB32F), 0);
    guest.CallArm64(fn_va_fmt, va_arr + 1 * sizeof(VertexAttribStatePod),
                    static_cast<u32>(Format::RGBA32F), 12);
    guest.CallArm64(fn_va_fmt, va_arr + 2 * sizeof(VertexAttribStatePod),
                    static_cast<u32>(Format::RG32F), 28);

    const u64 vs_state = 0x2400'0100ULL;
    guest.CallArm64(fn_vs_def, vs_state);
    guest.CallArm64(fn_vs_stride, vs_state, sizeof(Vertex));

    const u64 ds_on = 0x2400'0200ULL;
    guest.CallArm64(fn_ds_def, ds_on);
    guest.CallArm64(fn_ds_test, ds_on, NVN_TRUE);
    guest.CallArm64(fn_ds_write, ds_on, NVN_TRUE);
    guest.CallArm64(fn_ds_fn, ds_on, static_cast<u32>(CompareFunc::Less));

    const u64 ds_off = 0x2400'0240ULL;
    guest.CallArm64(fn_ds_def, ds_off);

    const u64 blend_alpha = 0x2400'0300ULL;
    guest.CallArm64(fn_blend_def, blend_alpha);
    guest.CallArm64(fn_blend_fn, blend_alpha, static_cast<u32>(BlendFunc::SrcAlpha),
                    static_cast<u32>(BlendFunc::OneMinusSrcAlpha), static_cast<u32>(BlendFunc::One),
                    static_cast<u32>(BlendFunc::Zero));
    guest.CallArm64(fn_blend_eq, blend_alpha, static_cast<u32>(BlendEquation::Add),
                    static_cast<u32>(BlendEquation::Add));

    const u64 color_noblend = 0x2400'0380ULL;
    guest.CallArm64(fn_color_def, color_noblend);
    const u64 color_blend = 0x2400'03C0ULL;
    guest.CallArm64(fn_color_def, color_blend);
    guest.CallArm64(fn_color_en, color_blend, 0, NVN_TRUE);

    // 7. Record Command Buffer entirely via ARM64 calls!
    REQUIRE(guest.CallArm64(fn_cb_init, cmd_buf, device) == NVN_TRUE);
    guest.CallArm64(fn_cb_begin, cmd_buf);

    // Upload 2x2 checkerboard texture
    const u64 copy_region_addr = 0x2400'0400ULL;
    const CopyRegion tex_region{0, 0, 0, 2, 2, 1};
    mem.Write(copy_region_addr, tex_region);
    guest.CallArm64(fn_cb_copy_bt, cmd_buf, tex_src_gpu, checker_tex, 0, copy_region_addr, 0);

    // Set render targets & clear
    const u64 rt_arr = 0x2400'0480ULL;
    mem.Write(rt_arr, color_rt);
    guest.CallArm64(fn_cb_rt, cmd_buf, 1, rt_arr, 0, depth_rt, 0);
    guest.CallArm64(fn_cb_vp, cmd_buf, 0, 0, 64, 64);
    guest.CallArm64(fn_cb_sc, cmd_buf, 0, 0, 64, 64);

    const u64 clear_rgba_addr = 0x2400'0500ULL;
    const std::array<f32, 4> clear_col{0.0f, 0.0f, 0.5f, 1.0f};
    mem.WriteBytes(clear_rgba_addr, clear_col.data(), sizeof(clear_col));
    guest.CallArm64(fn_cb_cc, cmd_buf, 0, clear_rgba_addr, 0xF);
    guest.CallArm64(fn_cb_cd, cmd_buf, NVN_TRUE, 0, 0, 0, 0, 1.0f);

    const u64 fn_dev_tex_handle = resolve("nvnDeviceGetTextureHandle");
    const u64 fn_tp_init = resolve("nvnTexturePoolInitialize");
    const u64 fn_tp_reg = resolve("nvnTexturePoolRegisterTexture");
    const u64 fn_sp_init = resolve("nvnSamplerPoolInitialize");
    const u64 fn_sp_reg = resolve("nvnSamplerPoolRegisterSampler");
    const u64 fn_cb_tp = resolve("nvnCommandBufferSetTexturePool");
    const u64 fn_cb_sp = resolve("nvnCommandBufferSetSamplerPool");
    const u64 tex_pool_obj = 0x2400'0580ULL;
    const u64 smp_pool_obj = 0x2400'05C0ULL;
    REQUIRE(guest.CallArm64(fn_tp_init, tex_pool_obj, pool, 0, 16) == NVN_TRUE);
    REQUIRE(guest.CallArm64(fn_sp_init, smp_pool_obj, pool, 0, 16) == NVN_TRUE);
    guest.CallArm64(fn_tp_reg, tex_pool_obj, 1, checker_tex, 0);
    guest.CallArm64(fn_sp_reg, smp_pool_obj, 2, sampler);
    const u64 packed_tex_handle = guest.CallArm64(fn_dev_tex_handle, device, 1, 2);
    REQUIRE(packed_tex_handle != 0);

    // Bind common program & vertex state
    guest.CallArm64(fn_cb_prog, cmd_buf, program, static_cast<u32>(ShaderStageBits::AllGraphics));
    guest.CallArm64(fn_cb_va, cmd_buf, 3, va_arr);
    guest.CallArm64(fn_cb_vs, cmd_buf, 1, vs_state);
    guest.CallArm64(fn_cb_vb, cmd_buf, 0, vbo_gpu, sizeof(verts));
    guest.CallArm64(fn_cb_tp, cmd_buf, tex_pool_obj);
    guest.CallArm64(fn_cb_sp, cmd_buf, smp_pool_obj);
    guest.CallArm64(fn_cb_tex, cmd_buf, static_cast<u32>(ShaderStage::Fragment), 0,
                    packed_tex_handle);

    // Draw 1: Direct red triangle (z=0.8), Depth ON, Blend OFF
    guest.CallArm64(fn_cb_ds, cmd_buf, ds_on);
    guest.CallArm64(fn_cb_color, cmd_buf, color_noblend);
    guest.CallArm64(fn_cb_ubo, cmd_buf, static_cast<u32>(ShaderStage::Vertex), 0, ubo_solid_gpu,
                    256);
    guest.CallArm64(fn_cb_draw, cmd_buf, static_cast<u32>(DrawPrimitive::Triangles), 0, 3);

    // Draw 2: Indexed checkerboard textured quad (z=0.5 < 0.8), Depth ON, Blend OFF
    guest.CallArm64(fn_cb_ubo, cmd_buf, static_cast<u32>(ShaderStage::Vertex), 0, ubo_tex_gpu, 256);
    guest.CallArm64(fn_cb_draw_el, cmd_buf, static_cast<u32>(DrawPrimitive::Triangles),
                    static_cast<u32>(IndexType::UnsignedShort), 6, ibo_gpu);

    // Draw 3: Far yellow triangle (z=0.9 > 0.8 & 0.5) — MUST be depth-occluded by Draw 1 & Draw 2!
    guest.CallArm64(fn_cb_ubo, cmd_buf, static_cast<u32>(ShaderStage::Vertex), 0, ubo_solid_gpu,
                    256);
    guest.CallArm64(fn_cb_draw, cmd_buf, static_cast<u32>(DrawPrimitive::Triangles), 7, 3);

    // Draw 4: Alpha-blended blue quad (alpha=0.5) over pure-red patch, Depth OFF, Blend ON
    guest.CallArm64(fn_cb_ds, cmd_buf, ds_off);
    guest.CallArm64(fn_cb_blend, cmd_buf, blend_alpha);
    guest.CallArm64(fn_cb_color, cmd_buf, color_blend);
    guest.CallArm64(fn_cb_draw_el, cmd_buf, static_cast<u32>(DrawPrimitive::Triangles),
                    static_cast<u32>(IndexType::UnsignedShort), 6, ibo_gpu + 6 * sizeof(u16));

    const u64 cmd_handle = guest.CallArm64(fn_cb_end, cmd_buf);
    REQUIRE(cmd_handle != 0);

    // 8. Submit, FenceSync, SyncWait, Present, Finish!
    const u64 handles_arr = 0x2400'0600ULL;
    mem.Write(handles_arr, cmd_handle);
    guest.CallArm64(fn_q_submit, queue, 1, handles_arr);
    guest.CallArm64(fn_q_fence, queue, sync_obj,
                    static_cast<u32>(SyncCondition::AllGpuCommandsComplete), 0);
    const u64 wait_res = guest.CallArm64(fn_sync_wait, sync_obj, NVN_WAIT_TIMEOUT_MAXIMUM);
    REQUIRE((wait_res == static_cast<u64>(SyncWaitResult::AlreadySignaled) ||
             wait_res == static_cast<u64>(SyncWaitResult::ConditionSatisfied)));
    guest.CallArm64(fn_q_present, queue, window, acquired_idx);
    guest.CallArm64(fn_q_finish, queue);

    // 9. Verify bypass proof metrics
    const auto& st = runtime.Stats();
    REQUIRE(st.bypassed_gpu_emulation);
    REQUIRE(st.direct_draws == 4);
    REQUIRE(st.direct_submits == 1);
    REQUIRE(st.direct_copies == 1);
    REQUIRE(st.direct_presents == 1);
    REQUIRE(st.unsupported_calls == 0);
    REQUIRE(st.pipelines_created >= 2);

    // 10. Read back presented 64x64 RGBA8 pixels and verify EVERY feature!
    std::vector<u8> pixels;
    u32 width = 0;
    u32 height = 0;
    REQUIRE(runtime.ReadLastPresentedPixels(window, mem, pixels, width, height));
    REQUIRE(width == 64);
    REQUIRE(height == 64);
    REQUIRE(pixels.size() == 64 * 64 * 4);

    auto pixel_at = [&](u32 x, u32 y) -> std::array<u8, 4> {
        const std::size_t off = (static_cast<std::size_t>(y) * width + x) * 4;
        return {pixels[off + 0], pixels[off + 1], pixels[off + 2], pixels[off + 3]};
    };

    // (a) Direct red triangle region (unoccluded by Draw 3's z=0.9 yellow!):
    // NDC (-0.7, -0.7) -> pixel (9, 9)
    const auto red_px = pixel_at(9, 9);
    REQUIRE(red_px[0] >= 250);
    REQUIRE(red_px[1] <= 5);
    REQUIRE(red_px[2] <= 5);

    // (b) Far yellow triangle at z=0.9 visible ONLY in empty corner (NDC (0.85, 0.85) -> pixel (59, 59)):
    const auto yellow_px = pixel_at(59, 59);
    REQUIRE(yellow_px[0] >= 250);
    REQUIRE(yellow_px[1] >= 250);
    REQUIRE(yellow_px[2] <= 5);

    // (c) Indexed checkerboard textured quad at z=0.5 (occludes red triangle AND yellow):
    // Quad NDC x in [-0.3, 0.7] -> px [22..54], y in [-0.5, 0.5] -> px [16..48]
    // Top-left quadrant of quad (u~0.25, v~0.25) -> texel (0,0) = WHITE (255,255,255)
    const auto white_px = pixel_at(30, 24);
    REQUIRE(white_px[0] >= 250);
    REQUIRE(white_px[1] >= 250);
    REQUIRE(white_px[2] >= 250);

    // Top-right quadrant of quad (u~0.75, v~0.25) -> texel (1,0) = GREEN (0,255,0)
    const auto green_px = pixel_at(46, 24);
    REQUIRE(green_px[0] <= 5);
    REQUIRE(green_px[1] >= 250);
    REQUIRE(green_px[2] <= 5);

    // (d) Alpha-blended blue (0,0,1,0.5) over red (1,0,0,1) -> PURPLE (~128, 0, ~128):
    // Blended patch NDC x in [-0.85, -0.45] -> px [5..17], y in [-0.2, 0.2] -> px [26..38]
    const auto blend_px = pixel_at(11, 32);
    REQUIRE(blend_px[0] >= 120);
    REQUIRE(blend_px[0] <= 136);
    REQUIRE(blend_px[1] <= 5);
    REQUIRE(blend_px[2] >= 120);
    REQUIRE(blend_px[2] <= 136);

    // 11. Multi-frame pipeline cache hit verification + CPU overhead microbenchmark (50 frames)
    const u64 pipelines_after_frame1 = st.pipelines_created;
    const auto t0 = std::chrono::steady_clock::now();
    constexpr u32 kBenchFrames = 50;
    for (u32 f = 0; f < kBenchFrames; ++f) {
        guest.CallArm64(fn_q_submit, queue, 1, handles_arr);
    }
    guest.CallArm64(fn_q_finish, queue);
    const auto t1 = std::chrono::steady_clock::now();
    const double total_us =
        std::chrono::duration<double, std::micro>(t1 - t0).count();
    REQUIRE(st.pipelines_created == pipelines_after_frame1); // Zero recompilations!
    REQUIRE(st.pipeline_cache_hits >= kBenchFrames * 4ULL);
    REQUIRE(st.direct_draws == 4 + kBenchFrames * 4ULL);
    std::printf("[DirectNVN Bench] %u frames (%u draws): total=%.1f us, avg=%.2f us/frame, "
                "%.2f us/draw, pipelines=%llu, cache_hits=%llu\n",
                kBenchFrames, kBenchFrames * 4U, total_us, total_us / kBenchFrames,
                total_us / (kBenchFrames * 4.0),
                static_cast<unsigned long long>(st.pipelines_created),
                static_cast<unsigned long long>(st.pipeline_cache_hits));
}

TEST_CASE("Direct NVN compute dispatch, buffer copy, barriers, coherency, and deferred destruction",
          "[direct_nvn][compute][coherency]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN compute/coherency test: no headless Vulkan device available");
        return;
    }

    SyntheticGuestMemory mem;
    DirectNvnRuntime runtime(*vk.device, *vk.allocator);
    SyntheticGuestRunner guest(mem, runtime);

    u64 next_str = 0x2000'0000ULL;
    auto put_str = [&](std::string_view s) {
        const u64 addr = next_str;
        mem.WriteCString(addr, s);
        next_str += ((s.size() + 8) & ~std::size_t{7});
        return addr;
    };

    const u64 fn_get_proc =
        guest.CallArm64(guest.BootstrapAddr(), put_str("nvnDeviceGetProcAddress"));
    REQUIRE(fn_get_proc != 0);

    const u64 device = 0x2100'0100ULL;
    auto resolve = [&](std::string_view name) {
        const u64 p = guest.CallArm64(fn_get_proc, device, put_str(name));
        REQUIRE(p != 0);
        return p;
    };

    const u64 fn_dev_b_def = resolve("nvnDeviceBuilderSetDefaults");
    const u64 fn_dev_init = resolve("nvnDeviceInitialize");
    const u64 fn_q_b_def = resolve("nvnQueueBuilderSetDefaults");
    const u64 fn_q_b_dev = resolve("nvnQueueBuilderSetDevice");
    const u64 fn_q_init = resolve("nvnQueueInitialize");
    const u64 fn_q_submit = resolve("nvnQueueSubmitCommands");
    const u64 fn_q_fence = resolve("nvnQueueFenceSync");
    const u64 fn_q_finish = resolve("nvnQueueFinish");
    const u64 fn_sync_init = resolve("nvnSyncInitialize");
    const u64 fn_sync_wait = resolve("nvnSyncWait");
    const u64 fn_mp_b_def = resolve("nvnMemoryPoolBuilderSetDefaults");
    const u64 fn_mp_b_dev = resolve("nvnMemoryPoolBuilderSetDevice");
    const u64 fn_mp_b_stor = resolve("nvnMemoryPoolBuilderSetStorage");
    const u64 fn_mp_b_flags = resolve("nvnMemoryPoolBuilderSetFlags");
    const u64 fn_mp_init = resolve("nvnMemoryPoolInitialize");
    const u64 fn_mp_flush = resolve("nvnMemoryPoolFlushMappedRange");
    const u64 fn_mp_inval = resolve("nvnMemoryPoolInvalidateMappedRange");
    const u64 fn_mp_addr = resolve("nvnMemoryPoolGetBufferAddress");
    const u64 fn_mp_fin = resolve("nvnMemoryPoolFinalize");
    const u64 fn_prog_init = resolve("nvnProgramInitialize");
    const u64 fn_prog_set = resolve("nvnProgramSetShaders");
    const u64 fn_prog_fin = resolve("nvnProgramFinalize");
    const u64 fn_cb_init = resolve("nvnCommandBufferInitialize");
    const u64 fn_cb_begin = resolve("nvnCommandBufferBeginRecording");
    const u64 fn_cb_end = resolve("nvnCommandBufferEndRecording");
    const u64 fn_cb_prog = resolve("nvnCommandBufferBindProgram");
    const u64 fn_cb_ssbo = resolve("nvnCommandBufferBindStorageBuffer");
    const u64 fn_cb_copy_bb = resolve("nvnCommandBufferCopyBufferToBuffer");
    const u64 fn_cb_barrier = resolve("nvnCommandBufferBarrier");
    const u64 fn_cb_dispatch = resolve("nvnCommandBufferDispatchCompute");

    const u64 dev_builder = 0x2100'0000ULL;
    const u64 q_builder = 0x2100'0200ULL;
    const u64 queue = 0x2100'0300ULL;
    const u64 sync_obj = 0x2100'0400ULL;
    const u64 mp_builder = 0x2100'0500ULL;
    const u64 pool = 0x2100'0600ULL;
    const u64 program = 0x2100'0700ULL;
    const u64 cmd_buf = 0x2100'0800ULL;

    guest.CallArm64(fn_dev_b_def, dev_builder);
    REQUIRE(guest.CallArm64(fn_dev_init, device, dev_builder) == NVN_TRUE);
    guest.CallArm64(fn_q_b_def, q_builder);
    guest.CallArm64(fn_q_b_dev, q_builder, device);
    REQUIRE(guest.CallArm64(fn_q_init, queue, q_builder) == NVN_TRUE);
    REQUIRE(guest.CallArm64(fn_sync_init, sync_obj, device) == NVN_TRUE);

    // Seed 64 u32 inputs at offset 0 of pool; destination buffer at offset 0x400
    constexpr u64 kPoolStorage = 0x3100'0000ULL;
    constexpr u64 kPoolSize = 4096ULL;
    constexpr u32 kCount = 64;
    std::array<u32, kCount> input{};
    for (u32 i = 0; i < kCount; ++i) {
        input[i] = i + 10U;
    }
    mem.WriteBytes(kPoolStorage, input.data(), sizeof(input));

    guest.CallArm64(fn_mp_b_def, mp_builder);
    guest.CallArm64(fn_mp_b_dev, mp_builder, device);
    guest.CallArm64(fn_mp_b_stor, mp_builder, kPoolStorage, kPoolSize);
    guest.CallArm64(fn_mp_b_flags, mp_builder,
                    static_cast<u32>(MemoryPoolFlags::CpuCached) |
                        static_cast<u32>(MemoryPoolFlags::GpuCached));
    REQUIRE(guest.CallArm64(fn_mp_init, pool, mp_builder) == NVN_TRUE);
    guest.CallArm64(fn_mp_flush, pool, 0, kPoolSize);
    const u64 pool_gpu = guest.CallArm64(fn_mp_addr, pool);
    REQUIRE(pool_gpu != 0);

    // Load validated compute SPIR-V
    const u64 cs_spv_vaddr = 0x2300'0000ULL;
    const u64 cs_hdr_vaddr = 0x2302'0000ULL;
    const u64 stage_vaddr = 0x2302'0100ULL;
    mem.WriteBytes(cs_spv_vaddr, DirectNvnProofShaders::kProofCompSpirv,
                   sizeof(DirectNvnProofShaders::kProofCompSpirv));
    const DirectSpirvShaderHeader cs_hdr{
        kDirectSpirvMagic, static_cast<u32>(ShaderStage::Compute),
        static_cast<u32>(sizeof(DirectNvnProofShaders::kProofCompSpirv)), 0, cs_spv_vaddr};
    mem.Write(cs_hdr_vaddr, cs_hdr);
    const ShaderDataGuest stage{0, cs_hdr_vaddr};
    mem.Write(stage_vaddr, stage);
    REQUIRE(guest.CallArm64(fn_prog_init, program, device) == NVN_TRUE);
    REQUIRE(guest.CallArm64(fn_prog_set, program, 1, stage_vaddr) == NVN_TRUE);

    // Record: CopyBufferToBuffer(0 -> 0x400) -> Barrier -> DispatchCompute(4x1x1 on 0x400) -> Barrier
    REQUIRE(guest.CallArm64(fn_cb_init, cmd_buf, device) == NVN_TRUE);
    guest.CallArm64(fn_cb_begin, cmd_buf);
    guest.CallArm64(fn_cb_copy_bb, cmd_buf, pool_gpu, pool_gpu + 0x400, kCount * sizeof(u32), 0);
    guest.CallArm64(fn_cb_barrier, cmd_buf, 0xFF);
    guest.CallArm64(fn_cb_prog, cmd_buf, program, static_cast<u32>(ShaderStageBits::Compute));
    guest.CallArm64(fn_cb_ssbo, cmd_buf, static_cast<u32>(ShaderStage::Compute), 0,
                    pool_gpu + 0x400, kCount * sizeof(u32));
    guest.CallArm64(fn_cb_dispatch, cmd_buf, 4, 1, 1); // 4 * 16 = 64 invocations
    guest.CallArm64(fn_cb_barrier, cmd_buf, 0xFF);
    const u64 cmd_handle = guest.CallArm64(fn_cb_end, cmd_buf);
    REQUIRE(cmd_handle != 0);

    const u64 handles_arr = 0x2400'0600ULL;
    mem.Write(handles_arr, cmd_handle);
    guest.CallArm64(fn_q_submit, queue, 1, handles_arr);
    guest.CallArm64(fn_q_fence, queue, sync_obj,
                    static_cast<u32>(SyncCondition::AllGpuCommandsComplete), 0);
    const u64 w = guest.CallArm64(fn_sync_wait, sync_obj, NVN_WAIT_TIMEOUT_MAXIMUM);
    REQUIRE((w == static_cast<u64>(SyncWaitResult::AlreadySignaled) ||
             w == static_cast<u64>(SyncWaitResult::ConditionSatisfied)));

    // Invalidate guest range and verify GPU-computed SSBO output
    guest.CallArm64(fn_mp_inval, pool, 0x400, kCount * sizeof(u32));
    std::array<u32, kCount> output{};
    REQUIRE(mem.ReadBytes(kPoolStorage + 0x400, output.data(), sizeof(output)));
    for (u32 i = 0; i < kCount; ++i) {
        REQUIRE(output[i] == (i + 10U) * 3U + 7U);
    }

    // Verify stats & deferred destruction safety while in-flight
    REQUIRE(runtime.Stats().direct_copies == 1);
    REQUIRE(runtime.Stats().direct_dispatches == 1);
    REQUIRE(runtime.Stats().unsupported_calls == 0);

    // Queue another submit, finalize program & pool while in-flight, then finish cleanly!
    guest.CallArm64(fn_q_submit, queue, 1, handles_arr);
    guest.CallArm64(fn_prog_fin, program);
    guest.CallArm64(fn_mp_fin, pool);
    REQUIRE(guest.CallArm64(fn_mp_addr, pool) == 0);
    guest.CallArm64(fn_q_finish, queue);
}

TEST_CASE("Direct NVN packed NVNtextureHandle pools, timed SyncWait, and Maxwell binary shader "
          "translation",
          "[direct_nvn][pool][shader_recompiler]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN pool/Maxwell shader test: no headless Vulkan device available");
        return;
    }

    SyntheticGuestMemory mem;
    DirectNvnRuntime runtime(*vk.device, *vk.allocator);
    SyntheticGuestRunner guest(mem, runtime);

    u64 next_str = 0x2000'0000ULL;
    auto put_str = [&](std::string_view s) {
        const u64 addr = next_str;
        mem.WriteCString(addr, s);
        next_str += ((s.size() + 8) & ~std::size_t{7});
        return addr;
    };

    const u64 fn_get_proc =
        guest.CallArm64(guest.BootstrapAddr(), put_str("nvnDeviceGetProcAddress"));
    const u64 device = 0x2100'0100ULL;
    auto resolve = [&](std::string_view name) {
        const u64 p = guest.CallArm64(fn_get_proc, device, put_str(name));
        REQUIRE(p != 0);
        return p;
    };

    const u64 fn_dev_b_def = resolve("nvnDeviceBuilderSetDefaults");
    const u64 fn_dev_init = resolve("nvnDeviceInitialize");
    const u64 fn_dev_tex_h = resolve("nvnDeviceGetTextureHandle");
    const u64 fn_tp_init = resolve("nvnTexturePoolInitialize");
    const u64 fn_tp_reg = resolve("nvnTexturePoolRegisterTexture");
    const u64 fn_sp_init = resolve("nvnSamplerPoolInitialize");
    const u64 fn_sp_reg = resolve("nvnSamplerPoolRegisterSampler");
    const u64 fn_prog_init = resolve("nvnProgramInitialize");
    const u64 fn_prog_set = resolve("nvnProgramSetShaders");

    const u64 dev_builder = 0x2100'0000ULL;
    const u64 tex_pool = 0x2100'0200ULL;
    const u64 smp_pool = 0x2100'0300ULL;
    const u64 program = 0x2100'0400ULL;

    guest.CallArm64(fn_dev_b_def, dev_builder);
    REQUIRE(guest.CallArm64(fn_dev_init, device, dev_builder) == NVN_TRUE);

    // 1. Verify NVNtexturePool / NVNsamplerPool + packed NVNtextureHandle bit layout
    REQUIRE(guest.CallArm64(fn_tp_init, tex_pool, 0, 0, 256) == NVN_TRUE);
    REQUIRE(guest.CallArm64(fn_sp_init, smp_pool, 0, 0, 64) == NVN_TRUE);
    const u64 packed = guest.CallArm64(fn_dev_tex_h, device, 7, 3);
    REQUIRE((packed & 0xFFFFFULL) == 7ULL);
    REQUIRE(((packed >> 20) & 0xFFFULL) == 3ULL);
    (void)fn_tp_reg;
    (void)fn_sp_reg;

    // 2. Real Maxwell binary compute shader -> shader_recompiler -> SPIR-V -> VkShaderModule!
    // Block 0: scheduling word (0x0000000000000000) + Maxwell EXIT (0xE30000000007000F)
    const std::array<u64, 4> maxwell_exit_cs{
        0x0000000000000000ULL, // scheduling word
        0xE30000000007000FULL, // EXIT (unconditional, predicate PT)
        0x50B0000000070F00ULL, // NOP
        0x50B0000000070F00ULL, // NOP
    };
    const u64 bin_vaddr = 0x2300'0000ULL;
    const u64 hdr_vaddr = 0x2301'0000ULL;
    const u64 stage_vaddr = 0x2301'0100ULL;
    mem.WriteBytes(bin_vaddr, maxwell_exit_cs.data(), sizeof(maxwell_exit_cs));
    const DirectSpirvShaderHeader mx_hdr{
        kMaxwellBinaryMagic, static_cast<u32>(ShaderStage::Compute),
        static_cast<u32>(sizeof(maxwell_exit_cs)), 0, bin_vaddr};
    mem.Write(hdr_vaddr, mx_hdr);
    const ShaderDataGuest stage{0, hdr_vaddr};
    mem.Write(stage_vaddr, stage);

    REQUIRE(guest.CallArm64(fn_prog_init, program, device) == NVN_TRUE);
    REQUIRE(guest.CallArm64(fn_prog_set, program, 1, stage_vaddr) == NVN_TRUE);

    // 3. Real Switch 2 Ampere compute EXIT -> Ampere::LowerToMaxwellWith -> SPIR-V -> VkShaderModule!
    const std::array<u64, 2> ampere_exit_cs{
        0x000000000000794DULL, // op = 0x94d (EXIT), native_predicate = 7 (PT)
        0x0000000003800000ULL, // Bits(87, 4) = 7 (unconditional)
    };
    const u64 amp_bin_vaddr = 0x2302'0000ULL;
    const u64 amp_hdr_vaddr = 0x2303'0000ULL;
    const u64 amp_stage_vaddr = 0x2303'0100ULL;
    mem.WriteBytes(amp_bin_vaddr, ampere_exit_cs.data(), sizeof(ampere_exit_cs));
    const DirectSpirvShaderHeader amp_hdr{
        kAmpereBinaryMagic, static_cast<u32>(ShaderStage::Compute),
        static_cast<u32>(sizeof(ampere_exit_cs)), 0, amp_bin_vaddr};
    mem.Write(amp_hdr_vaddr, amp_hdr);
    const ShaderDataGuest amp_stage{0, amp_hdr_vaddr};
    mem.Write(amp_stage_vaddr, amp_stage);
    REQUIRE(guest.CallArm64(fn_prog_set, program, 1, amp_stage_vaddr) == NVN_TRUE);

    // 4. Truncated / OOB Maxwell binary must fail cleanly (no hang / no crash)
    const std::array<u8, 8> too_short_cs{};
    const auto bad_res =
        TranslateMaxwellBinaryToSpirv(ShaderStage::Compute, too_short_cs, *vk.device);
    REQUIRE_FALSE(bad_res.ok);

    // 5. Live PresentCallback & external VkQueue submit mutex bridge verification
    std::mutex ext_queue_mtx;
    runtime.SetQueueSubmitMutex(&ext_queue_mtx);
    bool callback_fired = false;
    u32 cb_width = 0;
    u32 cb_height = 0;
    VkImage cb_image = VK_NULL_HANDLE;
    VkImageView cb_view = VK_NULL_HANDLE;
    runtime.SetPresentCallback([&](VkImage img, VkImageView view, VkFormat, u32 w, u32 h) {
        callback_fired = true;
        cb_image = img;
        cb_view = view;
        cb_width = w;
        cb_height = h;
    });

    const u64 fn_q_b_def = resolve("nvnQueueBuilderSetDefaults");
    const u64 fn_q_b_dev = resolve("nvnQueueBuilderSetDevice");
    const u64 fn_q_init = resolve("nvnQueueInitialize");
    const u64 fn_q_present = resolve("nvnQueuePresentTexture");
    const u64 fn_tex_b_def = resolve("nvnTextureBuilderSetDefaults");
    const u64 fn_tex_b_dev = resolve("nvnTextureBuilderSetDevice");
    const u64 fn_tex_b_tgt = resolve("nvnTextureBuilderSetTarget");
    const u64 fn_tex_b_fmt = resolve("nvnTextureBuilderSetFormat");
    const u64 fn_tex_b_sz = resolve("nvnTextureBuilderSetSize2D");
    const u64 fn_tex_init = resolve("nvnTextureInitialize");
    const u64 fn_win_b_def = resolve("nvnWindowBuilderSetDefaults");
    const u64 fn_win_b_dev = resolve("nvnWindowBuilderSetDevice");
    const u64 fn_win_b_tex = resolve("nvnWindowBuilderSetTextures");
    const u64 fn_win_init = resolve("nvnWindowInitialize");

    const u64 q_b = 0x2100'0500ULL;
    const u64 q_obj = 0x2100'0600ULL;
    const u64 t_b = 0x2100'0700ULL;
    const u64 t_obj = 0x2100'0800ULL;
    const u64 w_b = 0x2100'0900ULL;
    const u64 w_obj = 0x2100'0A00ULL;
    const u64 w_arr = 0x2100'0B00ULL;

    guest.CallArm64(fn_q_b_def, q_b);
    guest.CallArm64(fn_q_b_dev, q_b, device);
    REQUIRE(guest.CallArm64(fn_q_init, q_obj, q_b) == NVN_TRUE);
    guest.CallArm64(fn_tex_b_def, t_b);
    guest.CallArm64(fn_tex_b_dev, t_b, device);
    guest.CallArm64(fn_tex_b_tgt, t_b, static_cast<u32>(TextureTarget::Target2D));
    guest.CallArm64(fn_tex_b_fmt, t_b, static_cast<u32>(Format::RGBA8));
    guest.CallArm64(fn_tex_b_sz, t_b, 32, 16);
    REQUIRE(guest.CallArm64(fn_tex_init, t_obj, t_b) == NVN_TRUE);
    mem.Write(w_arr, t_obj);
    guest.CallArm64(fn_win_b_def, w_b);
    guest.CallArm64(fn_win_b_dev, w_b, device);
    guest.CallArm64(fn_win_b_tex, w_b, 1, w_arr);
    REQUIRE(guest.CallArm64(fn_win_init, w_obj, w_b) == NVN_TRUE);

    guest.CallArm64(fn_q_present, q_obj, w_obj, 0);
    REQUIRE(callback_fired);
    REQUIRE(cb_image != VK_NULL_HANDLE);
    REQUIRE(cb_view != VK_NULL_HANDLE);
    REQUIRE(cb_width == 32);
    REQUIRE(cb_height == 16);
    runtime.SetQueueSubmitMutex(nullptr);

    // 6. Verify ParseNvnShaderControl recognizes raw 0x50-byte Maxwell SPH + synthetic headers
    std::array<u8, 0x50> raw_sph{};
    // sph_type = 1 (bits 0..4), shader_type = Fragment (5, bits 10..13)
    const u32 common0 = 1U | (5U << 10);
    std::memcpy(raw_sph.data(), &common0, sizeof(common0));
    const auto parsed_sph = ParseNvnShaderControl(raw_sph, 0x1'0000'1000ULL);
    REQUIRE(parsed_sph.format == NvnControlFormat::RawMaxwellSph);
    REQUIRE(parsed_sph.stage == ShaderStage::Fragment);
    REQUIRE(parsed_sph.payload_vaddr == 0x1'0000'1000ULL);
}

TEST_CASE("Direct NVN Phase 6a/6b: TextureWriteTexels, packed PODs, separate handles, UBO update",
          "[direct_nvn][phase6]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN Phase 6 test: no headless Vulkan device available");
        return;
    }
    std::mutex submit_mtx;
    SyntheticGuestMemory mem;
    DirectNvnRuntime runtime(*vk.device, *vk.allocator, &submit_mtx);
    SyntheticGuestRunner guest(mem, runtime);

    const u64 name_buf = 0x2000'0000ULL;
    const u64 fn_get_proc =
        guest.CallArm64(guest.BootstrapAddr(), [&]() {
            mem.WriteCString(name_buf, "nvnDeviceGetProcAddress");
            return name_buf;
        }());
    auto resolve = [&](std::string_view name) -> u64 {
        mem.WriteCString(name_buf, name);
        return guest.CallArm64(fn_get_proc, 0, name_buf);
    };

    // 1. DeviceGetInteger with device == NULL for API major/minor version
    const u64 fn_dev_int = resolve("nvnDeviceGetInteger");
    const u64 out_int = 0x2000'0200ULL;
    s32 major_ver = 0;
    s32 minor_ver = 0;
    guest.CallArm64(fn_dev_int, 0, 0, out_int);
    REQUIRE(mem.Read(out_int, major_ver));
    REQUIRE(major_ver == 55);
    guest.CallArm64(fn_dev_int, 0, 1, out_int);
    REQUIRE(mem.Read(out_int, minor_ver));
    REQUIRE(minor_ver == 100);

    // 2. Initialize Device + MemoryPool + Buffer + Texture
    const u64 dev_b = 0x2000'0300ULL;
    const u64 device = 0x2000'0400ULL;
    guest.CallArm64(resolve("nvnDeviceBuilderSetDefaults"), dev_b);
    REQUIRE(guest.CallArm64(resolve("nvnDeviceInitialize"), device, dev_b) == NVN_TRUE);

    const u64 sep_tex = guest.CallArm64(resolve("nvnDeviceGetSeparateTextureHandle"), device, 42);
    const u64 sep_smp = guest.CallArm64(resolve("nvnDeviceGetSeparateSamplerHandle"), device, 7);
    const u64 combined = guest.CallArm64(resolve("nvnDeviceGetTextureHandle"), device, 42, 7);
    REQUIRE((sep_tex | sep_smp) == combined);

    // 3. Packed ABI PODs never overwrite adjacent guest state objects
    const u64 state_base = 0x2000'0500ULL;
    const u64 blend_addr = state_base;
    const u64 color_addr = blend_addr + sizeof(BlendStatePod);
    const u64 cmask_addr = color_addr + sizeof(ColorStatePod);
    const u64 ms_addr = cmask_addr + sizeof(ChannelMaskStatePod);
    guest.CallArm64(resolve("nvnBlendStateSetDefaults"), blend_addr);
    guest.CallArm64(resolve("nvnColorStateSetDefaults"), color_addr);
    guest.CallArm64(resolve("nvnChannelMaskStateSetDefaults"), cmask_addr);
    guest.CallArm64(resolve("nvnMultisampleStateSetDefaults"), ms_addr);
    guest.CallArm64(resolve("nvnColorStateSetBlendEnable"), color_addr, 0, NVN_TRUE);
    guest.CallArm64(resolve("nvnChannelMaskStateSetChannelMask"), cmask_addr, 0, NVN_TRUE,
                    NVN_FALSE, NVN_TRUE, NVN_FALSE);
    guest.CallArm64(resolve("nvnMultisampleStateSetAlphaToCoverageEnable"), ms_addr, NVN_TRUE);

    ColorStatePod cs{};
    ChannelMaskStatePod cm{};
    MultisampleStatePod ms{};
    REQUIRE(mem.Read(color_addr, cs));
    REQUIRE(mem.Read(cmask_addr, cm));
    REQUIRE(mem.Read(ms_addr, ms));
    REQUIRE(cs.blend_enable_mask == 1U);
    REQUIRE((cm.mask & 0xFU) == 0x5U);
    REQUIRE(ms.alpha_to_coverage_enable == 1U);

    // 4. VertexAttribStatePod defaults to disabled Format::None
    const u64 va_addr = 0x2000'0600ULL;
    guest.CallArm64(resolve("nvnVertexAttribStateSetDefaults"), va_addr);
    VertexAttribStatePod va{};
    REQUIRE(mem.Read(va_addr, va));
    REQUIRE_FALSE(va.Enabled());
    guest.CallArm64(resolve("nvnVertexAttribStateSetFormat"), va_addr,
                    static_cast<u32>(Format::RGBA32F), 16);
    REQUIRE(mem.Read(va_addr, va));
    REQUIRE(va.Enabled());
    REQUIRE(va.relative_offset == 16);

    // 5. TextureWriteTexels valid upload + OOB rejection
    const u64 t_b = 0x2000'0700ULL;
    const u64 tex_obj = 0x2000'0800ULL;
    guest.CallArm64(resolve("nvnTextureBuilderSetDefaults"), t_b);
    guest.CallArm64(resolve("nvnTextureBuilderSetDevice"), t_b, device);
    guest.CallArm64(resolve("nvnTextureBuilderSetTarget"), t_b,
                    static_cast<u32>(TextureTarget::Target2D));
    guest.CallArm64(resolve("nvnTextureBuilderSetFormat"), t_b, static_cast<u32>(Format::RGBA8));
    guest.CallArm64(resolve("nvnTextureBuilderSetSize2D"), t_b, 4, 4);
    REQUIRE(guest.CallArm64(resolve("nvnTextureInitialize"), tex_obj, t_b) == NVN_TRUE);

    const u64 pixels_addr = 0x2000'1000ULL;
    std::array<u32, 16> pixels{};
    pixels.fill(0xFF00FF00U);
    mem.WriteBytes(pixels_addr, pixels.data(), sizeof(pixels));
    const u64 reg_addr = 0x2000'0900ULL;
    const CopyRegion valid_reg{0, 0, 0, 4, 4, 1};
    mem.Write(reg_addr, valid_reg);
    const u64 copies_before = runtime.Stats().direct_copies;
    guest.CallArm64(resolve("nvnTextureWriteTexels"), tex_obj, 0, reg_addr, pixels_addr);
    REQUIRE(runtime.Stats().direct_copies == copies_before + 1);

    // OOB region must be rejected without crashing or incrementing direct_copies
    const CopyRegion oob_reg{2, 2, 0, 4, 4, 1};
    mem.Write(reg_addr, oob_reg);
    guest.CallArm64(resolve("nvnTextureWriteTexels"), tex_obj, 0, reg_addr, pixels_addr);
    REQUIRE(runtime.Stats().direct_copies == copies_before + 1);

    // 6. BufferFlushMappedRange + BufferGetMemoryPool/Offset
    const u64 pool_b = 0x2000'0A00ULL;
    const u64 pool_obj = 0x2000'0B00ULL;
    const u64 buf_b = 0x2000'0C00ULL;
    const u64 buf_obj = 0x2000'0D00ULL;
    guest.CallArm64(resolve("nvnMemoryPoolBuilderSetDefaults"), pool_b);
    guest.CallArm64(resolve("nvnMemoryPoolBuilderSetDevice"), pool_b, device);
    guest.CallArm64(resolve("nvnMemoryPoolBuilderSetStorage"), pool_b, 0x4000'0000ULL, 4096);
    guest.CallArm64(resolve("nvnMemoryPoolBuilderSetFlags"), pool_b,
                    static_cast<u32>(MemoryPoolFlags::CpuUncached) |
                        static_cast<u32>(MemoryPoolFlags::GpuCached));
    REQUIRE(guest.CallArm64(resolve("nvnMemoryPoolInitialize"), pool_obj, pool_b) == NVN_TRUE);
    guest.CallArm64(resolve("nvnBufferBuilderSetDefaults"), buf_b);
    guest.CallArm64(resolve("nvnBufferBuilderSetDevice"), buf_b, device);
    guest.CallArm64(resolve("nvnBufferBuilderSetStorage"), buf_b, pool_obj, 256, 512);
    REQUIRE(guest.CallArm64(resolve("nvnBufferInitialize"), buf_obj, buf_b) == NVN_TRUE);
    REQUIRE(guest.CallArm64(resolve("nvnBufferGetMemoryPool"), buf_obj) == pool_obj);
    REQUIRE(guest.CallArm64(resolve("nvnBufferGetMemoryOffset"), buf_obj) == 256);
    guest.CallArm64(resolve("nvnBufferFlushMappedRange"), buf_obj, 0, 256);
    guest.CallArm64(resolve("nvnBufferFlushMappedRange"), buf_obj, 0, ~u64{0}); // overflow guard

    // 7. Diagnostic trap records unsupported_calls when enabled
    guest.Table().EnableDiagTraps(true);
    const u64 diag_fn = resolve("nvnSomeFutureUnsupportedProc");
    REQUIRE(guest.Table().ContainsDiagTrap(diag_fn));
    const std::array<u32, 2> diag_slot{TrampolineTable::kBrkInstruction,
                                       TrampolineTable::kRetInstruction};
    mem.WriteBytes(diag_fn, diag_slot.data(), sizeof(diag_slot));
    const u64 unsup_before = runtime.Stats().unsupported_calls;
    REQUIRE(guest.CallArm64(diag_fn, device) == 0);
    REQUIRE(runtime.Stats().unsupported_calls == unsup_before + 1);

    // 8. CommandBuffer Phase 6b procs: UpdateUniformBuffer, BindVertexBuffers,
    // BindUniformBuffers, BindSeparateTexture/Sampler, BindChannelMaskState,
    // DrawElementsBaseVertex
    const u64 q_b = 0x2000'0E00ULL;
    const u64 q_obj = 0x2000'0F00ULL;
    const u64 cb_obj = 0x2000'2000ULL;
    guest.CallArm64(resolve("nvnQueueBuilderSetDefaults"), q_b);
    guest.CallArm64(resolve("nvnQueueBuilderSetDevice"), q_b, device);
    REQUIRE(guest.CallArm64(resolve("nvnQueueInitialize"), q_obj, q_b) == NVN_TRUE);
    REQUIRE(guest.CallArm64(resolve("nvnCommandBufferInitialize"), cb_obj, device) == NVN_TRUE);
    guest.CallArm64(resolve("nvnCommandBufferBeginRecording"), cb_obj);
    REQUIRE(guest.CallArm64(resolve("nvnCommandBufferIsRecording"), cb_obj) == NVN_TRUE);

    const u64 buf_gpu = guest.CallArm64(resolve("nvnBufferGetAddress"), buf_obj);
    REQUIRE(buf_gpu != 0);
    const u64 ubo_src = 0x2000'2100ULL;
    const std::array<u32, 4> ubo_data{0x11223344U, 0x55667788U, 0x99AABBCCU, 0xDDEEFF00U};
    mem.WriteBytes(ubo_src, ubo_data.data(), sizeof(ubo_data));
    const u64 range_addr = 0x2000'2200ULL;
    const BufferRangePod br{buf_gpu, 256};
    mem.Write(range_addr, br);

    guest.CallArm64(resolve("nvnCommandBufferBindVertexBuffers"), cb_obj, 0, 1, range_addr);
    guest.CallArm64(resolve("nvnCommandBufferBindUniformBuffers"), cb_obj,
                    static_cast<u32>(ShaderStage::Vertex), 0, 1, range_addr);
    guest.CallArm64(resolve("nvnCommandBufferUpdateUniformBuffer"), cb_obj, buf_gpu, 512, 0,
                    sizeof(ubo_data), ubo_src);
    guest.CallArm64(resolve("nvnCommandBufferBindSeparateTexture"), cb_obj,
                    static_cast<u32>(ShaderStage::Fragment), 0, sep_tex);
    guest.CallArm64(resolve("nvnCommandBufferBindSeparateSampler"), cb_obj,
                    static_cast<u32>(ShaderStage::Fragment), 0, sep_smp);
    guest.CallArm64(resolve("nvnCommandBufferBindChannelMaskState"), cb_obj, cmask_addr);
    guest.CallArm64(resolve("nvnCommandBufferBindMultisampleState"), cb_obj, ms_addr);
    const u64 cmd_h = guest.CallArm64(resolve("nvnCommandBufferEndRecording"), cb_obj);
    REQUIRE(cmd_h != 0);
    const u64 h_arr = 0x2000'2300ULL;
    mem.Write(h_arr, cmd_h);
    const u64 copies_pre_submit = runtime.Stats().direct_copies;
    guest.CallArm64(resolve("nvnQueueSubmitCommands"), q_obj, 1, h_arr);
    guest.CallArm64(resolve("nvnQueueFinish"), q_obj);
    REQUIRE(runtime.Stats().direct_copies == copies_pre_submit + 1);

    // Verify UpdateUniformBuffer actually wrote the 16 bytes into GPU buffer memory!
    guest.CallArm64(resolve("nvnMemoryPoolInvalidateMappedRange"), pool_obj, 256, sizeof(ubo_data));
    std::array<u32, 4> ubo_readback{};
    REQUIRE(mem.ReadBytes(0x4000'0000ULL + 256, ubo_readback.data(), sizeof(ubo_readback)));
    REQUIRE(ubo_readback == ubo_data);
}
