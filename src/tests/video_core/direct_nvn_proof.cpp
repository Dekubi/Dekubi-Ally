// SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
// SPDX-License-Identifier: GPL-3.0-or-later

#define VMA_IMPLEMENTATION
#include "video_core/vulkan_common/vma.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/alignment.h"
#include "common/common_types.h"
#include "common/scope_exit.h"
#include "common/settings.h"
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
                  u64 x5 = 0, std::optional<f32> s0 = std::nullopt,
                  std::optional<f32> s1 = std::nullopt) {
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
        if (s1.has_value()) {
            u32 bits = 0;
            std::memcpy(&bits, &(*s1), sizeof(bits));
            m_jit->SetVector(1, {bits, 0});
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

/// An initialized device and queue, with NVN procs called by name through the guest ABI.
struct GuestSession {
    static constexpr u64 kName = 0x2000'0000ULL;
    static constexpr u64 kDevice = 0x2100'0100ULL;
    static constexpr u64 kQueue = 0x2100'0300ULL;
    static constexpr u64 kPool = 0x2100'0600ULL;
    static constexpr u64 kHandles = 0x2400'0600ULL;
    static constexpr u64 kPoolStorage = 0x3000'0000ULL;
    static constexpr u64 kPoolSize = 4096;

    SyntheticGuestMemory mem;
    DirectNvnRuntime runtime;
    SyntheticGuestRunner guest;
    u64 get_proc = 0;

    explicit GuestSession(HeadlessVulkanFixture& vk)
        : runtime{*vk.device, *vk.allocator}, guest{mem, runtime} {
        mem.WriteCString(kName, "nvnDeviceGetProcAddress");
        get_proc = guest.CallArm64(guest.BootstrapAddr(), kName);
        REQUIRE(get_proc != 0);
        Call("nvnDeviceBuilderSetDefaults", 0x2100'0000ULL);
        REQUIRE(Call("nvnDeviceInitialize", kDevice, 0x2100'0000ULL) == NVN_TRUE);
        Call("nvnQueueBuilderSetDefaults", 0x2100'0200ULL);
        Call("nvnQueueBuilderSetDevice", 0x2100'0200ULL, kDevice);
        REQUIRE(Call("nvnQueueInitialize", kQueue, 0x2100'0200ULL) == NVN_TRUE);
    }

    u64 Call(std::string_view name, u64 x0 = 0, u64 x1 = 0, u64 x2 = 0, u64 x3 = 0, u64 x4 = 0,
             u64 x5 = 0, std::optional<f32> s0 = std::nullopt,
             std::optional<f32> s1 = std::nullopt) {
        mem.WriteCString(kName, name);
        const u64 fn = guest.CallArm64(get_proc, 0, kName);
        REQUIRE(fn != 0);
        return guest.CallArm64(fn, x0, x1, x2, x3, x4, x5, s0, s1);
    }

    /// Returns the pool's GPU address.
    u64 InitPool(u64 size = kPoolSize, MemoryPoolFlags cpu = MemoryPoolFlags::CpuCached) {
        constexpr u64 kBuilder = 0x2100'0500ULL;
        Call("nvnMemoryPoolBuilderSetDefaults", kBuilder);
        Call("nvnMemoryPoolBuilderSetDevice", kBuilder, kDevice);
        Call("nvnMemoryPoolBuilderSetStorage", kBuilder, kPoolStorage, size);
        Call("nvnMemoryPoolBuilderSetFlags", kBuilder,
             static_cast<u32>(cpu) | static_cast<u32>(MemoryPoolFlags::GpuCached));
        REQUIRE(Call("nvnMemoryPoolInitialize", kPool, kBuilder) == NVN_TRUE);
        return Call("nvnMemoryPoolGetBufferAddress", kPool);
    }

    void InitTexture2D(u64 texture, Format format, u32 width, u32 height) {
        constexpr u64 kBuilder = 0x2100'0D00ULL;
        Call("nvnTextureBuilderSetDefaults", kBuilder);
        Call("nvnTextureBuilderSetDevice", kBuilder, kDevice);
        Call("nvnTextureBuilderSetFormat", kBuilder, static_cast<u32>(format));
        Call("nvnTextureBuilderSetSize2D", kBuilder, width, height);
        REQUIRE(Call("nvnTextureInitialize", texture, kBuilder) == NVN_TRUE);
    }

    void BeginCommands(u64 cmd) {
        REQUIRE(Call("nvnCommandBufferInitialize", cmd, kDevice) == NVN_TRUE);
        Call("nvnCommandBufferBeginRecording", cmd);
    }

    u64 EndCommands(u64 cmd) {
        const u64 handle = Call("nvnCommandBufferEndRecording", cmd);
        REQUIRE(handle != 0);
        return handle;
    }

    /// Pages must exist before: the memory adds them on the first write, which is not thread-safe.
    void StartReplayThread() {
        struct View final : GuestMemoryView {
            explicit View(SyntheticGuestMemory& memory) : mem{memory} {}
            bool ReadBytes(u64 vaddr, void* dst, std::size_t size) const override {
                return mem.ReadBytes(vaddr, dst, size);
            }
            bool WriteBytes(u64 vaddr, const void* src, std::size_t size) override {
                return mem.WriteBytes(vaddr, src, size);
            }
            SyntheticGuestMemory& mem;
        };
        runtime.StartReplayThread(std::make_unique<View>(mem));
    }

    void Submit(u64 handle) {
        REQUIRE(mem.Write(kHandles, handle));
        Call("nvnQueueSubmitCommands", kQueue, 1, kHandles);
        Call("nvnQueueFinish", kQueue);
    }
};

/// Registers without a JIT, so each thread calls the dispatcher as a guest core does.
struct Registers final : GuestRegisters {
    std::array<u64, 32> x{};
    u64 GetX(int index) const override { return x[static_cast<std::size_t>(index)]; }
    void SetX(int index, u64 value) override { x[static_cast<std::size_t>(index)] = value; }
    u64 GetSP() const override { return 0; }
    u64 GetPC() const override { return 0; }
    void SetPC(u64) override {}
    f32 GetF32(int) const override { return 0; }
    void SetF32(int, f32) override {}
    f64 GetF64(int) const override { return 0; }
    void SetF64(int, f64) override {}
};

} // namespace

TEST_CASE("Direct NVN mesh sizes from the control section", "[direct_nvn][layout]") {
    // Control words of OoT shaders and the registers the console driver sets for them.
    const auto registers = [](u32 threads_payload, u32 topology, u32 limits) {
        std::array<u8, 0x64> control{};
        std::memcpy(control.data() + 0x58, &threads_payload, 4);
        std::memcpy(control.data() + 0x5C, &topology, 4);
        std::memcpy(control.data() + 0x60, &limits, 4);
        return MeshRegistersFromControl(control);
    };
    REQUIRE(registers(0x1000020, 0x3010000, 0x7E0040) ==
            std::array<u32, 3>{0xFC404, 0x2000000, 0x802020});
    REQUIRE(registers(0xC800020, 0x3010000, 0x600060) ==
            std::array<u32, 3>{0xC0604, 0x2000000, 0x6419020});
    REQUIRE_FALSE(registers(0, 0x3000000, 0x7E0040));
    REQUIRE_FALSE(registers(0x20, 0x4000000, 0x7E0040));
    REQUIRE_FALSE(registers(0x20, 0x3000000, 0x7E0101));
}

TEST_CASE("Direct NVN sends only what the CPU changed in a cached pool", "[direct_nvn][layout]") {
    std::array<u8, 600> now{};
    std::array<u8, 600> last{};
    std::array<u8, 600> gpu{};
    gpu.fill(7); // results the CPU has not seen
    now[3] = 1;
    now[599] = 2;
    CopyChangedBytes(now, last, gpu);
    REQUIRE(last == now);
    REQUIRE(gpu[3] == 1);
    REQUIRE(gpu[599] == 2);
    REQUIRE(std::ranges::count(gpu, u8{7}) == 598);
}

TEST_CASE("Direct NVN reflects a storage buffer behind a pointer", "[direct_nvn][layout]") {
    Shader::Info info{};
    info.storage_buffers_descriptors.push_back(
        {.cbuf_index = 0, .cbuf_offset = 0x770, .count = 1, .is_written = false, .indirect_offset = 0x10});
    info.storage_buffers_descriptors.push_back(
        {.cbuf_index = 0, .cbuf_offset = 0x770, .count = 1, .is_written = true});
    std::vector<ReflectedBinding> bindings;
    CollectReflectedBindings(info, ShaderStage::Mesh, 0, true, true, {}, bindings);
    REQUIRE(bindings.size() == 2);
    REQUIRE(bindings[0].nvn_slot == 0);
    REQUIRE(bindings[0].indirect_offset == 0x10);
    REQUIRE(bindings[1].nvn_slot == 0);
    REQUIRE(bindings[1].indirect_offset == ~0U);
    REQUIRE_FALSE(bindings[0].is_written);
    REQUIRE(bindings[1].is_written);
}

TEST_CASE("Direct NVN compute constants layout and driver storage records", "[direct_nvn][layout]") {
    std::array<u8, 0xC0> control{};
    const auto layout = [&control](u8 push, u8 ubo, u8 ssbo, u8 tex, u8 img, u32 size) {
        control[0xA9] = push;
        control[0xB1] = ubo;
        control[0xB2] = ssbo;
        control[0xB3] = tex;
        control[0xB6] = img;
        control[0xBA] = static_cast<u8>(size);
        control[0xBB] = static_cast<u8>(size >> 8);
        return ComputeConstantsLayout::FromControl(control);
    };

    const auto first = layout(0x12, 0, 3, 1, 2, 0xA8);
    REQUIRE(first.UniformOffset() == 0x60);
    REQUIRE(first.StorageOffset() == 0x60);
    REQUIRE(first.TextureOffset() == 0x90);
    REQUIRE(first.ImageOffset() == 0x98);
    REQUIRE(first.IsConsistent());

    const auto large = layout(0x1D, 11, 9, 7, 2, 0x218);
    REQUIRE(large.UniformOffset() == 0x90);
    REQUIRE(large.StorageOffset() == 0x140);
    REQUIRE(large.TextureOffset() == 0x1D0);
    REQUIRE(large.ImageOffset() == 0x208);
    REQUIRE(large.IsConsistent());

    const auto buffers = layout(0, 12, 9, 0, 0, 0x160);
    REQUIRE(buffers.UniformOffset() == 0x10);
    REQUIRE(buffers.StorageOffset() == 0xD0);
    REQUIRE(buffers.TextureOffset() == 0x160);
    REQUIRE(buffers.IsConsistent());
    REQUIRE_FALSE(layout(0, 12, 9, 0, 0, 0x168).IsConsistent());

    REQUIRE(DriverStorageOffset(ShaderStage::Vertex) == 0x110);
    REQUIRE(DriverStorageOffset(ShaderStage::TessControl) == 0x210);
    REQUIRE(DriverStorageOffset(ShaderStage::TessEvaluation) == 0x310);
    REQUIRE(DriverStorageOffset(ShaderStage::Geometry) == 0x410);
    REQUIRE(DriverStorageOffset(ShaderStage::Fragment) == 0x510);
    REQUIRE(DriverStorageOffset(ShaderStage::Task) == 0x670);
    REQUIRE(DriverStorageOffset(ShaderStage::Mesh) == 0x770);
    REQUIRE(kDriverBaseVertexOffset == 0x640);
}

TEST_CASE("Direct NVN storage pointer slots", "[direct_nvn][layout]") {
    const ComputeConstantsLayout compute{0x1D, 11, 9, 7, 2, 0x218}; // records at 0x90..0x1D0
    const auto slot = [&compute](ShaderStage stage, u32 index, u32 offset) {
        return IsStoragePointerSlot(stage, compute, index, offset);
    };

    REQUIRE(slot(ShaderStage::Compute, 0, 0x90));
    REQUIRE(slot(ShaderStage::Compute, 0, 0x1C0));
    REQUIRE_FALSE(slot(ShaderStage::Compute, 0, 0x80));
    REQUIRE_FALSE(slot(ShaderStage::Compute, 0, 0x98));
    REQUIRE_FALSE(slot(ShaderStage::Compute, 0, 0x1D0));

    REQUIRE(slot(ShaderStage::Fragment, 0, 0x510));
    REQUIRE(slot(ShaderStage::Fragment, 0, 0x600));
    REQUIRE_FALSE(slot(ShaderStage::Fragment, 0, 0x500));
    REQUIRE_FALSE(slot(ShaderStage::Fragment, 0, 0x518));
    REQUIRE_FALSE(slot(ShaderStage::Fragment, 0, 0x610));

    REQUIRE_FALSE(slot(ShaderStage::Compute, 1, 0x90));
    REQUIRE_FALSE(slot(ShaderStage::Compute, 2, 0x90));
    REQUIRE(slot(ShaderStage::Compute, 3, 0x8));
}

TEST_CASE("Direct NVN device info differs between Switch and Switch 2", "[direct_nvn][abi]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN device info test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};

    const bool was_switch2 = Settings::CurrentProgramIsSwitch2();
    SCOPE_EXIT {
        Settings::SetCurrentProgramIsSwitch2(was_switch2);
    };
    const auto info = [&s](u32 pname) {
        constexpr u64 kOut = 0x2200'0000ULL;
        s32 value = -1;
        s.Call("nvnDeviceGetInteger", 0, pname, kOut);
        REQUIRE(s.mem.Read(kOut, value));
        return value;
    };

    Settings::SetCurrentProgramIsSwitch2(true);
    REQUIRE(info(0) == 231);
    REQUIRE(info(1) == 40);
    REQUIRE(info(49) == 0);
    REQUIRE(info(90) == 0);

    Settings::SetCurrentProgramIsSwitch2(false);
    REQUIRE(info(0) == 55);
    REQUIRE(info(1) == 100);
    REQUIRE(info(49) == 256); // unknown pname fallback
    REQUIRE(info(90) == 256);
}

TEST_CASE("Direct NVN depth bounds, line width, linear stride and ASTC storage size",
          "[direct_nvn][abi]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN state/texture query test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};

    const auto unsupported = [&s] { return s.runtime.Stats().unsupported_calls; };
    const auto depth_bounds = [&s](u32 enable, f32 near_z, f32 far_z) {
        s.Call("nvnCommandBufferSetDepthBounds", 0, enable, 0, 0, 0, 0, near_z, far_z);
    };
    depth_bounds(NVN_TRUE, 0.0f, 1.0f);
    depth_bounds(NVN_FALSE, 0.25f, 0.75f);
    s.Call("nvnCommandBufferSetLineWidth", 0, 0, 0, 0, 0, 0, 1.0f);
    REQUIRE(unsupported() == 0);
    depth_bounds(NVN_TRUE, 0.25f, 1.0f);
    REQUIRE(unsupported() == 1);
    depth_bounds(NVN_TRUE, 0.0f, 0.75f);
    REQUIRE(unsupported() == 2);
    s.Call("nvnCommandBufferSetLineWidth", 0, 0, 0, 0, 0, 0, 2.0f);
    REQUIRE(unsupported() == 3);

    constexpr u64 kBuilder = 0x2100'0D00ULL;
    constexpr u64 kTexture = 0x2100'0E00ULL;
    s.Call("nvnTextureBuilderSetDefaults", kBuilder);
    s.Call("nvnTextureBuilderSetDevice", kBuilder, GuestSession::kDevice);
    s.Call("nvnTextureBuilderSetSize2D", kBuilder, 16, 16);
    s.Call("nvnTextureBuilderSetStride", kBuilder, 96);
    TextureBuilderPod pod{};
    REQUIRE(s.mem.Read(kBuilder, pod));
    REQUIRE(s.runtime.TextureBuilderGetStorageSize(pod) == 1536);
    REQUIRE(s.Call("nvnTextureInitialize", kTexture, kBuilder) == NVN_TRUE);
    REQUIRE(s.Call("nvnTextureGetStride", kTexture) == 96);

    constexpr std::array<std::pair<u32, u32>, 14> kBlocks{{{4, 4},
                                                          {5, 4},
                                                          {5, 5},
                                                          {6, 5},
                                                          {6, 6},
                                                          {8, 5},
                                                          {8, 6},
                                                          {8, 8},
                                                          {10, 5},
                                                          {10, 6},
                                                          {10, 8},
                                                          {10, 10},
                                                          {12, 10},
                                                          {12, 12}}};
    TextureBuilderPod astc{};
    astc.width = 960; // a multiple of every block size
    astc.height = 960;
    for (u32 i = 0; i < kBlocks.size(); ++i) {
        // Tiled: rows of 64-byte GOBs, blocks of 16 GOBs (128 block rows).
        const u64 expected = Common::AlignUp(u64{960 / kBlocks[i].first} * 16, 64) *
                             Common::AlignUp(u64{960 / kBlocks[i].second}, 128);
        astc.format = 121 + i;
        REQUIRE(s.runtime.TextureBuilderGetStorageSize(astc) == expected);
        astc.format = 135 + i;
        REQUIRE(s.runtime.TextureBuilderGetStorageSize(astc) == expected);
    }
}

TEST_CASE("Direct NVN copies texels the CPU tiled into the pool", "[direct_nvn][tiling]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN tiling test: no headless Vulkan device available");
        return;
    }
    const bool was_switch2 = Settings::CurrentProgramIsSwitch2();
    SCOPE_EXIT {
        Settings::SetCurrentProgramIsSwitch2(was_switch2);
    };
    Settings::SetCurrentProgramIsSwitch2(true);
    GuestSession s{vk};
    const u64 pool_gpu = s.InitPool();

    // Sizes OoT's files need: a terrain tile (16 GOBs high) and the sky volume (16 slices deep).
    TextureBuilderPod pod{};
    pod.format = static_cast<u32>(Format::R32F);
    pod.width = pod.height = 260;
    REQUIRE(s.runtime.TextureBuilderGetStorageSize(pod) == 0x66000);
    pod.target = static_cast<u32>(TextureTarget::Target3D);
    pod.format = static_cast<u32>(Format::RGBA16F);
    pod.width = 256;
    pod.height = 32;
    pod.depth = 16;
    REQUIRE(s.runtime.TextureBuilderGetStorageSize(pod) == 0x100000);

    constexpr u64 kBuilder = 0x2100'0D00ULL;
    constexpr u64 kTexture = 0x2100'0E00ULL;
    constexpr u64 kRegion = 0x2400'0400ULL;
    constexpr u64 kCmd = 0x2100'1600ULL;
    s.Call("nvnTextureBuilderSetDefaults", kBuilder);
    s.Call("nvnTextureBuilderSetDevice", kBuilder, GuestSession::kDevice);
    s.Call("nvnTextureBuilderSetFormat", kBuilder, static_cast<u32>(Format::RGBA8));
    s.Call("nvnTextureBuilderSetSize2D", kBuilder, 16, 16);
    s.Call("nvnTextureBuilderSetStorage", kBuilder, GuestSession::kPool, 0);
    REQUIRE(s.Call("nvnTextureInitialize", kTexture, kBuilder) == NVN_TRUE);
    // Loaded after the texture was made, as games do. Texel (4, 9) is in the second GOB.
    s.mem.Write(GuestSession::kPoolStorage + 512 + 80, 0x11223344U);
    s.mem.Write(kRegion, CopyRegion{4, 9, 0, 1, 1, 1});
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kTexture, 0, kRegion, pool_gpu + 0x800);
    s.Submit(s.EndCommands(kCmd));
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x800, 4);
    u32 texel = 0;
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + 0x800, texel));
    REQUIRE(texel == 0x11223344U);
}

TEST_CASE("Direct NVN software-decodes ASTC void-extent uploads", "[direct_nvn][astc]") {
    const bool bc3 = GENERATE(false, true);
    Settings::SetAstcRecompressionOverride(bc3 ? Settings::AstcRecompression::Bc3
                                               : Settings::AstcRecompression::Uncompressed);
    SCOPE_EXIT {
        Settings::SetAstcRecompressionOverride(std::nullopt);
    };
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN ASTC test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    const u64 pool_gpu = s.InitPool();

    // LDR void extent: one UNORM16 RGBA color for the whole block.
    const std::array<u8, 16> block{0xFC, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                   0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
    REQUIRE(s.mem.WriteBytes(GuestSession::kPoolStorage, block.data(), block.size()));

    constexpr u64 kRegion = 0x2400'0400ULL;
    REQUIRE(s.mem.Write(kRegion, CopyRegion{0, 0, 0, 4, 4, 1}));
    constexpr u64 kCmd = 0x2100'1600ULL;
    s.InitTexture2D(0x2100'0E00ULL, static_cast<Format>(121), 4, 4);
    s.InitTexture2D(0x2100'0F00ULL, static_cast<Format>(135), 4, 4);
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferCopyBufferToTexture", kCmd, pool_gpu, 0x2100'0E00ULL, 0, kRegion);
    s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, 0x2100'0E00ULL, 0, kRegion,
           pool_gpu + 0x400);
    s.Call("nvnCommandBufferCopyBufferToTexture", kCmd, pool_gpu, 0x2100'0F00ULL, 0, kRegion);
    s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, 0x2100'0F00ULL, 0, kRegion,
           pool_gpu + 0x500);
    s.Submit(s.EndCommands(kCmd));
    REQUIRE(s.runtime.Stats().direct_copies == 4);

    if (bc3) {
        // 7x6 texels: two 6x6 ASTC blocks become 2x2 BC3 blocks, and texel 3 starts no block.
        REQUIRE(s.mem.WriteBytes(GuestSession::kPoolStorage + 0x10, block.data(), block.size()));
        constexpr u64 kOdd = 0x2100'1000ULL;
        s.InitTexture2D(kOdd, static_cast<Format>(125), 7, 6);
        REQUIRE(s.mem.Write(kRegion, CopyRegion{0, 0, 0, 7, 6, 1}));
        s.BeginCommands(kCmd);
        s.Call("nvnCommandBufferCopyBufferToTexture", kCmd, pool_gpu, kOdd, 0, kRegion);
        s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kOdd, 0, kRegion, pool_gpu + 0x600);
        REQUIRE(s.mem.Write(kRegion, CopyRegion{3, 0, 0, 4, 4, 1}));
        s.Call("nvnCommandBufferCopyBufferToTexture", kCmd, pool_gpu, kOdd, 0, kRegion);
        s.Submit(s.EndCommands(kCmd));
        CHECK(s.runtime.Stats().direct_copies == 6);
        s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x600, 64);
        std::array<u32, 16> odd{};
        REQUIRE(s.mem.ReadBytes(GuestSession::kPoolStorage + 0x600, odd.data(), sizeof(odd)));
        CHECK((odd[2] & 0xFFFF) == 0xF81F); // the first block has no texels outside the image
    }

    for (const u64 offset : {0x400ULL, 0x500ULL}) {
        s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, offset, 64);
        std::array<u32, 16> texels{};
        REQUIRE(s.mem.ReadBytes(GuestSession::kPoolStorage + offset, texels.data(),
                                sizeof(texels)));
        if (bc3) {
            // One 4x4 block: alpha 255 and the color in 5:6:5.
            CHECK((texels[0] & 0xFF) == 0xFF);
            CHECK((texels[2] & 0xFFFF) == 0xF81F);
            continue;
        }
        for (const u32 texel : texels) {
            REQUIRE(texel == 0xFFFF00FFU);
        }
    }
}

TEST_CASE("Direct NVN keeps empty render targets in place and renders to compressed blocks",
          "[direct_nvn][targets]") {
    // Values Switch 2 Ocarina of Time passes.
    STATIC_REQUIRE(static_cast<u32>(WrapMode::ClampToBorder) == 5);
    STATIC_REQUIRE(static_cast<u32>(WrapMode::MirroredRepeat) == 6);
    STATIC_REQUIRE(static_cast<u32>(WrapMode::ClampToEdge) == 7);
    STATIC_REQUIRE(static_cast<u32>(BlendFunc::ConstantColor) == 97);
    STATIC_REQUIRE(static_cast<u32>(Format::BPTC_SFLOAT) == 79);
    STATIC_REQUIRE(static_cast<u32>(Format::BPTC_UFLOAT) == 80);
    STATIC_REQUIRE(static_cast<u32>(Format::RGB10A2SN) == 105);

    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN render target test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    const u64 pool_gpu = s.InitPool();

    constexpr u64 kFirst = 0x2100'0E00ULL;
    constexpr u64 kThird = 0x2100'0F00ULL;
    constexpr u64 kBlocks = 0x2100'1000ULL;
    s.InitTexture2D(kFirst, Format::RGBA8, 4, 4);
    s.InitTexture2D(kThird, Format::RGBA8, 4, 4);
    s.InitTexture2D(kBlocks, Format::RGTC1_UNORM, 8, 8);

    constexpr u64 kTargets = 0x2400'0480ULL;
    constexpr u64 kBlockTargets = 0x2400'04A0ULL;
    constexpr u64 kBlockViews = 0x2400'04A8ULL;
    constexpr u64 kView = 0x2400'0500ULL;
    s.mem.Write(kTargets, std::array<u64, 3>{kFirst, 0, kThird});
    s.mem.Write(kBlockTargets, kBlocks);
    s.mem.Write(kBlockViews, kView);
    s.Call("nvnTextureViewSetDefaults", kView);
    s.Call("nvnTextureViewSetFormat", kView, static_cast<u32>(Format::RGBA16UI));

    constexpr u64 kBlack = 0x2400'0540ULL;
    constexpr u64 kGreen = 0x2400'0550ULL;
    constexpr u64 kBlock = 0x2400'0560ULL;
    s.mem.Write(kBlack, std::array<f32, 4>{0.0f, 0.0f, 0.0f, 1.0f});
    s.mem.Write(kGreen, std::array<f32, 4>{0.0f, 1.0f, 0.0f, 1.0f});
    s.mem.Write(kBlock, std::array<u32, 4>{0x1111, 0x2222, 0x3333, 0x4444});
    constexpr u64 kRegion = 0x2400'0400ULL;
    constexpr u64 kBlockRegion = 0x2400'0420ULL;
    s.mem.Write(kRegion, CopyRegion{0, 0, 0, 4, 4, 1});
    s.mem.Write(kBlockRegion, CopyRegion{0, 0, 0, 8, 8, 1});

    constexpr u64 kCmd = 0x2100'1600ULL;
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferSetRenderTargets", kCmd, 3, kTargets, 0, 0, 0);
    s.Call("nvnCommandBufferClearColor", kCmd, 0, kBlack, 0xF);
    s.Call("nvnCommandBufferClearColor", kCmd, 1, kBlack, 0xF);
    s.Call("nvnCommandBufferClearColor", kCmd, 2, kGreen, 0xF);
    // Clear on first use: a timestamp report after the clear turns the later ones off.
    constexpr u64 kNotEqual = 1;
    constexpr u64 kTimestampTop = 0x10;
    s.mem.Write(GuestSession::kPoolStorage + 0x700, std::array<u64, 4>{1, 0, 0, 0});
    s.Call("nvnCommandBufferSetRenderEnableConditional", kCmd, kNotEqual, pool_gpu + 0x700);
    s.Call("nvnCommandBufferClearColor", kCmd, 0, kGreen, 0xF);
    s.Call("nvnCommandBufferReportCounter", kCmd, kTimestampTop, pool_gpu + 0x700);
    s.Call("nvnCommandBufferSetRenderEnableConditional", kCmd, kNotEqual, pool_gpu + 0x700);
    s.Call("nvnCommandBufferClearColor", kCmd, 0, kBlack, 0xF);
    s.Call("nvnCommandBufferSetRenderEnable", kCmd, 1);
    s.Call("nvnCommandBufferSetRenderTargets", kCmd, 1, kBlockTargets, kBlockViews, 0, 0);
    s.Call("nvnCommandBufferClearColor", kCmd, 0, kBlock, 0xF);
    s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kFirst, 0, kRegion, pool_gpu + 0x400);
    s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kThird, 0, kRegion, pool_gpu + 0x500);
    s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kBlocks, 0, kBlockRegion,
           pool_gpu + 0x600);
    s.Submit(s.EndCommands(kCmd));

    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x400, 0x300);
    const auto word = [&s](u64 offset) {
        u32 value = 0;
        REQUIRE(s.mem.Read(GuestSession::kPoolStorage + offset, value));
        return value;
    };
    REQUIRE(word(0x400) == 0xFF00FF00U);
    REQUIRE(word(0x500) == 0xFF00FF00U);
    for (u32 i = 0; i < 4; ++i) {
        REQUIRE(word(0x600 + i * 8) == 0x22221111U);
        REQUIRE(word(0x604 + i * 8) == 0x44443333U);
    }
    REQUIRE(s.runtime.Stats().unsupported_calls == 0);
}

TEST_CASE("Direct NVN gives a texture made again at the same place its old contents",
          "[direct_nvn][targets]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN texture reuse test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    u64 pool_gpu = s.InitPool();
    constexpr u64 kTexture = 0x2100'0E00ULL;
    constexpr u64 kBuilder = 0x2100'0D00ULL;
    constexpr u64 kTargets = 0x2400'0480ULL;
    constexpr u64 kGreen = 0x2400'0550ULL;
    constexpr u64 kRegion = 0x2400'0400ULL;
    constexpr u64 kCmd = 0x2100'1600ULL;
    s.mem.Write(kTargets, kTexture);
    s.mem.Write(kGreen, std::array<f32, 4>{0.0f, 1.0f, 0.0f, 1.0f});
    s.mem.Write(kRegion, CopyRegion{0, 0, 0, 4, 4, 1});

    const auto init = [&s] {
        s.Call("nvnTextureBuilderSetDefaults", kBuilder);
        s.Call("nvnTextureBuilderSetDevice", kBuilder, GuestSession::kDevice);
        s.Call("nvnTextureBuilderSetFormat", kBuilder, static_cast<u32>(Format::RGBA8));
        s.Call("nvnTextureBuilderSetSize2D", kBuilder, 4, 4);
        s.Call("nvnTextureBuilderSetStorage", kBuilder, GuestSession::kPool, 0x800);
        REQUIRE(s.Call("nvnTextureInitialize", kTexture, kBuilder) == NVN_TRUE);
    };
    const auto read_texel = [&s, &pool_gpu] {
        s.BeginCommands(kCmd);
        s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kTexture, 0, kRegion,
               pool_gpu + 0x400);
        s.Submit(s.EndCommands(kCmd));
        s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x400, 0x40);
        u32 value = 0;
        REQUIRE(s.mem.Read(GuestSession::kPoolStorage + 0x400, value));
        return value;
    };

    init();
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferSetRenderTargets", kCmd, 1, kTargets, 0, 0, 0);
    s.Call("nvnCommandBufferClearColor", kCmd, 0, kGreen, 0xF);
    s.Submit(s.EndCommands(kCmd));
    s.Call("nvnTextureFinalize", kTexture);
    init();
    REQUIRE(read_texel() == 0xFF00FF00U);

    // A new pool that gets the old pool's id brings its own contents.
    s.Call("nvnTextureFinalize", kTexture);
    s.Call("nvnMemoryPoolFinalize", GuestSession::kPool);
    pool_gpu = s.InitPool();
    init();
    REQUIRE(read_texel() != 0xFF00FF00U);
}

TEST_CASE("Direct NVN makes textures while earlier work is held", "[direct_nvn][targets][threads]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN held texture test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    const u64 pool_gpu = s.InitPool();
    constexpr u64 kEventBuilder = 0x2100'0700ULL;
    constexpr u64 kEvent = 0x2100'0800ULL;
    constexpr u64 kBuilder = 0x2100'0D00ULL;
    constexpr u64 kTexture = 0x2100'0E00ULL;
    constexpr u64 kCmd = 0x2100'1600ULL;
    constexpr u64 kRegion = 0x2400'0400ULL;
    constexpr u64 kTargets = 0x2400'0480ULL;
    constexpr u64 kColor = 0x2400'0550ULL;
    s.mem.Write(kCmd, std::array<u64, 2>{});
    s.mem.Write(kTargets, kTexture);
    s.mem.Write(kRegion, CopyRegion{0, 0, 0, 4, 4, 1});
    const std::vector<u8> zero(0x1000);
    s.mem.WriteBytes(GuestSession::kPoolStorage, zero.data(), zero.size());
    if (GENERATE(false, true)) {
        s.StartReplayThread();
    }
    s.Call("nvnEventBuilderSetDefaults", kEventBuilder);
    s.Call("nvnEventBuilderSetStorage", kEventBuilder, GuestSession::kPool, 0x200);
    REQUIRE(s.Call("nvnEventInitialize", kEvent, kEventBuilder) == NVN_TRUE);

    const auto init = [&s](u32 height) {
        s.Call("nvnTextureBuilderSetDefaults", kBuilder);
        s.Call("nvnTextureBuilderSetDevice", kBuilder, GuestSession::kDevice);
        s.Call("nvnTextureBuilderSetFormat", kBuilder, static_cast<u32>(Format::RGBA8));
        s.Call("nvnTextureBuilderSetSize2D", kBuilder, 4, height);
        s.Call("nvnTextureBuilderSetStorage", kBuilder, GuestSession::kPool, 0x800);
        REQUIRE(s.Call("nvnTextureInitialize", kTexture, kBuilder) == NVN_TRUE);
    };
    const auto submit = [&s](bool wait, const auto& record) {
        s.BeginCommands(kCmd);
        if (wait) {
            s.Call("nvnCommandBufferWaitEvent", kCmd, kEvent, 0, 1);
        }
        record();
        REQUIRE(s.mem.Write(GuestSession::kHandles, s.EndCommands(kCmd)));
        s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
    };
    const auto clear = [&s](const std::array<f32, 4>& color) {
        s.mem.Write(kColor, color);
        s.Call("nvnCommandBufferSetRenderTargets", kCmd, 1, kTargets, 0, 0, 0);
        s.Call("nvnCommandBufferClearColor", kCmd, 0, kColor, 0xF);
    };
    const auto copy = [&] {
        s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kTexture, 0, kRegion, pool_gpu + 0x400);
    };
    const auto result = [&s] {
        s.Call("nvnEventSignal", kEvent, 0, 1);
        s.Call("nvnQueueFinish", GuestSession::kQueue);
        s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x400, 0x40);
        u32 value = 0;
        REQUIRE(s.mem.Read(GuestSession::kPoolStorage + 0x400, value));
        return value;
    };

    // The draw into the old object has not run when the game makes the texture again.
    init(4);
    s.Call("nvnEventSignal", kEvent, 0, 0);
    submit(true, [&] { clear({0.0f, 1.0f, 0.0f, 1.0f}); });
    s.Call("nvnTextureFinalize", kTexture);
    init(4);
    submit(false, copy);
    REQUIRE(result() == 0xFF00FF00U);

    // Work that waits keeps its texture when the game makes another one there.
    s.Call("nvnEventSignal", kEvent, 0, 0);
    submit(true, copy);
    s.Call("nvnTextureFinalize", kTexture);
    init(8);
    submit(false, [&] { clear({1.0f, 0.0f, 0.0f, 1.0f}); });
    REQUIRE(result() == 0xFF00FF00U);

    // Without GPU writes, a texture made again has the texels the CPU loaded since.
    for (const u32 texel : {0x11111111U, 0x22222222U}) {
        s.Call("nvnTextureFinalize", kTexture);
        s.mem.Write(GuestSession::kPoolStorage + 0x800, texel);
        s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, 0x800, 4);
        init(16);
        submit(false, copy);
        REQUIRE(result() == texel);
    }

    // Two textures made alike in the same memory hold the same, whichever one the GPU wrote.
    constexpr u64 kTwin = 0x2100'1700ULL;
    const std::array<f32, 4> green{0.0f, 1.0f, 0.0f, 1.0f};
    const std::array<f32, 4> blue{0.0f, 0.0f, 1.0f, 1.0f};
    init(32);
    s.Call("nvnTextureInitialize", kTwin, kBuilder);
    s.mem.Write(kTargets, kTwin);
    submit(false, [&] { clear(green); });
    submit(false, copy);
    REQUIRE(result() == 0xFF00FF00U);

    // Also when both go while a list that draws and one that reads still wait.
    s.Call("nvnEventSignal", kEvent, 0, 0);
    submit(true, [&] { clear(blue); });
    submit(false, copy);
    s.Call("nvnTextureFinalize", kTexture);
    s.Call("nvnTextureFinalize", kTwin);
    init(32);
    REQUIRE(result() == 0xFFFF0000U);
    submit(false, copy);
    REQUIRE(result() == 0xFFFF0000U);

    // Copies between the two.
    s.Call("nvnTextureInitialize", kTwin, kBuilder);
    submit(false, [&] {
        clear(green);
        const CopyRegion from{0, 0, 0, 4, 4, 1};
        const CopyRegion to{0, 8, 0, 4, 4, 1};
        s.mem.Write(kRegion + 0x20, from);
        s.mem.Write(kRegion + 0x40, to);
        // Onto itself, then to another place in the same image.
        s.Call("nvnCommandBufferCopyTextureToTexture", kCmd, kTwin, 0, kRegion + 0x20, kTexture, 0,
               kRegion + 0x20, 0);
        s.Call("nvnCommandBufferCopyTextureToTexture", kCmd, kTwin, 0, kRegion + 0x20, kTexture, 0,
               kRegion + 0x40, 0);
    });
    submit(false, copy);
    REQUIRE(result() == 0xFF00FF00U);
    REQUIRE(s.runtime.Stats().unsupported_calls == 0);
}

TEST_CASE("Direct NVN makes textures on several threads during a replay",
          "[direct_nvn][targets][threads]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN texture threads test: no headless Vulkan device available");
        return;
    }
    constexpr u32 kThreads = 4;
    constexpr u32 kRounds = 60;
    constexpr u64 kPageSize = SyntheticGuestMemory::kPageSize;
    constexpr u64 kArea = 0x5000'0000ULL; // one page per thread, then the main thread's
    constexpr u64 kMain = kArea + kThreads * kPageSize;
    constexpr u64 kPoolBytes = 0x10000;
    constexpr u64 kResults = 0x8000;
    constexpr u64 kDescriptors = 0x9000;
    GuestSession s{vk};
    const std::vector<u8> zero(kPoolBytes);
    s.mem.WriteBytes(kArea, zero.data(), kPageSize * (kThreads + 1));
    s.mem.WriteBytes(GuestSession::kPoolStorage, zero.data(), zero.size());
    const u64 gpu = s.InitPool(kPoolBytes);
    s.InitTexture2D(kMain, Format::RGBA8, 32, 16);
    s.mem.Write(kMain + 0x800, kMain);
    s.Call("nvnWindowBuilderSetDefaults", kMain + 0x400);
    s.Call("nvnWindowBuilderSetDevice", kMain + 0x400, GuestSession::kDevice);
    s.Call("nvnWindowBuilderSetTextures", kMain + 0x400, 1, kMain + 0x800);
    REQUIRE(s.Call("nvnWindowInitialize", kMain + 0x600, kMain + 0x400) == NVN_TRUE);
    REQUIRE(s.Call("nvnTexturePoolInitialize", kMain + 0x700, GuestSession::kPool, kDescriptors,
                   512) == NVN_TRUE);
    std::mutex queue_mutex;
    s.runtime.SetQueueSubmitMutex(&queue_mutex);
    s.runtime.SetPresentCallback([](VkImage, VkImageView, VkFormat, u32, u32) {});
    s.StartReplayThread();

    TrampolineTable table{0x1300'0000ULL};
    GuestAbiDispatcher dispatcher{table};
    const auto call = [&](ProcId id, u64 x0, u64 x1 = 0, u64 x2 = 0, u64 x3 = 0, u64 x4 = 0) {
        Registers regs;
        regs.x[0] = x0;
        regs.x[1] = x1;
        regs.x[2] = x2;
        regs.x[3] = x3;
        regs.x[4] = x4;
        dispatcher.DispatchProc(id, regs, s.mem, s.runtime);
        return regs.x[0];
    };
    std::array<std::array<std::atomic<u64>, kRounds>, kThreads> handles{};
    std::array<std::atomic<u32>, kThreads> submitted{};
    std::atomic<u32> wrong = 0; // Catch2 checks are not safe on several threads
    std::vector<std::thread> threads;
    for (u32 t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            const u64 page = kArea + t * kPageSize;
            const u64 cmd = page;
            const u64 builder = page + 0x400;
            const u64 texture = page + 0x800;
            const u64 color = page + 0xC00;
            const u64 region = page + 0xC40;
            const u64 targets = page + 0xC80;
            s.mem.Write(region, CopyRegion{0, 0, 0, 1, 1, 1});
            s.mem.Write(targets, texture);
            wrong += call(ProcId::CommandBufferInitialize, cmd, GuestSession::kDevice) != NVN_TRUE;
            for (u32 round = 0; round < kRounds; ++round) {
                call(ProcId::TextureBuilderSetDefaults, builder);
                call(ProcId::TextureBuilderSetDevice, builder, GuestSession::kDevice);
                call(ProcId::TextureBuilderSetFormat, builder, static_cast<u32>(Format::RGBA8));
                call(ProcId::TextureBuilderSetSize2D, builder, 4, 1 + round % 7);
                call(ProcId::TextureBuilderSetStorage, builder, GuestSession::kPool, t * 0x1000ULL);
                wrong += call(ProcId::TextureInitialize, texture, builder) != NVN_TRUE;
                call(ProcId::TexturePoolRegisterTexture, kMain + 0x700, 256 + t, texture);
                s.mem.Write(color, std::array<f32, 4>{(round + 1) / 255.0f, (t + 1) / 255.0f, 0, 0});
                call(ProcId::CommandBufferBeginRecording, cmd);
                call(ProcId::CommandBufferSetRenderTargets, cmd, 1, targets);
                call(ProcId::CommandBufferClearColor, cmd, 0, color, 0xF);
                call(ProcId::CommandBufferCopyTextureToBuffer, cmd, texture, 0, region,
                     gpu + kResults + (t * kRounds + round) * 4);
                handles[t][round] = call(ProcId::CommandBufferEndRecording, cmd);
                while (submitted[t] <= round) {
                    std::this_thread::yield();
                }
                call(ProcId::TextureFinalize, texture);
            }
        });
    }
    const auto submit = [&](u64 handle) {
        s.mem.Write(kMain + 0xC00, handle);
        call(ProcId::QueueSubmitCommands, GuestSession::kQueue, 1, kMain + 0xC00);
    };
    while (std::ranges::any_of(submitted, [](const auto& n) { return n < kRounds; })) {
        for (u32 t = 0; t < kThreads; ++t) {
            const u32 next = submitted[t];
            if (next < kRounds && handles[t][next] != 0) {
                submit(handles[t][next]);
                submitted[t] = next + 1;
                if (next >= 8) {
                    submit(handles[t][next - 8]); // its texture is gone, and may be another one now
                }
            }
        }
        call(ProcId::QueuePresentTexture, GuestSession::kQueue, kMain + 0x600, 0);
    }
    for (auto& thread : threads) {
        thread.join();
    }
    call(ProcId::QueueFinish, GuestSession::kQueue);
    call(ProcId::MemoryPoolInvalidateMappedRange, GuestSession::kPool, kResults, 0x1000);
    for (u32 i = 0; i < kThreads * kRounds; ++i) {
        u32 value = 0;
        s.mem.Read(GuestSession::kPoolStorage + kResults + i * 4, value);
        wrong += value != (i / kRounds + 1) * 0x100 + i % kRounds + 1;
    }
    REQUIRE(wrong == 0);
}

TEST_CASE("Direct NVN skips draws of an untranslatable GLSLC program", "[direct_nvn][program]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN failed translation test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    const u64 pool_gpu = s.InitPool();

    const bool was_switch2 = Settings::CurrentProgramIsSwitch2();
    SCOPE_EXIT {
        Settings::SetCurrentProgramIsSwitch2(was_switch2);
    };
    Settings::SetCurrentProgramIsSwitch2(false);

    // Only the UCodeData prefix and SPH fit before the pool ends, so there is no code to translate.
    constexpr u64 kDataOff = GuestSession::kPoolSize - 0x80;
    s.mem.Write(GuestSession::kPoolStorage + kDataOff, kNvnGlslcDataMagic);
    s.mem.Write(GuestSession::kPoolStorage + kDataOff + 0x30, u32{1U | (1U << 10)});
    constexpr u64 kBadControl = 0x2302'0000ULL;
    s.mem.Write(kBadControl, kNvnGlslcControlMagic);
    constexpr u64 kBadStage = 0x2302'0100ULL;
    s.mem.Write(kBadStage, ShaderDataGuest{pool_gpu + kDataOff, kBadControl});

    constexpr u64 kBadProgram = 0x2100'1500ULL;
    REQUIRE(s.Call("nvnProgramInitialize", kBadProgram, GuestSession::kDevice) == NVN_TRUE);
    REQUIRE(s.Call("nvnProgramSetShaders", kBadProgram, 1, kBadStage) == NVN_TRUE);
    REQUIRE(s.runtime.Stats().unsupported_calls == 1);

    // Control: the same state with a valid program does draw. Its stages use the Ext stride.
    constexpr u64 kVsSpv = 0x2300'0000ULL;
    constexpr u64 kFsSpv = 0x2301'0000ULL;
    s.mem.WriteBytes(kVsSpv, DirectNvnProofShaders::kProofVertSpirv,
                     sizeof(DirectNvnProofShaders::kProofVertSpirv));
    s.mem.WriteBytes(kFsSpv, DirectNvnProofShaders::kProofFragSpirv,
                     sizeof(DirectNvnProofShaders::kProofFragSpirv));
    constexpr u64 kVsHdr = 0x2302'0200ULL;
    constexpr u64 kFsHdr = 0x2302'0300ULL;
    s.mem.Write(kVsHdr, DirectSpirvShaderHeader{
                            kDirectSpirvMagic, static_cast<u32>(ShaderStage::Vertex),
                            static_cast<u32>(sizeof(DirectNvnProofShaders::kProofVertSpirv)), 0,
                            kVsSpv});
    s.mem.Write(kFsHdr, DirectSpirvShaderHeader{
                            kDirectSpirvMagic, static_cast<u32>(ShaderStage::Fragment),
                            static_cast<u32>(sizeof(DirectNvnProofShaders::kProofFragSpirv)), 0,
                            kFsSpv});
    constexpr u64 kExtStages = 0x2302'0400ULL;
    const std::array<u64, 6> ext_stages{0, kVsHdr, 0xDEAD'0000ULL, 0, kFsHdr, 0xDEAD'0000ULL};
    s.mem.WriteBytes(kExtStages, ext_stages.data(), sizeof(ext_stages));
    constexpr u64 kGoodProgram = 0x2100'1700ULL;
    REQUIRE(s.Call("nvnProgramInitialize", kGoodProgram, GuestSession::kDevice) == NVN_TRUE);
    REQUIRE(s.Call("nvnProgramSetShadersExt", kGoodProgram, 2, kExtStages) == NVN_TRUE);

    constexpr u64 kAttribs = 0x2400'0000ULL;
    const std::array<std::pair<Format, u32>, 3> attribs{
        {{Format::RGB32F, 0}, {Format::RGBA32F, 12}, {Format::RG32F, 28}}};
    for (u32 i = 0; i < attribs.size(); ++i) {
        const u64 attrib = kAttribs + i * sizeof(VertexAttribStatePod);
        s.Call("nvnVertexAttribStateSetDefaults", attrib);
        s.Call("nvnVertexAttribStateSetStreamIndex", attrib, 0);
        s.Call("nvnVertexAttribStateSetFormat", attrib, static_cast<u32>(attribs[i].first),
               attribs[i].second);
    }
    constexpr u64 kStream = 0x2400'0100ULL;
    s.Call("nvnVertexStreamStateSetDefaults", kStream);
    s.Call("nvnVertexStreamStateSetStride", kStream, sizeof(Vertex));

    constexpr u64 kTarget = 0x2100'0E00ULL;
    constexpr u64 kTargets = 0x2400'0480ULL;
    s.InitTexture2D(kTarget, Format::RGBA8, 64, 64);
    s.mem.Write(kTargets, kTarget);

    constexpr u64 kCmd = 0x2100'1600ULL;
    constexpr u32 kTriangles = static_cast<u32>(DrawPrimitive::Triangles);
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferSetRenderTargets", kCmd, 1, kTargets, 0, 0, 0);
    s.Call("nvnCommandBufferSetViewport", kCmd, 0, 0, 64, 64);
    s.Call("nvnCommandBufferSetScissor", kCmd, 0, 0, 64, 64);
    s.Call("nvnCommandBufferBindVertexAttribState", kCmd, attribs.size(), kAttribs);
    s.Call("nvnCommandBufferBindVertexStreamState", kCmd, 1, kStream);
    s.Call("nvnCommandBufferBindVertexBuffer", kCmd, 0, pool_gpu, 3 * sizeof(Vertex));
    // Target 0 keeps its clear color; target 1 blends to black, which must not reach target 0.
    constexpr u64 kBlend = 0x2400'0300ULL;
    constexpr u64 kColor = 0x2400'0340ULL;
    constexpr u64 kCenter = 0x2400'0400ULL;
    const std::array<Vertex, 3> vertices{{{-1.0f, -1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f},
                                          {3.0f, -1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f},
                                          {-1.0f, 3.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f}}};
    s.mem.WriteBytes(GuestSession::kPoolStorage, vertices.data(), sizeof(vertices));
    s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, 0, sizeof(vertices));
    s.mem.Write(kCenter, CopyRegion{32, 32, 0, 1, 1, 1});
    s.Call("nvnColorStateSetDefaults", kColor);
    s.Call("nvnColorStateSetBlendEnable", kColor, 0, NVN_TRUE);
    s.Call("nvnCommandBufferBindColorState", kCmd, kColor);
    constexpr u64 kWhite = 0x2400'0360ULL;
    s.mem.Write(kWhite, std::array<f32, 4>{1.0f, 1.0f, 1.0f, 1.0f});
    s.Call("nvnCommandBufferClearColor", kCmd, 0, kWhite, 0xF);
    s.Call("nvnBlendStateSetDefaults", kBlend);
    s.Call("nvnBlendStateSetBlendFunc", kBlend, static_cast<u32>(BlendFunc::Zero),
           static_cast<u32>(BlendFunc::One), static_cast<u32>(BlendFunc::Zero),
           static_cast<u32>(BlendFunc::One));
    s.Call("nvnCommandBufferBindBlendState", kCmd, kBlend);
    s.Call("nvnBlendStateSetBlendTarget", kBlend, 1);
    s.Call("nvnBlendStateSetBlendFunc", kBlend, static_cast<u32>(BlendFunc::Zero),
           static_cast<u32>(BlendFunc::Zero), static_cast<u32>(BlendFunc::Zero),
           static_cast<u32>(BlendFunc::Zero));
    s.Call("nvnCommandBufferBindBlendState", kCmd, kBlend);
    s.Call("nvnCommandBufferBindProgram", kCmd, kBadProgram,
           static_cast<u32>(ShaderStageBits::AllGraphics));
    s.Call("nvnCommandBufferDrawArrays", kCmd, kTriangles, 0, 3);
    s.Call("nvnCommandBufferBindProgram", kCmd, kGoodProgram,
           static_cast<u32>(ShaderStageBits::AllGraphics));
    s.Call("nvnCommandBufferDrawArrays", kCmd, kTriangles, 0, 3);
    s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kTarget, 0, kCenter, pool_gpu + 0x400);
    s.Submit(s.EndCommands(kCmd));
    REQUIRE(s.runtime.Stats().direct_draws == 1);
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x400, 4);
    u32 center = 0;
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + 0x400, center));
    REQUIRE(center == 0xFFFFFFFFU);

    // A long submission reaches the GPU in parts. Memory the later part uses for the first time must
    // not undo what the GPU wrote there in the first part.
    constexpr u64 kRawBuilder = 0x2100'1900ULL;
    constexpr u64 kRawPool = 0x2100'1A00ULL;
    constexpr u64 kRawStorage = 0x3100'0000ULL;
    const std::vector<u8> zero(GuestSession::kPoolSize);
    s.mem.WriteBytes(kRawStorage, zero.data(), zero.size());
    s.Call("nvnMemoryPoolBuilderSetDefaults", kRawBuilder);
    s.Call("nvnMemoryPoolBuilderSetDevice", kRawBuilder, GuestSession::kDevice);
    s.Call("nvnMemoryPoolBuilderSetStorage", kRawBuilder, kRawStorage, zero.size());
    s.Call("nvnMemoryPoolBuilderSetFlags", kRawBuilder,
           static_cast<u32>(MemoryPoolFlags::CpuUncached) |
               static_cast<u32>(MemoryPoolFlags::GpuCached));
    REQUIRE(s.Call("nvnMemoryPoolInitialize", kRawPool, kRawBuilder) == NVN_TRUE);
    const u64 raw_gpu = s.Call("nvnMemoryPoolGetBufferAddress", kRawPool);
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferClearBuffer", kCmd, raw_gpu + 0x100, 4, 7);
    s.Call("nvnCommandBufferSetRenderTargets", kCmd, 1, kTargets, 0, 0, 0);
    s.Call("nvnCommandBufferSetViewport", kCmd, 0, 0, 64, 64);
    s.Call("nvnCommandBufferSetScissor", kCmd, 0, 0, 64, 64);
    s.Call("nvnCommandBufferBindVertexAttribState", kCmd, attribs.size(), kAttribs);
    s.Call("nvnCommandBufferBindVertexStreamState", kCmd, 1, kStream);
    s.Call("nvnCommandBufferBindVertexBuffer", kCmd, 0, pool_gpu, 3 * sizeof(Vertex));
    s.Call("nvnCommandBufferBindProgram", kCmd, kGoodProgram,
           static_cast<u32>(ShaderStageBits::AllGraphics));
    const auto draw = [&](u32 count) {
        for (u32 i = 0; i < count; ++i) {
            s.Call("nvnCommandBufferDrawArrays", kCmd, kTriangles, 0, 3);
        }
    };
    // Every draw keeps the white of the first part.
    s.Call("nvnBlendStateSetBlendTarget", kBlend, 0);
    s.Call("nvnBlendStateSetBlendFunc", kBlend, static_cast<u32>(BlendFunc::Zero),
           static_cast<u32>(BlendFunc::One), static_cast<u32>(BlendFunc::Zero),
           static_cast<u32>(BlendFunc::One));
    s.Call("nvnCommandBufferBindBlendState", kCmd, kBlend);
    s.Call("nvnCommandBufferBindColorState", kCmd, kColor);
    s.Call("nvnCommandBufferClearColor", kCmd, 0, kWhite, 0xF);
    draw(150);
    s.Call("nvnCommandBufferSetRenderTargets", kCmd, 1, kTargets, 0, 0, 0);
    draw(2000); // time for the GPU to finish the first part
    s.Call("nvnCommandBufferBindVertexBuffer", kCmd, 0, raw_gpu, 0x200);
    draw(1);
    s.Call("nvnCommandBufferCopyTextureToBuffer", kCmd, kTarget, 0, kCenter, pool_gpu + 0x404);
    const u64 submits = s.runtime.Stats().direct_submits;
    s.Submit(s.EndCommands(kCmd));
    REQUIRE(s.runtime.Stats().direct_submits == submits + 2);
    REQUIRE(s.runtime.Stats().direct_draws == 1 + 150 + 2000 + 1);
    s.Call("nvnMemoryPoolInvalidateMappedRange", kRawPool, 0x100, 4);
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x404, 4);
    u32 written = 0;
    REQUIRE(s.mem.Read(kRawStorage + 0x100, written));
    REQUIRE(written == 7);
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + 0x404, center));
    REQUIRE(center == 0xFFFFFFFFU);
    s.Call("nvnMemoryPoolFinalize", kRawPool);
    const u64 draws = s.runtime.Stats().direct_draws;

    // Switch 2 keeps the stages and translates again at the first draw.
    Settings::SetCurrentProgramIsSwitch2(true);
    REQUIRE(s.Call("nvnProgramSetShaders", kBadProgram, 1, kBadStage) == NVN_TRUE);
    REQUIRE(s.runtime.Stats().unsupported_calls == 2);
    constexpr u64 kRetryCmd = 0x2100'1800ULL;
    s.BeginCommands(kRetryCmd);
    s.Call("nvnCommandBufferBindProgram", kRetryCmd, kBadProgram,
           static_cast<u32>(ShaderStageBits::AllGraphics));
    s.Call("nvnCommandBufferDrawArrays", kRetryCmd, kTriangles, 0, 3);
    s.Submit(s.EndCommands(kRetryCmd));
    REQUIRE(s.runtime.Stats().unsupported_calls == 3);
    REQUIRE(s.runtime.Stats().direct_draws == draws);
}

TEST_CASE("Direct NVN sends a flushed value again after the GPU replaced it",
          "[direct_nvn][buffer]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN flush after GPU write test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    const std::vector<u8> zero(0x1000);
    s.mem.WriteBytes(GuestSession::kPoolStorage, zero.data(), zero.size());
    const u64 gpu = s.InitPool();
    constexpr u64 kCmd = 0x2100'1600ULL;
    const auto flush = [&s](u32 value) {
        s.mem.Write(GuestSession::kPoolStorage, value);
        s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, 0, 0x100);
    };
    const auto run = [&s](const auto& record) {
        s.BeginCommands(kCmd);
        record();
        s.mem.Write(GuestSession::kHandles, s.EndCommands(kCmd));
        s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
        s.Call("nvnQueueFinish", GuestSession::kQueue);
    };
    const auto keep = [&](u64 offset) {
        s.Call("nvnCommandBufferCopyBufferToBuffer", kCmd, gpu, gpu + offset, 4, 0);
    };
    flush(7);
    run([&] { keep(0x400); });
    flush(9); // a change
    run([&] { keep(0x404); });
    run([&] {
        s.Call("nvnCommandBufferClearBuffer", kCmd, gpu, 4, 5);
        s.Call("nvnCommandBufferBarrier", kCmd, 0xFF);
        keep(0x408);
    });
    flush(9); // the CPU's last value once more, over the GPU's
    run([&] { keep(0x40C); });
    // Only now, as the game would then have the GPU's value.
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x400, 0x10);
    std::array<u32, 4> kept{};
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + 0x400, kept));
    REQUIRE(kept == std::array<u32, 4>{7, 9, 5, 9});
}

TEST_CASE("Direct NVN takes large ranges of a cached pool only when flushed", "[direct_nvn][abi]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN cached pool test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    constexpr u64 kDst = 128ULL << 10;
    const u64 pool_gpu = s.InitPool(256ULL << 10);
    const auto copy_list = [&](u64 cmd, u64 size) {
        s.BeginCommands(cmd);
        s.Call("nvnCommandBufferCopyBufferToBuffer", cmd, pool_gpu, pool_gpu + kDst, size, 0);
        return s.EndCommands(cmd);
    };
    const auto copied = [&](u64 list) {
        s.Submit(list);
        s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, kDst, 4);
        u32 value = 0;
        REQUIRE(s.mem.Read(GuestSession::kPoolStorage + kDst, value));
        return value;
    };
    const u64 small_copy = copy_list(0x2100'1600ULL, 256);
    const u64 large_copy = copy_list(0x2100'1800ULL, 96ULL << 10);

    s.mem.Write(GuestSession::kPoolStorage, u32{1});
    REQUIRE(copied(large_copy) == 1); // the first use takes everything
    s.mem.Write(GuestSession::kPoolStorage, u32{2});
    REQUIRE(copied(large_copy) == 1);
    s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, 0, 4);
    REQUIRE(copied(large_copy) == 2);
    s.mem.Write(GuestSession::kPoolStorage, u32{3});
    REQUIRE(copied(small_copy) == 3);

    // A large range used first does not hide a small one inside it.
    s.mem.Write(GuestSession::kPoolStorage, u32{4});
    s.mem.Write(GuestSession::kHandles, std::array<u64, 2>{large_copy, small_copy});
    s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 2, GuestSession::kHandles);
    s.Call("nvnQueueFinish", GuestSession::kQueue);
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, kDst, 4);
    u32 value = 0;
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + kDst, value));
    REQUIRE(value == 4);

    // Neither do stale CPU bytes replace what the GPU wrote.
    s.mem.Write(GuestSession::kPoolStorage + kDst, u32{0});
    s.Submit(large_copy);
    constexpr u64 kCmd = 0x2100'1A00ULL;
    constexpr u64 kEnd = 240ULL << 10;
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferCopyBufferToBuffer", kCmd, pool_gpu + kDst, pool_gpu + kEnd, 256, 0);
    s.Submit(s.EndCommands(kCmd));
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, kEnd, 4);
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + kEnd, value));
    REQUIRE(value == 4);

    // What the game reads back follows both its own flushes and later submissions.
    s.mem.Write(GuestSession::kPoolStorage + kDst, u32{5});
    s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, kDst, 4);
    s.mem.Write(GuestSession::kPoolStorage + kDst, u32{0});
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, kDst, 4);
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + kDst, value));
    REQUIRE(value == 5);
    s.mem.Write(GuestSession::kPoolStorage, u32{6});
    REQUIRE(copied(small_copy) == 6);

    // A flush while the GPU works stays, whatever the copy of that submission had.
    constexpr u64 kFlushed = kDst + (100ULL << 10);
    s.mem.Write(GuestSession::kHandles, large_copy);
    s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
    s.Call("nvnQueueFlush", GuestSession::kQueue);
    s.mem.Write(GuestSession::kPoolStorage + kFlushed, u32{7});
    s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, kFlushed, 4);
    s.Call("nvnQueueFinish", GuestSession::kQueue);
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, kFlushed, 4);
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + kFlushed, value));
    REQUIRE(value == 7);
}

TEST_CASE("Direct NVN reading back an uncached pool keeps what the CPU wrote",
          "[direct_nvn][abi]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN uncached pool test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    const u64 pool_gpu = s.InitPool(GuestSession::kPoolSize, MemoryPoolFlags::CpuUncached);
    constexpr u64 kCmd = 0x2100'1600ULL;
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferCopyBufferToBuffer", kCmd, pool_gpu, pool_gpu + 2048, 256, 0);
    const u64 list = s.EndCommands(kCmd);
    for (u32 round = 1; round <= 3; ++round) {
        REQUIRE(s.mem.Write(GuestSession::kPoolStorage, round));
        s.Submit(list);
        s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0, 4096);
        for (const u64 offset : {0ULL, 2048ULL}) {
            u32 value = 0;
            REQUIRE(s.mem.Read(GuestSession::kPoolStorage + offset, value));
            REQUIRE(value == round);
        }
    }

    // Nothing copies a pool that is gone, though it was flushed after the last submission.
    s.BeginCommands(kCmd);
    const u64 empty = s.EndCommands(kCmd);
    s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, 0, 4096);
    s.Call("nvnMemoryPoolFinalize", GuestSession::kPool);
    s.Submit(empty);
}

TEST_CASE("Direct NVN ProgramBuilder, events, sampler getters and command list lifetime",
          "[direct_nvn][abi]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN object/command list test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    const u64 pool_gpu = s.InitPool();

    constexpr u64 kEventBuilder = 0x2100'0700ULL;
    constexpr u64 kEvent = 0x2100'0800ULL;
    s.Call("nvnEventBuilderSetDefaults", kEventBuilder);
    s.Call("nvnEventBuilderSetStorage", kEventBuilder, GuestSession::kPool, 0x800);
    REQUIRE(s.Call("nvnEventInitialize", kEvent, kEventBuilder) == NVN_TRUE);
    s.Call("nvnEventSignal", kEvent, 0, 0x1234);
    u32 stored = 0;
    REQUIRE(s.mem.Read(GuestSession::kPoolStorage + 0x800, stored));
    REQUIRE(stored == 0x1234);
    REQUIRE(s.Call("nvnEventGetValue", kEvent) == 0x1234);

    // A submission waiting for a value only the CPU writes runs when nvnEventSignal writes it, and
    // the fence behind it stays unsignaled until then.
    constexpr u64 kWaitCmd = 0x2100'0900ULL;
    constexpr u64 kWaitSync = 0x2100'0A00ULL;
    constexpr u64 kReport = 0x900;
    const auto report = [&] {
        u32 value = 0;
        REQUIRE(s.mem.Read(GuestSession::kPoolStorage + kReport, value));
        return value;
    };
    u64 last_handle = 0;
    const auto submit_wait = [&](u32 reported, std::optional<u32> gpu_signal) {
        s.Call("nvnEventSignal", kEvent, 0, 0);
        s.BeginCommands(kWaitCmd);
        if (gpu_signal) {
            s.Call("nvnCommandBufferSignalEvent", kWaitCmd, kEvent, 0, 0, 0, *gpu_signal);
        }
        s.Call("nvnCommandBufferWaitEvent", kWaitCmd, kEvent, 0, 1);
        s.Call("nvnCommandBufferReportValue", kWaitCmd, reported, pool_gpu + kReport);
        last_handle = s.EndCommands(kWaitCmd);
        REQUIRE(s.mem.Write(GuestSession::kHandles, last_handle));
        s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
    };
    REQUIRE(s.Call("nvnSyncInitialize", kWaitSync, GuestSession::kDevice) == NVN_TRUE);
    submit_wait(7, std::nullopt);
    s.Call("nvnQueueFenceSync", GuestSession::kQueue, kWaitSync);
    REQUIRE(report() == 0);
    REQUIRE(s.Call("nvnSyncWait", kWaitSync, 0) ==
            static_cast<u64>(SyncWaitResult::TimeoutExpired));
    s.Call("nvnEventSignal", kEvent, 0, 1);
    REQUIRE(report() == 7);
    REQUIRE(s.Call("nvnSyncWait", kWaitSync, NVN_WAIT_TIMEOUT_MAXIMUM) !=
            static_cast<u64>(SyncWaitResult::Failed));
    // A signal earlier in the same submission satisfies the wait, but only with the right value.
    submit_wait(8, 1);
    REQUIRE(report() == 8);
    submit_wait(9, 0);
    REQUIRE(report() == 8);
    // Waiting for a held fence runs the work before it, and only that.
    s.Call("nvnQueueFenceSync", GuestSession::kQueue, kWaitSync);
    REQUIRE(s.mem.Write(GuestSession::kHandles, last_handle));
    s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
    REQUIRE(s.Call("nvnSyncWait", kWaitSync, NVN_WAIT_TIMEOUT_MAXIMUM) !=
            static_cast<u64>(SyncWaitResult::TimeoutExpired));
    REQUIRE(report() == 9);
    REQUIRE(s.mem.Write(GuestSession::kPoolStorage + kReport, u32{0}));
    // Nothing may stay behind when the game waits for the queue.
    s.Call("nvnQueueFinish", GuestSession::kQueue);
    REQUIRE(report() == 9);
    // A sync queued twice is done when its last fence is.
    for (const u32 reported : {10U, 11U}) {
        submit_wait(reported, 0);
        s.Call("nvnQueueFenceSync", GuestSession::kQueue, kWaitSync);
    }
    REQUIRE(report() == 9);
    REQUIRE(s.Call("nvnSyncWait", kWaitSync, NVN_WAIT_TIMEOUT_MAXIMUM) !=
            static_cast<u64>(SyncWaitResult::TimeoutExpired));
    REQUIRE(report() == 11);

    s.Call("nvnEventFinalize", kEvent);
    REQUIRE(s.Call("nvnEventGetValue", kEvent) == 0);

    constexpr u64 kSamplerBuilder = 0x2100'1100ULL;
    constexpr u64 kSampler = 0x2100'1200ULL;
    s.Call("nvnSamplerBuilderSetDefaults", kSamplerBuilder);
    s.Call("nvnSamplerBuilderSetDevice", kSamplerBuilder, GuestSession::kDevice);
    s.Call("nvnSamplerBuilderSetMinMagFilter", kSamplerBuilder,
           static_cast<u32>(MinFilter::Linear), static_cast<u32>(MagFilter::Nearest));
    s.Call("nvnSamplerBuilderSetWrapMode", kSamplerBuilder, static_cast<u32>(WrapMode::Repeat),
           static_cast<u32>(WrapMode::ClampToEdge), static_cast<u32>(WrapMode::Repeat));
    REQUIRE(s.Call("nvnSamplerInitialize", kSampler, kSamplerBuilder) == NVN_TRUE);
    constexpr u64 kOut = 0x2200'0000ULL;
    std::array<u32, 3> got{};
    s.Call("nvnSamplerGetMinMagFilter", kSampler, kOut, kOut + 4);
    REQUIRE(s.mem.ReadBytes(kOut, got.data(), 8));
    REQUIRE(got[0] == static_cast<u32>(MinFilter::Linear));
    REQUIRE(got[1] == static_cast<u32>(MagFilter::Nearest));
    s.Call("nvnSamplerGetWrapMode", kSampler, kOut, kOut + 4, kOut + 8);
    REQUIRE(s.mem.ReadBytes(kOut, got.data(), 12));
    REQUIRE(got[0] == static_cast<u32>(WrapMode::Repeat));
    REQUIRE(got[1] == static_cast<u32>(WrapMode::ClampToEdge));
    REQUIRE(got[2] == static_cast<u32>(WrapMode::Repeat));

    constexpr u64 kCsSpv = 0x2300'0000ULL;
    constexpr u64 kCsHdr = 0x2302'0000ULL;
    constexpr u64 kStages = 0x2302'0100ULL;
    constexpr u64 kProgramBuilder = 0x2100'1400ULL;
    constexpr u64 kProgram = 0x2100'1500ULL;
    s.mem.WriteBytes(kCsSpv, DirectNvnProofShaders::kProofCompSpirv,
                     sizeof(DirectNvnProofShaders::kProofCompSpirv));
    s.mem.Write(kCsHdr, DirectSpirvShaderHeader{
                            kDirectSpirvMagic, static_cast<u32>(ShaderStage::Compute),
                            static_cast<u32>(sizeof(DirectNvnProofShaders::kProofCompSpirv)), 0,
                            kCsSpv});
    s.mem.Write(kStages, ShaderDataGuest{0, kCsHdr});
    s.Call("nvnProgramBuilderSetDefaults", kProgramBuilder);
    s.Call("nvnProgramBuilderSetDevice", kProgramBuilder, GuestSession::kDevice);
    s.Call("nvnProgramBuilderSetShaders", kProgramBuilder, 1, kStages);
    REQUIRE(s.Call("nvnProgramInitializeFromBuilder", kProgram, kProgramBuilder) == NVN_TRUE);

    constexpr u64 kInner = 0x2100'1600ULL;
    constexpr u64 kOuter = 0x2100'1700ULL;
    s.BeginCommands(kInner);
    s.Call("nvnCommandBufferBindProgram", kInner, kProgram,
           static_cast<u32>(ShaderStageBits::Compute));
    s.Call("nvnCommandBufferBindStorageBuffer", kInner,
           static_cast<u32>(ShaderStage::Compute), 0, pool_gpu, 256);
    s.Call("nvnCommandBufferDispatchCompute", kInner, 4, 1, 1);
    const u64 inner = s.EndCommands(kInner);
    constexpr u64 kCalled = 0x2400'0700ULL;
    s.mem.Write(kCalled, inner);
    s.BeginCommands(kOuter);
    s.Call("nvnCommandBufferCallCommands", kOuter, 1, kCalled);
    const u64 outer = s.EndCommands(kOuter);
    s.Submit(outer);
    REQUIRE(s.runtime.Stats().direct_dispatches == 1);
    REQUIRE(s.runtime.Stats().unsupported_calls == 0);

    // Each list calls the one before it. Replay follows 8 calls, not 9.
    u64 chain = outer;
    for (u32 depth = 2; depth <= 9; ++depth) {
        s.mem.Write(kCalled, chain);
        s.BeginCommands(kOuter);
        s.Call("nvnCommandBufferCallCommands", kOuter, 1, kCalled);
        chain = s.EndCommands(kOuter);
        if (depth == 8) {
            s.Submit(chain);
            REQUIRE(s.runtime.Stats().direct_dispatches == 2);
            REQUIRE(s.runtime.Stats().unsupported_calls == 0);
        }
    }
    s.Submit(chain);
    REQUIRE(s.runtime.Stats().direct_dispatches == 2);
    REQUIRE(s.runtime.Stats().unsupported_calls == 1);

    s.Call("nvnDeviceFinalizeCommandHandle", GuestSession::kDevice, inner);
    s.Submit(outer);
    REQUIRE(s.runtime.Stats().direct_dispatches == 2);
    REQUIRE(s.runtime.Stats().unsupported_calls == 2);
}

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

    // The pool gets its buffer when the GPU first uses it, not for a lookup.
    REQUIRE(runtime.LocateGpuAddress(gpu_addr + 256, 128)->vk_buffer == VK_NULL_HANDLE);
    const auto ok_res = runtime.ResolveGpuAddress(gpu_addr + 256, 128, mem);
    REQUIRE(ok_res->vk_buffer != VK_NULL_HANDLE);
    REQUIRE(ok_res.has_value());
    REQUIRE(ok_res->offset == 256);
    REQUIRE_FALSE(runtime.ResolveGpuAddress(gpu_addr + 4096, 4, mem).has_value()); // Out of bounds
    REQUIRE_FALSE(
        runtime.ResolveGpuAddress(gpu_addr + 256, ~u64{0} - 128, mem).has_value()); // u64 overflow

    // Verify FlushMappedRange / InvalidateMappedRange reject u64 wrap-around safely (no OOB)
    const u64 fn_mp_flush =
        guest.CallArm64(fn_get_proc, device, mem.WriteCString(kStrings + 0x340, "nvnMemoryPoolFlushMappedRange"));
    guest.CallArm64(fn_mp_flush, mp, 0x100, ~u64{0} - 0x80ULL); // must be rejected cleanly

    // Finalize and verify use-after-finalize returns 0 / nullopt
    guest.CallArm64(fn_mp_fin, mp);
    REQUIRE_FALSE(runtime.ResolveGpuAddress(gpu_addr, 4, mem).has_value());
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

    // The next submission's results are read back too.
    std::array<u32, kCount> again{};
    for (u32 i = 0; i < kCount; ++i) {
        again[i] = i + 20U;
    }
    REQUIRE(mem.WriteBytes(kPoolStorage, again.data(), sizeof(again)));
    guest.CallArm64(fn_q_submit, queue, 1, handles_arr);
    guest.CallArm64(fn_q_finish, queue);
    guest.CallArm64(fn_mp_inval, pool, 0x400, kCount * sizeof(u32));
    REQUIRE(mem.ReadBytes(kPoolStorage + 0x400, output.data(), sizeof(output)));
    for (u32 i = 0; i < kCount; ++i) {
        REQUIRE(output[i] == (i + 20U) * 3U + 7U);
    }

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

    // The fence of an acquired image is done when the GPU is done with the frontend's copy. A copy
    // that waits for this test stands in for a slow GPU.
    if (vk.device->HasTimelineSemaphore()) {
        const auto& dld = vk.device->GetDispatchLoader();
        const VkDevice logical = *vk.device->GetLogical();
        auto signal = reinterpret_cast<PFN_vkSignalSemaphore>(
            dld.vkGetDeviceProcAddr(logical, "vkSignalSemaphore"));
        if (signal == nullptr) {
            signal = reinterpret_cast<PFN_vkSignalSemaphore>(
                dld.vkGetDeviceProcAddr(logical, "vkSignalSemaphoreKHR"));
        }
        REQUIRE(signal != nullptr);
        const VkSemaphoreTypeCreateInfo timeline{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .pNext = nullptr,
            .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
            .initialValue = 0,
        };
        const auto release = vk.device->GetLogical().CreateSemaphore({
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            .pNext = &timeline,
            .flags = 0,
        });
        const u64 sync_obj = 0x2100'0C00ULL;
        const u64 index_vaddr = 0x2100'0D00ULL;
        const u64 fn_sync_wait = resolve("nvnSyncWait");
        REQUIRE(guest.CallArm64(resolve("nvnSyncInitialize"), sync_obj, device) == NVN_TRUE);

        runtime.SetPresentCallback([&](VkImage, VkImageView, VkFormat, u32, u32) {
            const u64 released = 1;
            const VkTimelineSemaphoreSubmitInfo values{
                .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                .pNext = nullptr,
                .waitSemaphoreValueCount = 1,
                .pWaitSemaphoreValues = &released,
                .signalSemaphoreValueCount = 0,
                .pSignalSemaphoreValues = nullptr,
            };
            const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            const VkSemaphore semaphore = *release;
            const VkSubmitInfo submit{
                .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                .pNext = &values,
                .waitSemaphoreCount = 1,
                .pWaitSemaphores = &semaphore,
                .pWaitDstStageMask = &stage,
                .commandBufferCount = 0,
                .pCommandBuffers = nullptr,
                .signalSemaphoreCount = 0,
                .pSignalSemaphores = nullptr,
            };
            vk.device->GetGraphicsQueue().Submit(submit);
        });
        guest.CallArm64(fn_q_present, q_obj, w_obj, 0);
        guest.CallArm64(resolve("nvnWindowAcquireTexture"), w_obj, sync_obj, index_vaddr);
        CHECK(guest.CallArm64(fn_sync_wait, sync_obj, 0) ==
              static_cast<u64>(SyncWaitResult::TimeoutExpired));

        // A frontend that fails must not free commands the GPU still has to run.
        runtime.SetPresentCallback([](VkImage, VkImageView, VkFormat, u32, u32) {
            throw std::runtime_error{"no memory for the frame"};
        });
        CHECK_THROWS(runtime.QueuePresentTexture(q_obj, w_obj, 0, mem));

        const VkSemaphoreSignalInfo signal_info{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
            .pNext = nullptr,
            .semaphore = *release,
            .value = 1,
        };
        REQUIRE(signal(logical, &signal_info) == VK_SUCCESS);
        // Already signaled when the GPU was done before this call.
        const u64 done = guest.CallArm64(fn_sync_wait, sync_obj, NVN_WAIT_TIMEOUT_MAXIMUM);
        CHECK((done == static_cast<u64>(SyncWaitResult::ConditionSatisfied) ||
               done == static_cast<u64>(SyncWaitResult::AlreadySignaled)));
        guest.CallArm64(resolve("nvnQueueFinish"), q_obj);
        runtime.SetPresentCallback(
            [&](VkImage, VkImageView, VkFormat, u32, u32) { callback_fired = true; });
    }

    // A finalized texture stays usable for the commands recorded before, then goes away.
    guest.CallArm64(resolve("nvnTextureFinalize"), t_obj);
    for (const bool usable : {true, true, false}) {
        callback_fired = false;
        guest.CallArm64(fn_q_present, q_obj, w_obj, 0);
        REQUIRE(callback_fired == usable);
    }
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

TEST_CASE("Direct NVN records on several threads while another submits", "[direct_nvn][threads]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN threads test: no headless Vulkan device available");
        return;
    }
    constexpr u32 kThreads = 4;
    constexpr u32 kRounds = 300;
    constexpr u64 kPoolSize = 0x4000;
    constexpr u64 kArea = 0x5000'0000ULL; // one page per thread
    constexpr u64 kPageSize = SyntheticGuestMemory::kPageSize;

    GuestSession s{vk};
    const u64 gpu = s.InitPool(kPoolSize);
    REQUIRE(gpu != 0);
    // The memory adds pages on the first write, which is not safe on several threads.
    constexpr u64 kKept = kArea + (kThreads + 1) * kPageSize; // buffers that stay: the table grows
    const std::vector<u8> zero(kPageSize * (kThreads + 1) + kThreads * kRounds * 64);
    const auto kept_buffer = [](u32 t, u32 round) { return kKept + (t * kRounds + round) * 64; };
    s.mem.WriteBytes(kArea, zero.data(), zero.size());
    s.mem.WriteBytes(GuestSession::kPoolStorage, zero.data(), kPoolSize);
    if (GENERATE(false, true)) {
        s.StartReplayThread();
    }

    TrampolineTable table{0x1300'0000ULL};
    GuestAbiDispatcher dispatcher{table};
    const auto call = [&](ProcId id, u64 x0, u64 x1 = 0, u64 x2 = 0, u64 x3 = 0) {
        Registers regs;
        regs.x[0] = x0;
        regs.x[1] = x1;
        regs.x[2] = x2;
        regs.x[3] = x3;
        dispatcher.DispatchProc(id, regs, s.mem, s.runtime);
        return regs.x[0];
    };

    const u64 own = kArea + kThreads * kPageSize;
    const u64 shared = own + 0xC00; // a command buffer all threads record into
    call(ProcId::CommandBufferInitialize, shared, GuestSession::kDevice);
    call(ProcId::CommandBufferBeginRecording, shared);
    std::array<std::array<std::atomic<u64>, kRounds>, kThreads> handles{};
    std::atomic<u32> wrong = 0; // Catch2 checks are not safe on several threads
    std::atomic<u32> running = kThreads;
    std::vector<std::thread> threads;
    for (u32 t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            const u64 page = kArea + t * kPageSize;
            const u64 cmd = page;
            const u64 builder = page + 0x400;
            const u64 buffer = page + 0x800;
            const u64 offset = t * 0x1000ULL;
            wrong += call(ProcId::CommandBufferInitialize, cmd, GuestSession::kDevice) != NVN_TRUE;
            for (u32 round = 0; round < kRounds; ++round) {
                call(ProcId::BufferBuilderSetDefaults, builder);
                call(ProcId::BufferBuilderSetDevice, builder, GuestSession::kDevice);
                call(ProcId::BufferBuilderSetStorage, builder, GuestSession::kPool, offset, 0x1000);
                wrong += call(ProcId::BufferInitialize, buffer, builder) != NVN_TRUE;
                const u64 address = call(ProcId::BufferGetAddress, buffer);
                wrong += address != gpu + offset;
                wrong += call(ProcId::BufferMap, buffer) != GuestSession::kPoolStorage + offset;
                call(ProcId::BufferBuilderSetStorage, builder, GuestSession::kPool, offset + round, 1);
                wrong += call(ProcId::BufferInitialize, kept_buffer(t, round), builder) != NVN_TRUE;
                wrong += call(ProcId::BufferGetAddress, kept_buffer(t, round / 2)) !=
                         gpu + offset + round / 2;
                call(ProcId::CommandBufferBeginRecording, cmd);
                for (u32 i = 0; i < 8; ++i) {
                    call(ProcId::CommandBufferClearBuffer, cmd, address + i * 4, 4,
                         (t << 24) | (round << 8) | i);
                }
                call(ProcId::CommandBufferClearBuffer, shared, address + 0x100 + round * 4, 4, round + 1);
                const u64 handle = call(ProcId::CommandBufferEndRecording, cmd);
                wrong += handle == 0;
                handles[t][round] = handle;
                call(ProcId::BufferFinalize, buffer);
                // A read back that a replay has just recorded must not bring older bytes back.
                s.mem.Write(GuestSession::kPoolStorage + offset + 0xF00, round + 1);
                call(ProcId::MemoryPoolFlushMappedRange, GuestSession::kPool, offset + 0xF00, 4);
                call(ProcId::MemoryPoolInvalidateMappedRange, GuestSession::kPool, offset + 0xF00, 4);
                u32 kept = 0;
                s.mem.Read(GuestSession::kPoolStorage + offset + 0xF00, kept);
                wrong += kept != round + 1;
            }
            --running;
        });
    }
    // Submits what is ready, and makes every table grow while the others use them.
    std::array<u32, kThreads> next{};
    const auto submit_ready = [&] {
        for (u32 t = 0; t < kThreads; ++t) {
            if (next[t] < kRounds) {
                if (const u64 handle = handles[t][next[t]]) {
                    s.mem.Write(own + 0x800, handle);
                    call(ProcId::QueueSubmitCommands, GuestSession::kQueue, 1, own + 0x800);
                    ++next[t];
                }
            }
        }
    };
    while (running != 0) {
        call(ProcId::MemoryPoolFlushMappedRange, GuestSession::kPool, 0x800, 4);
        call(ProcId::CommandBufferInitialize, own, GuestSession::kDevice);
        call(ProcId::SyncInitialize, own + 0x400, GuestSession::kDevice);
        submit_ready();
    }
    for (auto& thread : threads) {
        thread.join();
    }
    while (std::ranges::any_of(next, [](u32 n) { return n < kRounds; })) {
        submit_ready();
    }
    s.mem.Write(own + 0x800, call(ProcId::CommandBufferEndRecording, shared));
    call(ProcId::QueueSubmitCommands, GuestSession::kQueue, 1, own + 0x800);
    call(ProcId::QueueFinish, GuestSession::kQueue);
    call(ProcId::MemoryPoolInvalidateMappedRange, GuestSession::kPool, 0, kPoolSize);
    for (u32 i = 0; i < kThreads * kRounds; ++i) {
        wrong += call(ProcId::BufferGetAddress, kept_buffer(i / kRounds, i % kRounds)) !=
                 gpu + i / kRounds * 0x1000ULL + i % kRounds;
    }
    REQUIRE(wrong == 0);
    REQUIRE(s.runtime.Stats().unsupported_calls == 0);
    for (u32 t = 0; t < kThreads; ++t) {
        for (u32 i = 0; i < 8; ++i) {
            u32 value = 0;
            s.mem.Read(GuestSession::kPoolStorage + t * 0x1000ULL + i * 4, value);
            REQUIRE(value == ((t << 24) | ((kRounds - 1) << 8) | i));
        }
        std::array<u32, kRounds> values{};
        s.mem.Read(GuestSession::kPoolStorage + t * 0x1000ULL + 0x100, values);
        for (u32 round = 0; round < kRounds; ++round) {
            REQUIRE(values[round] == round + 1);
        }
    }
}

TEST_CASE("Direct NVN replay thread keeps the order of submissions, fences and presents",
          "[direct_nvn][threads]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN replay thread test: no headless Vulkan device available");
        return;
    }
    constexpr u64 kEventBuilder = 0x2100'0700ULL;
    constexpr u64 kEvent = 0x2100'0800ULL;
    constexpr u64 kCmd = 0x2100'0900ULL;
    constexpr u64 kSync = 0x2100'0A00ULL;
    constexpr u64 kOther = 0x2100'0B00ULL;
    constexpr u64 kTexture = 0x2100'0E00ULL;
    constexpr u64 kWindowBuilder = 0x2100'0F00ULL;
    constexpr u64 kWindow = 0x2100'1000ULL;
    constexpr u64 kList = 0x2100'1100ULL;
    constexpr u64 kIndex = 0x2100'1200ULL;
    constexpr u64 kReport = 0x900;
    const auto ok = [](u64 result) {
        return result == static_cast<u64>(SyncWaitResult::AlreadySignaled) ||
               result == static_cast<u64>(SyncWaitResult::ConditionSatisfied);
    };
    std::atomic<u32> presents = 0;
    std::atomic<u32> report_at_present = 0;
    std::mutex queue_mutex; // the runtime uses it until the session is gone
    GuestSession s{vk};
    const std::vector<u8> zero(SyntheticGuestMemory::kPageSize);
    for (const u64 page : {0x2100'1000ULL, 0x2400'0000ULL, GuestSession::kPoolStorage}) {
        s.mem.WriteBytes(page, zero.data(), zero.size());
    }
    const u64 pool_gpu = s.InitPool();
    const auto report = [&] {
        u32 value = 0;
        s.mem.Read(GuestSession::kPoolStorage + kReport, value);
        return value;
    };
    s.Call("nvnEventBuilderSetDefaults", kEventBuilder);
    s.Call("nvnEventBuilderSetStorage", kEventBuilder, GuestSession::kPool, 0x800);
    REQUIRE(s.Call("nvnEventInitialize", kEvent, kEventBuilder) == NVN_TRUE);
    REQUIRE(s.Call("nvnSyncInitialize", kSync, GuestSession::kDevice) == NVN_TRUE);
    s.InitTexture2D(kTexture, Format::RGBA8, 32, 16);
    s.mem.Write(kList, kTexture);
    s.Call("nvnWindowBuilderSetDefaults", kWindowBuilder);
    s.Call("nvnWindowBuilderSetDevice", kWindowBuilder, GuestSession::kDevice);
    s.Call("nvnWindowBuilderSetTextures", kWindowBuilder, 1, kList);
    REQUIRE(s.Call("nvnWindowInitialize", kWindow, kWindowBuilder) == NVN_TRUE);
    s.runtime.SetQueueSubmitMutex(&queue_mutex);
    s.runtime.SetPresentCallback([&](VkImage, VkImageView, VkFormat, u32, u32) {
        report_at_present = report();
        ++presents;
        if (presents == 3) {
            throw std::runtime_error{"a failed present must not stop the replay thread"};
        }
    });
    s.StartReplayThread();

    for (u32 round = 1; round <= 40; ++round) {
        s.Call("nvnEventSignal", kEvent, 0, 0);
        s.BeginCommands(kCmd);
        s.Call("nvnCommandBufferWaitEvent", kCmd, kEvent, 0, 1);
        s.Call("nvnCommandBufferReportValue", kCmd, round, pool_gpu + kReport);
        s.Call("nvnCommandBufferClearBuffer", kCmd, pool_gpu + 0x100, 4, round);
        s.mem.Write(GuestSession::kHandles, s.EndCommands(kCmd));
        s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
        // The sync was signaled in the last round, which must not count.
        s.Call("nvnQueueFenceSync", GuestSession::kQueue, kSync);
        CHECK(s.Call("nvnQueueWaitSync", GuestSession::kQueue, kSync) == NVN_TRUE);
        CHECK(s.Call("nvnSyncWait", kSync, 0) == static_cast<u64>(SyncWaitResult::TimeoutExpired));
        // Neither a flush nor a call that stops the replay waits for the signal.
        s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, 0x200, 4);
        REQUIRE(s.Call("nvnSyncInitialize", kOther, GuestSession::kDevice) == NVN_TRUE);
        s.Call("nvnSyncFinalize", kOther);
        CHECK(report() == round - 1);
        CHECK(s.Call("nvnEventGetValue", kEvent) == 0);
        s.Call("nvnEventSignal", kEvent, 0, 1);
        CHECK(s.Call("nvnEventGetValue", kEvent) == 1);
        s.Call("nvnQueuePresentTexture", GuestSession::kQueue, kWindow, 0);
        CHECK(ok(s.Call("nvnSyncWait", kSync, NVN_WAIT_TIMEOUT_MAXIMUM)));
        CHECK(report() == round);
        s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0x100, 4);
        u32 cleared = 0;
        s.mem.Read(GuestSession::kPoolStorage + 0x100, cleared);
        CHECK(cleared == round);
        // The image comes back only when its present has run, after the submission before it.
        s.Call("nvnWindowAcquireTexture", kWindow, kSync, kIndex);
        CHECK(presents == round);
        CHECK(report_at_present == round);
    }

    // A thread waiting for one fence must not run later work before its signal, even when the first
    // signal and the later submission come during the wait.
    constexpr u64 kLater = 0x2100'1300ULL;
    s.Call("nvnEventBuilderSetStorage", kEventBuilder, GuestSession::kPool, 0x804);
    REQUIRE(s.Call("nvnEventInitialize", kLater, kEventBuilder) == NVN_TRUE);
    const auto list = [&](u64 event, u64 address, u32 value) {
        s.BeginCommands(kCmd);
        s.Call("nvnCommandBufferWaitEvent", kCmd, event, 0, 1);
        s.Call("nvnCommandBufferReportValue", kCmd, value, pool_gpu + address);
        return s.EndCommands(kCmd);
    };
    std::atomic<u32> failed = 0;
    u32 kept = 0;
    for (u32 round = 1; round <= 200; ++round) {
        s.Call("nvnEventSignal", kEvent, 0, 0);
        s.Call("nvnEventSignal", kLater, 0, 0);
        const u64 first = list(kEvent, kReport, 1000 + round);
        const u64 second = list(kLater, kReport + 0x10, round);
        s.mem.Write(GuestSession::kHandles, first);
        s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
        s.Call("nvnQueueFenceSync", GuestSession::kQueue, kSync);
        s.mem.Write(GuestSession::kHandles, second);
        std::thread waiting{[&] {
            failed += !ok(static_cast<u64>(
                s.runtime.SyncWait(kSync, NVN_WAIT_TIMEOUT_MAXIMUM, s.mem)));
        }};
        s.Call("nvnEventSignal", kEvent, 0, 1);
        s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
        waiting.join();
        u32 later = 0;
        s.mem.Read(GuestSession::kPoolStorage + kReport + 0x10, later);
        kept += later == round - 1;
        s.Call("nvnEventSignal", kLater, 0, 1);
        s.Call("nvnQueueFinish", GuestSession::kQueue);
        CHECK(report() == 1000 + round);
    }
    CHECK(failed == 0);
    CHECK(kept == 200);

    // Work that still waits for a signal must not keep the runtime from going away.
    s.Call("nvnEventSignal", kLater, 0, 0);
    s.Call("nvnQueueSubmitCommands", GuestSession::kQueue, 1, GuestSession::kHandles);
}

TEST_CASE("Direct NVN buffers are ranges of a pool: size, address and mapping",
          "[direct_nvn][buffer]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN buffer range test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    const u64 pool_gpu = s.InitPool(0x2800);
    constexpr u64 kBuilder = 0x2100'0900ULL;
    constexpr u64 kBuffer = 0x2100'0A00ULL;
    constexpr u64 kOffset = 0x1400;
    constexpr u64 kSize = 0x800;
    s.Call("nvnBufferBuilderSetDefaults", kBuilder);
    s.Call("nvnBufferBuilderSetDevice", kBuilder, GuestSession::kDevice);
    s.Call("nvnBufferBuilderSetStorage", kBuilder, GuestSession::kPool, kOffset, kSize);
    REQUIRE(s.Call("nvnBufferInitialize", kBuffer, kBuilder) == NVN_TRUE);
    REQUIRE(s.Call("nvnBufferGetSize", kBuffer) == kSize);
    REQUIRE(s.Call("nvnBufferGetMemoryPool", kBuffer) == GuestSession::kPool);
    REQUIRE(s.Call("nvnBufferGetMemoryOffset", kBuffer) == kOffset);
    REQUIRE(s.Call("nvnBufferGetAddress", kBuffer) == pool_gpu + kOffset);
    REQUIRE(s.Call("nvnBufferMap", kBuffer) == GuestSession::kPoolStorage + kOffset);
}

TEST_CASE("Direct NVN copies pool bytes 0x400 to 0x1400 between buffers, flushed and read back",
          "[direct_nvn][buffer]") {
    HeadlessVulkanFixture vk;
    if (!vk.available) {
        WARN("Skipping Direct NVN buffer copy test: no headless Vulkan device available");
        return;
    }
    GuestSession s{vk};
    constexpr u64 kSrcOff = 0x400;
    constexpr u64 kDstOff = 0x1400;
    constexpr u64 kBytes = 0x1000;
    constexpr u64 kPoolBytes = 0x2800;
    constexpr u64 kBuilder = 0x2100'0900ULL;
    constexpr u64 kSrc = 0x2100'0A00ULL;
    constexpr u64 kDst = 0x2100'0B00ULL;
    constexpr u64 kCmd = 0x2100'1600ULL;
    constexpr u8 kPreset = 0x5A;
    const u64 pool_gpu = s.InitPool(kPoolBytes);
    const auto make_buffer = [&](u64 buffer, u64 offset) {
        s.Call("nvnBufferBuilderSetDefaults", kBuilder);
        s.Call("nvnBufferBuilderSetDevice", kBuilder, GuestSession::kDevice);
        s.Call("nvnBufferBuilderSetStorage", kBuilder, GuestSession::kPool, offset, kBytes);
        REQUIRE(s.Call("nvnBufferInitialize", buffer, kBuilder) == NVN_TRUE);
    };
    make_buffer(kSrc, kSrcOff);
    make_buffer(kDst, kDstOff);

    std::vector<u8> pattern(kBytes);
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<u8>(i * 7U + (i >> 8) * 31U + 3U);
    }
    const std::vector<u8> preset(kPoolBytes, kPreset);
    REQUIRE(s.mem.WriteBytes(GuestSession::kPoolStorage, preset.data(), preset.size()));
    s.Call("nvnMemoryPoolFlushMappedRange", GuestSession::kPool, 0, kPoolBytes);
    REQUIRE(s.mem.WriteBytes(GuestSession::kPoolStorage + kSrcOff, pattern.data(), kBytes));
    s.Call("nvnBufferFlushMappedRange", kSrc, 0, kBytes);

    const u64 src_gpu = s.Call("nvnBufferGetAddress", kSrc);
    const u64 dst_gpu = s.Call("nvnBufferGetAddress", kDst);
    REQUIRE(src_gpu == pool_gpu + kSrcOff);
    REQUIRE(dst_gpu == pool_gpu + kDstOff);
    s.BeginCommands(kCmd);
    s.Call("nvnCommandBufferCopyBufferToBuffer", kCmd, src_gpu, dst_gpu, kBytes, 0);
    s.Submit(s.EndCommands(kCmd));

    // The destination buffer alone first, so a wrong offset cannot hide behind the whole pool.
    s.Call("nvnBufferInvalidateMappedRange", kDst, 0, kBytes);
    std::vector<u8> read(kBytes);
    REQUIRE(s.mem.ReadBytes(GuestSession::kPoolStorage + kDstOff, read.data(), kBytes));
    CHECK(read == pattern);

    // Then the whole pool: the source and destination are the pattern, the rest keeps the preset.
    s.Call("nvnMemoryPoolInvalidateMappedRange", GuestSession::kPool, 0, kPoolBytes);
    std::vector<u8> pool(kPoolBytes);
    REQUIRE(s.mem.ReadBytes(GuestSession::kPoolStorage, pool.data(), pool.size()));
    std::size_t wrong = 0;
    for (std::size_t at = 0; at < pool.size(); ++at) {
        u8 want = kPreset;
        if (at >= kSrcOff && at < kSrcOff + kBytes) {
            want = pattern[at - kSrcOff];
        } else if (at >= kDstOff && at < kDstOff + kBytes) {
            want = pattern[at - kDstOff];
        }
        wrong += pool[at] != want ? 1U : 0U;
    }
    CHECK(wrong == 0);
}
