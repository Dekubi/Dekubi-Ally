// SPDX-License-Identifier: GPL-3.0-or-later AND MIT
// Intel XeSS-FG / XeLL Vulkan-D3D12 interoperability adapted from MKW-THWOMP 0.4.0
// vk_xefg.cpp (SteelTemple / STS78721). MIT notice in externals/mkw-thwomp/LICENSE.
// Uses Dekubi's device, signed SDK loading, per-session state, and temporal snapshots.
#include "video_core/renderer_vulkan/present/intel_presenter.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "video_core/frame_gen/runtime_status.h"
#include "video_core/renderer_vulkan/vk_present_manager.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vendor_module.h"
#include "video_core/vulkan_common/vulkan_device.h"

#ifdef _WIN32
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>
#include <d3d12.h>
#include <dxgi1_6.h>
#ifndef VK_KHR_external_memory_win32
#include <vulkan/vulkan_win32.h>
#endif
#include <xell/xell.h>
#include <xell/xell_d3d12.h>
#include <xess_fg/xefg_swapchain.h>
#include <xess_fg/xefg_swapchain_d3d12.h>
#endif

namespace Vulkan::Temporal {
#ifdef _WIN32
namespace {
void rt_log(const char* format, ...) {
    char buffer[1024]{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    LOG_INFO(Render_Vulkan, "{}", buffer);
}

static constexpr IID kIID_IDXGIAdapter1 = {
    0x29038f61, 0x3839, 0x4626, {0x91, 0xfd, 0x08, 0x68, 0x79, 0x01, 0x1a, 0x05}};
static constexpr IID kIID_IDXGIFactory2 = {
    0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}};
static constexpr IID kIID_IDXGIFactory4 = {
    0x1bc6ea02, 0xef36, 0x464f, {0xbf, 0x0c, 0x21, 0xca, 0x39, 0xe5, 0x16, 0x8a}};
static constexpr IID kIID_IDXGIFactory5 = {
    0x7632e1f5, 0xee65, 0x4dca, {0x87, 0xfd, 0x84, 0xcd, 0x75, 0xf8, 0x83, 0x8d}};
static constexpr IID kIID_IDXGISwapChain3 = {
    0x94d99bdb, 0xf1f8, 0x4ab0, {0xb2, 0x36, 0x7d, 0xa0, 0x17, 0x0e, 0xda, 0xb1}};
static constexpr IID kIID_ID3D12Device = {
    0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7}};
static constexpr IID kIID_ID3D12CommandQueue = {
    0x0ec870a6, 0x5d7e, 0x4c22, {0x8c, 0xfc, 0x5b, 0xaa, 0xe0, 0x76, 0x16, 0xed}};
static constexpr IID kIID_ID3D12CommandAllocator = {
    0x6102dee4, 0xaf59, 0x4b09, {0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24}};
static constexpr IID kIID_ID3D12GraphicsCommandList = {
    0x5b160d0f, 0xac1b, 0x4185, {0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55}};
static constexpr IID kIID_ID3D12Fence = {
    0x0a753dcf, 0xc4d8, 0x4b91, {0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76}};
static constexpr IID kIID_ID3D12Resource = {
    0x696442be, 0xa72e, 0x4059, {0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad}};

using PFN_CreateDXGIFactory2_t = HRESULT(WINAPI *)(UINT, REFIID, void **);
using PFN_D3D12CreateDevice_t = HRESULT(WINAPI *)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);

static constexpr uint32_t kSlots = 3;

struct SharedTex {
    ID3D12Resource *d3d = nullptr;
    VkImage vk_img = VK_NULL_HANDLE;
    VkDeviceMemory vk_mem = VK_NULL_HANDLE;
    VkImageView vk_view = VK_NULL_HANDLE;
    int released = 0;
};

struct XefgState {
    std::mutex mu;
    std::shared_mutex xell_mu;

    bool d3d_tried = false;
    bool d3d_ok = false;
    bool quarantined{};
    HMODULE h_dxgi = nullptr;
    HMODULE h_d3d12 = nullptr;
    IDXGIFactory4 *factory4 = nullptr;
    IDXGIFactory2 *factory2 = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    ID3D12Device *dev = nullptr;
    ID3D12CommandQueue *queue = nullptr;
    bool allow_tearing = false;
    char adapter_name[128] = {};

    bool xell_dll_tried = false;
    bool xell_dll_ok = false;
    bool xell_ctx_tried = false;
    bool xell_failed = false;
    HMODULE h_xell = nullptr;
    decltype(&xellGetVersion) fn_xell_version = nullptr;
    decltype(&xellD3D12CreateContext) fn_xell_create = nullptr;
    decltype(&xellDestroyContext) fn_xell_destroy = nullptr;
    decltype(&xellSetSleepMode) fn_xell_set_mode = nullptr;
    decltype(&xellGetSleepMode) fn_xell_get_mode = nullptr;
    decltype(&xellSleep) fn_xell_sleep = nullptr;
    decltype(&xellAddMarkerData) fn_xell_marker = nullptr;
    decltype(&xellSetLoggingCallback) fn_xell_log = nullptr;
    decltype(&xellGetFramesReports) fn_xell_reports = nullptr;
    xell_context_handle_t xell_ctx = nullptr;
    char xell_ver[32] = {};
    int xell_mode_en = -1;
    uint32_t xell_mode_us = 0;
    std::atomic<int> xell_active{0};
    std::atomic<uint32_t> xell_slept_fid{0};
    std::atomic<uint64_t> xell_sleep_calls{0};
    std::atomic<uint64_t> xell_sleep_ok{0};
    std::atomic<uint64_t> xell_sleep_err{0};
    std::atomic<uint64_t> xell_marker_calls{0};

    bool xefg_dll_tried = false;
    bool xefg_dll_ok = false;
    std::atomic<int> xefg_perm_fail{0};
    HMODULE h_xefg = nullptr;
    decltype(&xefgSwapChainGetVersion) fn_fg_version = nullptr;
    decltype(&xefgSwapChainD3D12CreateContext) fn_fg_create = nullptr;
    decltype(&xefgSwapChainGetProperties) fn_fg_props = nullptr;
    decltype(&xefgSwapChainSetLatencyReduction) fn_fg_set_xell = nullptr;
    decltype(&xefgSwapChainD3D12InitFromSwapChainDesc) fn_fg_init_desc = nullptr;
    decltype(&xefgSwapChainD3D12GetSwapChainPtr) fn_fg_get_sc = nullptr;
    decltype(&xefgSwapChainSetEnabled) fn_fg_set_enabled = nullptr;
    decltype(&xefgSwapChainSetNumInterpolatedFrames) fn_fg_set_num_interp = nullptr;
    decltype(&xefgSwapChainSetUiCompositionState) fn_fg_set_ui_state = nullptr;
    decltype(&xefgSwapChainD3D12TagFrameResource) fn_fg_tag_res = nullptr;
    decltype(&xefgSwapChainTagFrameConstants) fn_fg_tag_const = nullptr;
    decltype(&xefgSwapChainSetPresentId) fn_fg_set_pid = nullptr;
    decltype(&xefgSwapChainGetLastPresentStatus) fn_fg_last_status = nullptr;
    decltype(&xefgSwapChainSetLoggingCallback) fn_fg_log = nullptr;
    decltype(&xefgSwapChainDestroy) fn_fg_destroy = nullptr;
    char xefg_ver[32] = {};

    xefg_swapchain_handle_t xefg_ctx = nullptr;
    IDXGISwapChain3 *sc3 = nullptr;
    HWND hwnd = nullptr;
    uint32_t width = 0, height = 0;
    uint32_t max_interp = 0;
    uint32_t cur_interp = 1;
    std::atomic<int> active{0};
    std::atomic<int> active_mult{1};
    std::atomic<uint64_t> gen_frames{0};
    uint64_t presents = 0;
    uint32_t last_pid = 0;

    ID3D12Fence *vk_to_d3d_fence = nullptr;
    VkSemaphore vk_to_d3d_sem = VK_NULL_HANDLE;
    uint64_t vk_to_d3d_seq = 0;

    ID3D12Fence *d3d_to_vk_fence = nullptr;
    VkSemaphore d3d_to_vk_sem = VK_NULL_HANDLE;
    HANDLE d3d_fence_event = nullptr;
    uint64_t d3d_to_vk_seq = 0;

    uint64_t slot_d3d_done[kSlots] = {};
    uint32_t next_slot = 0;

    ID3D12CommandAllocator *cmd_alloc[kSlots] = {};
    ID3D12GraphicsCommandList *cmd_list[kSlots] = {};

    SharedTex color[kSlots] = {};
    SharedTex mv[kSlots] = {};
    SharedTex depth[kSlots] = {};
    int depth_cleared[kSlots] = {};
    float mv_scale_x[kSlots] = {1.0f, 1.0f, 1.0f};
    float mv_scale_y[kSlots] = {1.0f, 1.0f, 1.0f};

    float jitter[2]{};
};
struct VkCtx {
    VkDevice device{};
    PFN_vkDestroyImageView vkDestroyImageView{};
    PFN_vkDestroyImage vkDestroyImage{};
    PFN_vkFreeMemory vkFreeMemory{};
    PFN_vkCreateImage vkCreateImage{};
    PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements{};
    PFN_vkGetMemoryWin32HandlePropertiesKHR vkGetMemoryWin32HandlePropertiesKHR{};
    PFN_vkAllocateMemory vkAllocateMemory{};
    PFN_vkBindImageMemory vkBindImageMemory{};
    PFN_vkCreateImageView vkCreateImageView{};
    PFN_vkDestroySemaphore vkDestroySemaphore{};
    PFN_vkCreateSemaphore vkCreateSemaphore{};
    PFN_vkImportSemaphoreWin32HandleKHR vkImportSemaphoreWin32HandleKHR{};
    const Device* host{};
    Scheduler* scheduler{};
    uint8_t device_luid[8]{};
    bool device_luid_valid{};
    bool has_ext_mem_win32{};
    bool has_ext_sem_win32{};
    VkPhysicalDeviceMemoryProperties mem_props{};
    mutable XefgState state;
};
const char *xell_err_str(xell_result_t r) {
    switch (r) {
    case XELL_RESULT_SUCCESS: return "SUCCESS";
    case XELL_RESULT_ERROR_UNSUPPORTED_DEVICE: return "UNSUPPORTED_DEVICE";
    case XELL_RESULT_ERROR_UNSUPPORTED_DRIVER: return "UNSUPPORTED_DRIVER";
    case XELL_RESULT_ERROR_UNINITIALIZED: return "UNINITIALIZED";
    case XELL_RESULT_ERROR_INVALID_ARGUMENT: return "INVALID_ARGUMENT";
    case XELL_RESULT_ERROR_DEVICE: return "DEVICE";
    case XELL_RESULT_ERROR_NOT_IMPLEMENTED: return "NOT_IMPLEMENTED";
    case XELL_RESULT_ERROR_INVALID_CONTEXT: return "INVALID_CONTEXT";
    case XELL_RESULT_ERROR_UNSUPPORTED: return "UNSUPPORTED";
    default: return "UNKNOWN";
    }
}

const char *xefg_err_str(xefg_swapchain_result_t r) {
    switch (r) {
    case XEFG_SWAPCHAIN_RESULT_SUCCESS: return "SUCCESS";
    case XEFG_SWAPCHAIN_RESULT_WARNING_OLD_DRIVER: return "WARNING_OLD_DRIVER";
    case XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES: return "WARNING_TOO_FEW_FRAMES";
    case XEFG_SWAPCHAIN_RESULT_WARNING_FRAMES_ID_MISMATCH: return "WARNING_FRAMES_ID_MISMATCH";
    case XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS: return "WARNING_MISSING_PRESENT_STATUS";
    case XEFG_SWAPCHAIN_RESULT_WARNING_RESOURCE_SIZES_MISMATCH: return "WARNING_RESOURCE_SIZES_MISMATCH";
    case XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DEVICE: return "UNSUPPORTED_DEVICE";
    case XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DRIVER: return "UNSUPPORTED_DRIVER";
    case XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED: return "UNINITIALIZED";
    case XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT: return "INVALID_ARGUMENT";
    case XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE_OUT_OF_MEMORY: return "DEVICE_OUT_OF_MEMORY";
    case XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE: return "DEVICE";
    case XEFG_SWAPCHAIN_RESULT_ERROR_NOT_IMPLEMENTED: return "NOT_IMPLEMENTED";
    case XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_CONTEXT: return "INVALID_CONTEXT";
    case XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS: return "OPERATION_IN_PROGRESS";
    case XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED: return "UNSUPPORTED";
    case XEFG_SWAPCHAIN_RESULT_ERROR_CANT_LOAD_LIBRARY: return "CANT_LOAD_LIBRARY";
    case XEFG_SWAPCHAIN_RESULT_ERROR_MISMATCH_INPUT_RESOURCES: return "MISMATCH_INPUT_RESOURCES";
    case XEFG_SWAPCHAIN_RESULT_ERROR_INCORRECT_OUTPUT_RESOURCES: return "INCORRECT_OUTPUT_RESOURCES";
    case XEFG_SWAPCHAIN_RESULT_ERROR_INCORRECT_INPUT_RESOURCES: return "INCORRECT_INPUT_RESOURCES";
    case XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED: return "LATENCY_REDUCTION_UNSUPPORTED";
    case XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_FUNCTION_MISSING: return "LATENCY_REDUCTION_FUNCTION_MISSING";
    case XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE: return "HRESULT_FAILURE";
    case XEFG_SWAPCHAIN_RESULT_ERROR_DXGI_INVALID_CALL: return "DXGI_INVALID_CALL";
    case XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE: return "POINTER_STILL_IN_USE";
    case XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_DESCRIPTOR_HEAP: return "INVALID_DESCRIPTOR_HEAP";
    case XEFG_SWAPCHAIN_RESULT_ERROR_WRONG_CALL_ORDER: return "WRONG_CALL_ORDER";
    default: return "UNKNOWN";
    }
}

void on_xell_log(const char *msg, xell_logging_level_t lvl) {
    if (lvl >= XELL_LOGGING_LEVEL_ERROR)
        rt_log("xell: Intel error: %s", msg ? msg : "");
    else if (lvl >= XELL_LOGGING_LEVEL_WARNING)
        rt_log("xell: Intel warn: %s", msg ? msg : "");
}

void on_xefg_log(const char *msg, xefg_swapchain_logging_level_t lvl, void *user) {
    (void)user;
    if (lvl >= XEFG_SWAPCHAIN_LOGGING_LEVEL_ERROR)
        rt_log("xefg: Intel error: %s", msg ? msg : "");
    else if (lvl >= XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING)
        rt_log("xefg: Intel warn: %s", msg ? msg : "");
}

std::string wide_to_utf8(const wchar_t* str) {
    return Common::FS::PathToUTF8String(std::filesystem::path{str});
}
HMODULE load_sdk_dll(const wchar_t* name, const char*) {
    const auto folder = Common::FS::GetEdenPath(Common::FS::EdenPath::XessDir);
    return VendorModule::Load(folder / name, VendorModule::Publisher::Intel);
}
bool ensure_d3d12_locked(XefgState &s, const VkCtx *c) {
    if (s.d3d_tried) return s.d3d_ok;
    s.d3d_tried = true;
    if (!c) return false;

    s.h_dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    s.h_d3d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!s.h_dxgi || !s.h_d3d12) {
        rt_log("xefg: failed to load dxgi.dll / d3d12.dll (err %lu)", (unsigned long)GetLastError());
        return false;
    }
    auto fn_factory2 = reinterpret_cast<PFN_CreateDXGIFactory2_t>(GetProcAddress(s.h_dxgi, "CreateDXGIFactory2"));
    auto fn_d3d12_dev = reinterpret_cast<PFN_D3D12CreateDevice_t>(GetProcAddress(s.h_d3d12, "D3D12CreateDevice"));
    if (!fn_factory2 || !fn_d3d12_dev) {
        rt_log("xefg: missing CreateDXGIFactory2 or D3D12CreateDevice");
        return false;
    }

    HRESULT hr = fn_factory2(0, kIID_IDXGIFactory4, reinterpret_cast<void **>(&s.factory4));
    if (FAILED(hr) || !s.factory4) {
        rt_log("xefg: CreateDXGIFactory2(IDXGIFactory4) failed (hr=0x%08lx)", (unsigned long)hr);
        return false;
    }
    hr = s.factory4->QueryInterface(kIID_IDXGIFactory2, reinterpret_cast<void **>(&s.factory2));
    if (FAILED(hr) || !s.factory2) {
        rt_log("xefg: QueryInterface(IDXGIFactory2) failed (hr=0x%08lx)", (unsigned long)hr);
        return false;
    }

    IDXGIFactory5 *factory5 = nullptr;
    if (SUCCEEDED(s.factory4->QueryInterface(kIID_IDXGIFactory5, reinterpret_cast<void **>(&factory5))) && factory5) {
        BOOL tearing = FALSE;
        if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))))
            s.allow_tearing = (tearing != FALSE);
        factory5->Release();
    }

    if (c->device_luid_valid) {
        LUID luid{};
        static_assert(sizeof(LUID) == 8, "LUID must be 8 bytes");
        std::memcpy(&luid, c->device_luid, 8);
        hr = s.factory4->EnumAdapterByLuid(luid, kIID_IDXGIAdapter1, reinterpret_cast<void **>(&s.adapter));
        if (FAILED(hr) || !s.adapter) {
            rt_log("xefg: EnumAdapterByLuid(%08lx:%08lx) failed (hr=0x%08lx)",
                   (unsigned long)luid.HighPart, (unsigned long)luid.LowPart, (unsigned long)hr);
            return false;
        }
    } else {
        return false; // Never import resources from a different adapter.
    }

    DXGI_ADAPTER_DESC1 ad{};
    if (SUCCEEDED(s.adapter->GetDesc1(&ad))) {
        std::string nm = wide_to_utf8(ad.Description);
        std::snprintf(s.adapter_name, sizeof s.adapter_name, "%s", nm.c_str());
    }

    hr = fn_d3d12_dev(s.adapter, D3D_FEATURE_LEVEL_12_0, kIID_ID3D12Device, reinterpret_cast<void **>(&s.dev));
    if (FAILED(hr) || !s.dev)
        hr = fn_d3d12_dev(s.adapter, D3D_FEATURE_LEVEL_11_0, kIID_ID3D12Device, reinterpret_cast<void **>(&s.dev));
    if (FAILED(hr) || !s.dev) {
        rt_log("xefg: D3D12CreateDevice on '%s' failed (hr=0x%08lx)", s.adapter_name, (unsigned long)hr);
        return false;
    }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    qd.NodeMask = 0;
    hr = s.dev->CreateCommandQueue(&qd, kIID_ID3D12CommandQueue, reinterpret_cast<void **>(&s.queue));
    if (FAILED(hr) || !s.queue) {
        rt_log("xefg: CreateCommandQueue failed (hr=0x%08lx)", (unsigned long)hr);
        return false;
    }

    rt_log("xefg: D3D12 interop device ready on '%s' (LUID=%08lx:%08lx, tearing=%d)",
           s.adapter_name, (unsigned long)ad.AdapterLuid.HighPart, (unsigned long)ad.AdapterLuid.LowPart,
           s.allow_tearing ? 1 : 0);
    s.d3d_ok = true;
    return true;
}

bool load_xell_dll_locked(XefgState &s) {
    if (s.xell_dll_tried) return s.xell_dll_ok;
    s.xell_dll_tried = true;
    s.h_xell = load_sdk_dll(L"libxell.dll", "xell");
    if (!s.h_xell) return false;

    auto sym = [&](const char *n) { return reinterpret_cast<void *>(GetProcAddress(s.h_xell, n)); };
    s.fn_xell_version = (decltype(s.fn_xell_version))sym("xellGetVersion");
    s.fn_xell_create = (decltype(s.fn_xell_create))sym("xellD3D12CreateContext");
    s.fn_xell_destroy = (decltype(s.fn_xell_destroy))sym("xellDestroyContext");
    s.fn_xell_set_mode = (decltype(s.fn_xell_set_mode))sym("xellSetSleepMode");
    s.fn_xell_get_mode = (decltype(s.fn_xell_get_mode))sym("xellGetSleepMode");
    s.fn_xell_sleep = (decltype(s.fn_xell_sleep))sym("xellSleep");
    s.fn_xell_marker = (decltype(s.fn_xell_marker))sym("xellAddMarkerData");
    s.fn_xell_log = (decltype(s.fn_xell_log))sym("xellSetLoggingCallback");
    s.fn_xell_reports = (decltype(s.fn_xell_reports))sym("xellGetFramesReports");

    if (!s.fn_xell_version || !s.fn_xell_create || !s.fn_xell_destroy || !s.fn_xell_set_mode ||
        !s.fn_xell_sleep || !s.fn_xell_marker) {
        rt_log("xell: libxell.dll missing required entry points");
        return false;
    }

    xell_version_t v{};
    xell_result_t vr = s.fn_xell_version(&v);
    if (vr == XELL_RESULT_SUCCESS) {
        std::snprintf(s.xell_ver, sizeof s.xell_ver, "%u.%u.%u", v.major, v.minor, v.patch);
        rt_log("xell: xellGetVersion -> %d (%s), Intel XeLL v%s (reserved=%u)",
               (int)vr, xell_err_str(vr), s.xell_ver, (unsigned)v.reserved);
    } else {
        rt_log("xell: xellGetVersion -> %d (%s)", (int)vr, xell_err_str(vr));
    }
    s.xell_dll_ok = true;
    return true;
}

bool ensure_xell_ctx_locked(XefgState &s, const VkCtx *c) {
    if (s.xell_ctx) return true;
    if (s.xell_ctx_tried) return false;
    s.xell_ctx_tried = true;

    if (!load_xell_dll_locked(s) || !ensure_d3d12_locked(s, c)) {
        s.xell_failed = true;
        return false;
    }

    xell_context_handle_t ctx = nullptr;
    xell_result_t r = s.fn_xell_create(s.dev, &ctx);
    rt_log("xell: xellD3D12CreateContext -> %d (%s) on '%s'", (int)r, xell_err_str(r), s.adapter_name);
    if (r != XELL_RESULT_SUCCESS || !ctx) {
        s.xell_failed = true;
        return false;
    }
    if (s.fn_xell_log) s.fn_xell_log(ctx, XELL_LOGGING_LEVEL_WARNING, &on_xell_log);

    std::unique_lock<std::shared_mutex> xlk(s.xell_mu);
    s.xell_ctx = ctx;
    return true;
}

bool load_xefg_dll_locked(XefgState &s) {
    if (s.xefg_dll_tried) return s.xefg_dll_ok;
    s.xefg_dll_tried = true;
    s.h_xefg = load_sdk_dll(L"libxess_fg.dll", "xefg");
    if (!s.h_xefg) return false;

    auto sym = [&](const char *n) { return reinterpret_cast<void *>(GetProcAddress(s.h_xefg, n)); };
    s.fn_fg_version = (decltype(s.fn_fg_version))sym("xefgSwapChainGetVersion");
    s.fn_fg_create = (decltype(s.fn_fg_create))sym("xefgSwapChainD3D12CreateContext");
    s.fn_fg_props = (decltype(s.fn_fg_props))sym("xefgSwapChainGetProperties");
    s.fn_fg_set_xell = (decltype(s.fn_fg_set_xell))sym("xefgSwapChainSetLatencyReduction");
    s.fn_fg_init_desc = (decltype(s.fn_fg_init_desc))sym("xefgSwapChainD3D12InitFromSwapChainDesc");
    s.fn_fg_get_sc = (decltype(s.fn_fg_get_sc))sym("xefgSwapChainD3D12GetSwapChainPtr");
    s.fn_fg_set_enabled = (decltype(s.fn_fg_set_enabled))sym("xefgSwapChainSetEnabled");
    s.fn_fg_set_num_interp = (decltype(s.fn_fg_set_num_interp))sym("xefgSwapChainSetNumInterpolatedFrames");
    s.fn_fg_set_ui_state = (decltype(s.fn_fg_set_ui_state))sym("xefgSwapChainSetUiCompositionState");
    s.fn_fg_tag_res = (decltype(s.fn_fg_tag_res))sym("xefgSwapChainD3D12TagFrameResource");
    s.fn_fg_tag_const = (decltype(s.fn_fg_tag_const))sym("xefgSwapChainTagFrameConstants");
    s.fn_fg_set_pid = (decltype(s.fn_fg_set_pid))sym("xefgSwapChainSetPresentId");
    s.fn_fg_last_status = (decltype(s.fn_fg_last_status))sym("xefgSwapChainGetLastPresentStatus");
    s.fn_fg_log = (decltype(s.fn_fg_log))sym("xefgSwapChainSetLoggingCallback");
    s.fn_fg_destroy = (decltype(s.fn_fg_destroy))sym("xefgSwapChainDestroy");

    if (!s.fn_fg_version || !s.fn_fg_create || !s.fn_fg_props || !s.fn_fg_set_xell || !s.fn_fg_init_desc ||
        !s.fn_fg_get_sc || !s.fn_fg_set_enabled || !s.fn_fg_tag_res || !s.fn_fg_tag_const || !s.fn_fg_set_pid ||
        !s.fn_fg_last_status || !s.fn_fg_destroy) {
        rt_log("xefg: libxess_fg.dll missing required entry points");
        return false;
    }

    xefg_swapchain_version_t v{};
    xefg_swapchain_result_t vr = s.fn_fg_version(&v);
    if (vr == XEFG_SWAPCHAIN_RESULT_SUCCESS) {
        std::snprintf(s.xefg_ver, sizeof s.xefg_ver, "%u.%u.%u", v.major, v.minor, v.patch);
        rt_log("xefg: xefgSwapChainGetVersion -> %d (%s), Intel XeSS-FG v%s (reserved=%u)",
               (int)vr, xefg_err_str(vr), s.xefg_ver, (unsigned)v.reserved);
    } else {
        rt_log("xefg: xefgSwapChainGetVersion -> %d (%s)", (int)vr, xefg_err_str(vr));
    }
    s.xefg_dll_ok = true;
    return true;
}

bool d3d_wait_value_locked(XefgState& s, uint64_t value) {
    if (!value) return true;
    if (!s.d3d_to_vk_fence || !s.dev) return false;
    const auto completed = [&] {
        const auto count = s.d3d_to_vk_fence->GetCompletedValue();
        return count != UINT64_MAX && count >= value;
    };
    if (completed()) return true;
    if (FAILED(s.dev->GetDeviceRemovedReason()) || !s.d3d_fence_event ||
        FAILED(s.d3d_to_vk_fence->SetEventOnCompletion(value, s.d3d_fence_event))) return false;
    return WaitForSingleObject(s.d3d_fence_event, 2000) == WAIT_OBJECT_0 && completed();
}

bool d3d_wait_idle_locked(XefgState& s) {
    if (!s.queue || !s.d3d_to_vk_fence) return true;
    const uint64_t val = ++s.d3d_to_vk_seq;
    return SUCCEEDED(s.queue->Signal(s.d3d_to_vk_fence, val)) && d3d_wait_value_locked(s, val);
}

void free_shared_tex(const VkCtx *c, SharedTex &t) {
    if (c && c->device) {
        if (t.vk_view) c->vkDestroyImageView(c->device, t.vk_view, nullptr);
        if (t.vk_img) c->vkDestroyImage(c->device, t.vk_img, nullptr);
        if (t.vk_mem) c->vkFreeMemory(c->device, t.vk_mem, nullptr);
    }
    if (t.d3d) t.d3d->Release();
    t = {};
}

uint32_t find_mem_type(const VkCtx *c, uint32_t bits) {
    for (uint32_t i = 0; i < c->mem_props.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (c->mem_props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            return i;
    }
    for (uint32_t i = 0; i < c->mem_props.memoryTypeCount; i++) {
        if (bits & (1u << i)) return i;
    }
    return UINT32_MAX;
}

bool create_shared_tex_locked(XefgState &s, const VkCtx *c, uint32_t w, uint32_t h,
                              DXGI_FORMAT dxgi_fmt, D3D12_RESOURCE_FLAGS d3d_flags,
                              VkFormat vk_fmt, VkImageUsageFlags vk_usage, SharedTex &out) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Alignment = 0;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = dxgi_fmt;
    rd.SampleDesc.Count = 1;
    rd.SampleDesc.Quality = 0;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    rd.Flags = d3d_flags | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;

    HRESULT hr = s.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &rd, D3D12_RESOURCE_STATE_COMMON,
                                                nullptr, kIID_ID3D12Resource, reinterpret_cast<void **>(&out.d3d));
    if (FAILED(hr) || !out.d3d) {
        rt_log("xefg: CreateCommittedResource(%ux%u dxgi=%d flags=%#x) failed (hr=0x%08lx)",
               w, h, (int)dxgi_fmt, (unsigned)rd.Flags, (unsigned long)hr);
        return false;
    }

    HANDLE nt_handle = nullptr;
    hr = s.dev->CreateSharedHandle(out.d3d, nullptr, GENERIC_ALL, nullptr, &nt_handle);
    if (FAILED(hr) || !nt_handle) {
        rt_log("xefg: CreateSharedHandle(resource) failed (hr=0x%08lx)", (unsigned long)hr);
        free_shared_tex(c, out);
        return false;
    }

    VkExternalMemoryImageCreateInfo emi{};
    emi.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.pNext = &emi;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = vk_fmt;
    ici.extent = {w, h, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = vk_usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkResult vr = c->vkCreateImage(c->device, &ici, nullptr, &out.vk_img);
    if (vr != VK_SUCCESS) {
        rt_log("xefg: c->vkCreateImage(shared fmt=%d) failed (%d)", (int)vk_fmt, (int)vr);
        CloseHandle(nt_handle);
        free_shared_tex(c, out);
        return false;
    }

    VkMemoryRequirements req{};
    c->vkGetImageMemoryRequirements(c->device, out.vk_img, &req);

    VkMemoryWin32HandlePropertiesKHR hprops{};
    hprops.sType = VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR;
    vr = c->vkGetMemoryWin32HandlePropertiesKHR(c->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, nt_handle, &hprops);
    if (vr != VK_SUCCESS) {
        rt_log("xefg: c->vkGetMemoryWin32HandlePropertiesKHR(D3D12_RESOURCE) failed (%d)", (int)vr);
        CloseHandle(nt_handle);
        free_shared_tex(c, out);
        return false;
    }

    uint32_t mtype = find_mem_type(c, req.memoryTypeBits & hprops.memoryTypeBits);
    if (mtype == UINT32_MAX) mtype = find_mem_type(c, hprops.memoryTypeBits);
    if (mtype == UINT32_MAX) {
        rt_log("xefg: no compatible memory type for shared texture (req=%#x handle=%#x)",
               req.memoryTypeBits, hprops.memoryTypeBits);
        CloseHandle(nt_handle);
        free_shared_tex(c, out);
        return false;
    }

    VkMemoryDedicatedAllocateInfo dai{};
    dai.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dai.image = out.vk_img;

    VkImportMemoryWin32HandleInfoKHR imi{};
    imi.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    imi.pNext = &dai;
    imi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    imi.handle = nt_handle;

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.pNext = &imi;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = mtype;

    vr = c->vkAllocateMemory(c->device, &mai, nullptr, &out.vk_mem);
    CloseHandle(nt_handle);
    if (vr != VK_SUCCESS) {
        rt_log("xefg: c->vkAllocateMemory(import D3D12_RESOURCE) failed (%d)", (int)vr);
        free_shared_tex(c, out);
        return false;
    }

    vr = c->vkBindImageMemory(c->device, out.vk_img, out.vk_mem, 0);
    if (vr != VK_SUCCESS) {
        rt_log("xefg: c->vkBindImageMemory(shared) failed (%d)", (int)vr);
        free_shared_tex(c, out);
        return false;
    }

    VkImageViewCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = out.vk_img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = vk_fmt;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vr = c->vkCreateImageView(c->device, &vi, nullptr, &out.vk_view);
    if (vr != VK_SUCCESS) {
        rt_log("xefg: c->vkCreateImageView(shared) failed (%d)", (int)vr);
        free_shared_tex(c, out);
        return false;
    }
    out.released = 0;
    return true;
}

void destroy_swapchain_locked(XefgState &s, const VkCtx *c) {
    s.active.store(0, std::memory_order_release);
    s.active_mult.store(1, std::memory_order_release);

    if (c && c->device) {
        std::scoped_lock lock{c->scheduler->submit_mutex};
        const VkResult result = c->host->GetLogical().WaitIdle();
        if (result == VK_ERROR_DEVICE_LOST) c->host->ReportLoss();
    }
    if (s.quarantined) return;
    if (!d3d_wait_idle_locked(s) && (!s.dev || SUCCEEDED(s.dev->GetDeviceRemovedReason()))) {
        // The Vulkan queue is drained. D3D may still own these allocations. Retain its
        // references and modules for process lifetime on this exceptional path.
        s.quarantined = true;
        s.xefg_perm_fail.store(1, std::memory_order_release);
        LOG_ERROR(Render_Vulkan, "XeFG fence did not complete. Quarantining the D3D context");
        if (c && c->device) {
            for (u32 i = 0; i < kSlots; ++i) {
                for (auto* tex : {&s.color[i], &s.mv[i], &s.depth[i]}) {
                    tex->d3d = nullptr; // Preserve its outstanding COM reference.
                    free_shared_tex(c, *tex);
                }
            }
            if (s.vk_to_d3d_sem) c->vkDestroySemaphore(c->device, s.vk_to_d3d_sem, nullptr);
            if (s.d3d_to_vk_sem) c->vkDestroySemaphore(c->device, s.d3d_to_vk_sem, nullptr);
        }
        return;
    }

    if (s.sc3) {
        s.sc3->Release();
        s.sc3 = nullptr;
    }
    if (s.xefg_ctx && s.fn_fg_destroy) {
        s.fn_fg_destroy(s.xefg_ctx);
        s.xefg_ctx = nullptr;
    }

    for (uint32_t i = 0; i < kSlots; i++) {
        free_shared_tex(c, s.color[i]);
        free_shared_tex(c, s.mv[i]);
        free_shared_tex(c, s.depth[i]);
        s.depth_cleared[i] = 0;
        s.mv_scale_x[i] = 1.0f;
        s.mv_scale_y[i] = 1.0f;
        if (s.cmd_list[i]) { s.cmd_list[i]->Release(); s.cmd_list[i] = nullptr; }
        if (s.cmd_alloc[i]) { s.cmd_alloc[i]->Release(); s.cmd_alloc[i] = nullptr; }
        s.slot_d3d_done[i] = 0;
    }

    if (c && c->device) {
        if (s.vk_to_d3d_sem) { c->vkDestroySemaphore(c->device, s.vk_to_d3d_sem, nullptr); s.vk_to_d3d_sem = VK_NULL_HANDLE; }
        if (s.d3d_to_vk_sem) { c->vkDestroySemaphore(c->device, s.d3d_to_vk_sem, nullptr); s.d3d_to_vk_sem = VK_NULL_HANDLE; }
    }
    if (s.vk_to_d3d_fence) { s.vk_to_d3d_fence->Release(); s.vk_to_d3d_fence = nullptr; }
    if (s.d3d_to_vk_fence) { s.d3d_to_vk_fence->Release(); s.d3d_to_vk_fence = nullptr; }
    if (s.d3d_fence_event) { CloseHandle(s.d3d_fence_event); s.d3d_fence_event = nullptr; }
    s.vk_to_d3d_seq = 0;
    s.d3d_to_vk_seq = 0;
    s.next_slot = 0;
    s.width = s.height = 0;
    s.hwnd = nullptr;
}

bool create_one_shared_fence_locked(XefgState &s, const VkCtx *c, ID3D12Fence **out_fence, VkSemaphore *out_sem) {
    HRESULT hr = s.dev->CreateFence(0, D3D12_FENCE_FLAG_SHARED, kIID_ID3D12Fence,
                                    reinterpret_cast<void **>(out_fence));
    if (FAILED(hr) || !*out_fence) {
        rt_log("xefg: CreateFence(SHARED) failed (hr=0x%08lx)", (unsigned long)hr);
        return false;
    }
    HANDLE fh = nullptr;
    hr = s.dev->CreateSharedHandle(*out_fence, nullptr, GENERIC_ALL, nullptr, &fh);
    if (FAILED(hr) || !fh) {
        rt_log("xefg: CreateSharedHandle(fence) failed (hr=0x%08lx)", (unsigned long)hr);
        return false;
    }

    VkSemaphoreTypeCreateInfo st{};
    st.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    st.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    st.initialValue = 0;

    VkSemaphoreCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    si.pNext = &st;

    VkResult vr = c->vkCreateSemaphore(c->device, &si, nullptr, out_sem);
    if (vr != VK_SUCCESS) {
        rt_log("xefg: c->vkCreateSemaphore(timeline) failed (%d)", (int)vr);
        CloseHandle(fh);
        return false;
    }

    VkImportSemaphoreWin32HandleInfoKHR ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR;
    ii.semaphore = *out_sem;
    ii.flags = 0;
    ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
    ii.handle = fh;
    vr = c->vkImportSemaphoreWin32HandleKHR(c->device, &ii);
    CloseHandle(fh);
    if (vr != VK_SUCCESS) {
        rt_log("xefg: c->vkImportSemaphoreWin32HandleKHR(D3D12_FENCE) failed (%d)", (int)vr);
        return false;
    }
    return true;
}

bool create_shared_fences_locked(XefgState &s, const VkCtx *c) {
    s.vk_to_d3d_seq = 0;
    s.d3d_to_vk_seq = 0;
    return create_one_shared_fence_locked(s, c, &s.vk_to_d3d_fence, &s.vk_to_d3d_sem) &&
           create_one_shared_fence_locked(s, c, &s.d3d_to_vk_fence, &s.d3d_to_vk_sem);
}
void vk_xell_sleep(const VkCtx* c, uint32_t frame_id) {
    XefgState &s = c->state;
    if (!s.xell_active.load(std::memory_order_acquire) || !frame_id) return;
    if (frame_id <= s.xell_slept_fid.load(std::memory_order_acquire)) return;
    std::shared_lock<std::shared_mutex> xlk(s.xell_mu);
    if (!s.xell_ctx || !s.fn_xell_sleep) return;

    xell_result_t r = s.fn_xell_sleep(s.xell_ctx, frame_id);
    s.xell_slept_fid.store(frame_id, std::memory_order_release);
    uint64_t n = s.xell_sleep_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (r == XELL_RESULT_SUCCESS) {
        uint64_t ok = s.xell_sleep_ok.fetch_add(1, std::memory_order_relaxed) + 1;
        if (ok == 1 || (ok % 300) == 0) {
            rt_log("xell: xellSleep active (frame_id=%u, calls=%llu, ok=%llu, err=%llu, markers=%llu)",
                   frame_id, (unsigned long long)n, (unsigned long long)ok,
                   (unsigned long long)s.xell_sleep_err.load(std::memory_order_relaxed),
                   (unsigned long long)s.xell_marker_calls.load(std::memory_order_relaxed));
        }
    } else {
        uint64_t err = s.xell_sleep_err.fetch_add(1, std::memory_order_relaxed) + 1;
        if (err <= 4)
            rt_log("xell: xellSleep(frame_id=%u) -> %d (%s)", frame_id, (int)r, xell_err_str(r));
    }
}

void vk_xell_marker(const VkCtx* c, uint32_t frame_id, int marker_type) {
    XefgState &s = c->state;
    if (!s.xell_active.load(std::memory_order_acquire) || !frame_id) return;
    if (marker_type < 0 || marker_type >= (int)XELL_MARKER_COUNT) return;
    uint32_t slept = s.xell_slept_fid.load(std::memory_order_acquire);
    if (!slept || frame_id > slept) return;
    std::shared_lock<std::shared_mutex> xlk(s.xell_mu);
    if (!s.xell_ctx || !s.fn_xell_marker) return;
    s.fn_xell_marker(s.xell_ctx, frame_id, (xell_latency_marker_type_t)marker_type);
    s.xell_marker_calls.fetch_add(1, std::memory_order_relaxed);
}
int vk_xefg_ensure(const VkCtx *c, void *hwnd_ptr, uint32_t w, uint32_t h, int mult, int vsync_fifo) {
    (void)vsync_fifo;
    if (!c || !c->device || !hwnd_ptr || !w || !h) return 0;
    XefgState &s = c->state;
    if (s.xefg_perm_fail.load(std::memory_order_acquire)) return 0;
    if (!c->has_ext_mem_win32 || !c->has_ext_sem_win32) {
        if (!s.xefg_perm_fail.exchange(1, std::memory_order_acq_rel)) {
            rt_log("xefg: disabled (missing VK_KHR_external_memory_win32=%d / VK_KHR_external_semaphore_win32=%d); "
                   "falling back to standard Vulkan swapchain",
                   c->has_ext_mem_win32, c->has_ext_sem_win32);
        }
        return 0;
    }

    HWND hwnd = reinterpret_cast<HWND>(hwnd_ptr);
    std::lock_guard<std::mutex> lk(s.mu);

    if (s.sc3 && s.xefg_ctx && s.hwnd == hwnd && s.width == w && s.height == h) {
        uint32_t want_interp = (mult > 1) ? (uint32_t)(mult - 1) : 1u;
        if (s.max_interp && want_interp > s.max_interp) want_interp = s.max_interp;
        if (want_interp != s.cur_interp && s.fn_fg_set_num_interp) {
            xefg_swapchain_result_t sr = s.fn_fg_set_num_interp(s.xefg_ctx, want_interp);
            rt_log("xefg: xefgSwapChainSetNumInterpolatedFrames(%u) -> %d (%s)",
                   want_interp, (int)sr, xefg_err_str(sr));
            if (sr == XEFG_SWAPCHAIN_RESULT_SUCCESS) {
                s.cur_interp = want_interp;
                s.active_mult.store((int)(want_interp + 1), std::memory_order_release);
            }
        }
        return 1;
    }

    destroy_swapchain_locked(s, c);
    if (s.quarantined) return 0;

    if (!load_xefg_dll_locked(s) || !ensure_d3d12_locked(s, c)) {
        s.xefg_perm_fail.store(1, std::memory_order_release);
        rt_log("xefg: falling back cleanly to standard Vulkan swapchain");
        return 0;
    }
    if (!ensure_xell_ctx_locked(s, c)) {
        s.xefg_perm_fail.store(1, std::memory_order_release);
        rt_log("xefg: XeLL context unavailable (required for XeSS-FG); falling back to standard Vulkan swapchain");
        return 0;
    }
    if (s.xell_mode_en != 1) {
        xell_sleep_params_t sp{};
        sp.minimumIntervalUs = s.xell_mode_us;
        sp.bLowLatencyMode = 1u;
        sp.bLowLatencyBoost = 0u;
        xell_result_t xr = s.fn_xell_set_mode(s.xell_ctx, &sp);
        rt_log("xell: auto-engaged for XeSS-FG (minInterval=%u us, xellSetSleepMode=%d %s)",
               (unsigned)s.xell_mode_us, (int)xr, xell_err_str(xr));
        if (xr == XELL_RESULT_SUCCESS) {
            s.xell_mode_en = 1;
            s.xell_active.store(1, std::memory_order_release);
        }
    }

    xefg_swapchain_result_t r = s.fn_fg_create(s.dev, &s.xefg_ctx);
    rt_log("xefg: xefgSwapChainD3D12CreateContext -> %d (%s) on '%s'", (int)r, xefg_err_str(r), s.adapter_name);
    if (r != XEFG_SWAPCHAIN_RESULT_SUCCESS || !s.xefg_ctx) {
        s.xefg_ctx = nullptr;
        s.xefg_perm_fail.store(1, std::memory_order_release);
        rt_log("xefg: unsupported on this GPU/driver (code=%d %s); falling back to standard Vulkan swapchain",
               (int)r, xefg_err_str(r));
        return 0;
    }
    if (s.fn_fg_log) s.fn_fg_log(s.xefg_ctx, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING, &on_xefg_log, nullptr);

    xefg_swapchain_properties_t props{};
    xefg_swapchain_result_t pr = s.fn_fg_props(s.xefg_ctx, &props);
    s.max_interp = (pr == XEFG_SWAPCHAIN_RESULT_SUCCESS && props.maxSupportedInterpolations >= 1)
                       ? props.maxSupportedInterpolations
                       : 1u;
    rt_log("xefg: xefgSwapChainGetProperties -> %d (%s), maxSupportedInterpolations=%u (up to %ux)",
           (int)pr, xefg_err_str(pr), s.max_interp, s.max_interp + 1);

    r = s.fn_fg_set_xell(s.xefg_ctx, s.xell_ctx);
    rt_log("xefg: xefgSwapChainSetLatencyReduction -> %d (%s)", (int)r, xefg_err_str(r));
    if (r != XEFG_SWAPCHAIN_RESULT_SUCCESS) {
        destroy_swapchain_locked(s, c);
        s.xefg_perm_fail.store(1, std::memory_order_release);
        rt_log("xefg: latency reduction binding failed (code=%d %s); falling back to standard Vulkan swapchain",
               (int)r, xefg_err_str(r));
        return 0;
    }

    s.factory2->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    DXGI_SWAP_CHAIN_DESC1 sc_desc{};
    sc_desc.Width = w;
    sc_desc.Height = h;
    sc_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sc_desc.Stereo = FALSE;
    sc_desc.SampleDesc.Count = 1;
    sc_desc.SampleDesc.Quality = 0;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.BufferCount = 3;
    sc_desc.Scaling = DXGI_SCALING_STRETCH;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc_desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sc_desc.Flags = s.allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;

    xefg_swapchain_d3d12_init_params_t ip{};
    ip.pApplicationSwapChain = nullptr;
    ip.initFlags = 0; // Temporal::Snapshot has non-inverted depth.
    ip.maxInterpolatedFrames = s.max_interp;
    ip.creationNodeMask = 1;
    ip.visibleNodeMask = 1;
    ip.uiMode = XEFG_SWAPCHAIN_UI_MODE_NONE;

    r = s.fn_fg_init_desc(s.xefg_ctx, hwnd, &sc_desc, nullptr, s.queue, s.factory2, &ip);
    rt_log("xefg: xefgSwapChainD3D12InitFromSwapChainDesc(%ux%u, maxInterp=%u) -> %d (%s)",
           w, h, ip.maxInterpolatedFrames, (int)r, xefg_err_str(r));
    if (r != XEFG_SWAPCHAIN_RESULT_SUCCESS && r != XEFG_SWAPCHAIN_RESULT_WARNING_OLD_DRIVER) {
        destroy_swapchain_locked(s, c);
        if (r == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DEVICE ||
            r == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DRIVER ||
            r == XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED ||
            r == XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED) {
            s.xefg_perm_fail.store(1, std::memory_order_release);
        }
        rt_log("xefg: swapchain init failed (code=%d %s); falling back cleanly to standard Vulkan swapchain",
               (int)r, xefg_err_str(r));
        return 0;
    }

    r = s.fn_fg_get_sc(s.xefg_ctx, kIID_IDXGISwapChain3, reinterpret_cast<void **>(&s.sc3));
    if (r != XEFG_SWAPCHAIN_RESULT_SUCCESS || !s.sc3) {
        rt_log("xefg: xefgSwapChainD3D12GetSwapChainPtr -> %d (%s)", (int)r, xefg_err_str(r));
        destroy_swapchain_locked(s, c);
        s.xefg_perm_fail.store(1, std::memory_order_release);
        return 0;
    }

    if (s.fn_fg_set_ui_state)
        s.fn_fg_set_ui_state(s.xefg_ctx, XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_DISABLED);

    uint32_t want_interp = (mult > 1) ? (uint32_t)(mult - 1) : 1u;
    if (want_interp > s.max_interp) {
        rt_log("xefg: requested %dx clamped to maxSupportedInterpolations=%u (%ux)",
               mult, s.max_interp, s.max_interp + 1);
        want_interp = s.max_interp;
    }
    if (s.fn_fg_set_num_interp) {
        xefg_swapchain_result_t nr = s.fn_fg_set_num_interp(s.xefg_ctx, want_interp);
        rt_log("xefg: xefgSwapChainSetNumInterpolatedFrames(%u) -> %d (%s)",
               want_interp, (int)nr, xefg_err_str(nr));
    }
    xefg_swapchain_result_t er = s.fn_fg_set_enabled(s.xefg_ctx, 1u);
    rt_log("xefg: xefgSwapChainSetEnabled(1) -> %d (%s)", (int)er, xefg_err_str(er));

    if (er != XEFG_SWAPCHAIN_RESULT_SUCCESS || !create_shared_fences_locked(s, c)) {
        destroy_swapchain_locked(s, c);
        s.xefg_perm_fail.store(1, std::memory_order_release);
        return 0;
    }

    for (uint32_t i = 0; i < kSlots; i++) {
        HRESULT hr = s.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, kIID_ID3D12CommandAllocator,
                                                   reinterpret_cast<void **>(&s.cmd_alloc[i]));
        if (FAILED(hr) || !s.cmd_alloc[i]) {
            destroy_swapchain_locked(s, c);
            return 0;
        }
        hr = s.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.cmd_alloc[i], nullptr,
                                      kIID_ID3D12GraphicsCommandList, reinterpret_cast<void **>(&s.cmd_list[i]));
        if (FAILED(hr) || !s.cmd_list[i]) {
            destroy_swapchain_locked(s, c);
            return 0;
        }
        s.cmd_list[i]->Close();

        if (!create_shared_tex_locked(
                s, c, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                VK_FORMAT_B8G8R8A8_UNORM,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                s.color[i]) ||
            !create_shared_tex_locked(
                s, c, w, h, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                VK_FORMAT_R16G16_SFLOAT,
                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                s.mv[i]) ||
            !create_shared_tex_locked(
                s, c, w, h, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                VK_FORMAT_R32_SFLOAT,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
                s.depth[i])) {
            destroy_swapchain_locked(s, c);
            s.xefg_perm_fail.store(1, std::memory_order_release);
            return 0;
        }
        s.depth_cleared[i] = 0;
        s.mv_scale_x[i] = 1.0f;
        s.mv_scale_y[i] = 1.0f;
        s.slot_d3d_done[i] = 0;
    }

    s.hwnd = hwnd;
    s.width = w;
    s.height = h;
    s.cur_interp = want_interp;
    s.last_pid = 0;
    s.active_mult.store((int)(want_interp + 1), std::memory_order_release);
    s.active.store(1, std::memory_order_release);

    rt_log("xefg: Intel XeSS-FG v%s Vulkan->DX12 bridge ACTIVE (%ux%u, %ux = %u interp / max %u, tearing=%d)",
           s.xefg_ver, w, h, want_interp + 1, want_interp, s.max_interp, s.allow_tearing ? 1 : 0);
    return 1;
}
int vk_xefg_begin_frame(const VkCtx *c, uint32_t *out_slot, VkImage *out_img, VkImageView *out_view,
                        VkSemaphore *out_wait_sem, uint64_t *out_wait_val,
                        VkSemaphore *out_sig_sem, uint64_t *out_sig_val, int *out_was_released) {
    (void)c;
    XefgState &s = c->state;
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.active.load(std::memory_order_acquire) || !s.vk_to_d3d_sem || !s.d3d_to_vk_sem) return 0;

    uint32_t slot = s.next_slot % kSlots;
    // Never enqueue an external Vulkan wait that can strand the entire queue.
    if (!d3d_wait_value_locked(s, s.slot_d3d_done[slot])) return 0;
    s.next_slot++;
    uint64_t sig_val = ++s.vk_to_d3d_seq;

    if (out_slot) *out_slot = slot;
    if (out_img) *out_img = s.color[slot].vk_img;
    if (out_view) *out_view = s.color[slot].vk_view;
    if (out_wait_sem) *out_wait_sem = s.d3d_to_vk_sem;
    if (out_wait_val) *out_wait_val = s.slot_d3d_done[slot];
    if (out_sig_sem) *out_sig_sem = s.vk_to_d3d_sem;
    if (out_sig_val) *out_sig_val = sig_val;
    if (out_was_released) *out_was_released = s.color[slot].released;
    return 1;
}
int vk_xefg_present(const VkCtx *c, uint32_t slot, uint64_t vk_sig_val, uint32_t frame_id,
                    float dt_ms, int reset, int vsync_fifo) {
    (void)c;
    XefgState &s = c->state;
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.active.load(std::memory_order_acquire) || !s.sc3 || !s.xefg_ctx || slot >= kSlots) return 0;


    UINT bb_idx = s.sc3->GetCurrentBackBufferIndex();
    ID3D12Resource *bb = nullptr;
    HRESULT hr = s.sc3->GetBuffer(bb_idx, kIID_ID3D12Resource, reinterpret_cast<void **>(&bb));
    if (FAILED(hr) || !bb) {
        rt_log("xefg: IDXGISwapChain3::GetBuffer(%u) failed (hr=0x%08lx)", bb_idx, (unsigned long)hr);
        return 0;
    }

    ID3D12CommandAllocator *ca = s.cmd_alloc[slot];
    ID3D12GraphicsCommandList *cl = s.cmd_list[slot];
    if (FAILED(ca->Reset()) || FAILED(cl->Reset(ca, nullptr))) { bb->Release(); return 0; }

    D3D12_RESOURCE_BARRIER pre[2] = {};
    pre[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    pre[0].Transition.pResource = bb;
    pre[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    pre[0].Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    pre[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    pre[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    pre[1].Transition.pResource = s.color[slot].d3d;
    pre[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    pre[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
    pre[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    cl->ResourceBarrier(2, pre);

    cl->CopyResource(bb, s.color[slot].d3d);

    D3D12_RESOURCE_BARRIER post[2] = {};
    post[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    post[0].Transition.pResource = bb;
    post[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    post[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    post[0].Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    post[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    post[1].Transition.pResource = s.color[slot].d3d;
    post[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    post[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    post[1].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    cl->ResourceBarrier(2, post);
    if (FAILED(cl->Close()) || FAILED(s.queue->Wait(s.vk_to_d3d_fence, vk_sig_val))) {
        bb->Release();
        return 0;
    }
    ID3D12CommandList *lists[1] = {cl};
    s.queue->ExecuteCommandLists(1, lists);

    uint32_t pid = frame_id ? frame_id : (uint32_t)(s.presents + 1);
    if (pid <= s.last_pid) pid = s.last_pid + 1;
    s.last_pid = pid;

    xefg_swapchain_d3d12_resource_data_t rd_depth{};
    rd_depth.type = XEFG_SWAPCHAIN_RES_DEPTH;
    rd_depth.validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;
    rd_depth.resourceBase = {0, 0};
    rd_depth.resourceSize = {s.width, s.height};
    rd_depth.pResource = s.depth[slot].d3d;
    rd_depth.incomingState = D3D12_RESOURCE_STATE_COMMON;

    xefg_swapchain_d3d12_resource_data_t rd_mv{};
    rd_mv.type = XEFG_SWAPCHAIN_RES_MOTION_VECTOR;
    rd_mv.validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;
    rd_mv.resourceBase = {0, 0};
    rd_mv.resourceSize = {s.width, s.height};
    rd_mv.pResource = s.mv[slot].d3d;
    rd_mv.incomingState = D3D12_RESOURCE_STATE_COMMON;

    xefg_swapchain_result_t tr_d = s.fn_fg_tag_res(s.xefg_ctx, nullptr, pid, &rd_depth);
    xefg_swapchain_result_t tr_m = s.fn_fg_tag_res(s.xefg_ctx, nullptr, pid, &rd_mv);

    xefg_swapchain_frame_constant_data_t fc{};
    fc.viewMatrix[0] = fc.viewMatrix[5] = fc.viewMatrix[10] = fc.viewMatrix[15] = 1.0f;
    fc.projectionMatrix[0] = fc.projectionMatrix[5] = fc.projectionMatrix[10] = fc.projectionMatrix[15] = 1.0f;
    fc.jitterOffsetX = s.jitter[0];
    fc.jitterOffsetY = s.jitter[1];
    fc.motionVectorScaleX = s.mv_scale_x[slot] > 0.0f ? s.mv_scale_x[slot] : 1.0f;
    fc.motionVectorScaleY = s.mv_scale_y[slot] > 0.0f ? s.mv_scale_y[slot] : 1.0f;
    fc.resetHistory = reset ? 1u : 0u;
    fc.frameRenderTime = (dt_ms >= 0.5f && dt_ms <= 250.0f) ? dt_ms : 16.67f;
    xefg_swapchain_result_t tr_c = s.fn_fg_tag_const(s.xefg_ctx, pid, &fc);
    xefg_swapchain_result_t tr_p = s.fn_fg_set_pid(s.xefg_ctx, pid);

    if (s.presents < 3 && (tr_d != XEFG_SWAPCHAIN_RESULT_SUCCESS || tr_m != XEFG_SWAPCHAIN_RESULT_SUCCESS ||
                           tr_c != XEFG_SWAPCHAIN_RESULT_SUCCESS || tr_p != XEFG_SWAPCHAIN_RESULT_SUCCESS)) {
        rt_log("xefg: tag rc (depth=%d %s, mv=%d %s, const=%d %s, pid=%d %s)",
               (int)tr_d, xefg_err_str(tr_d), (int)tr_m, xefg_err_str(tr_m),
               (int)tr_c, xefg_err_str(tr_c), (int)tr_p, xefg_err_str(tr_p));
    }

    vk_xell_marker(c, pid, XELL_PRESENT_START);
    UINT sync_interval = vsync_fifo ? 1u : 0u;
    UINT pflags = (!vsync_fifo && s.allow_tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    hr = s.sc3->Present(sync_interval, pflags);
    vk_xell_marker(c, pid, XELL_PRESENT_END);

    xefg_swapchain_present_status_t st{};
    xefg_swapchain_result_t sr = s.fn_fg_last_status(s.xefg_ctx, &st);
    s.presents++;
    if (sr == XEFG_SWAPCHAIN_RESULT_SUCCESS) {
        if (st.framesPresented > 1)
            s.gen_frames.fetch_add(st.framesPresented - 1, std::memory_order_relaxed);
        if (s.presents <= 5 || (s.presents % 300) == 0) {
            rt_log("xefg: present #%llu (pid=%u, hr=0x%08lx): framesPresented=%u, frameGenResult=%d (%s), enabled=%u, totalGen=%llu",
                   (unsigned long long)s.presents, pid, (unsigned long)hr,
                   st.framesPresented, (int)st.frameGenResult, xefg_err_str(st.frameGenResult),
                   st.isFrameGenEnabled, (unsigned long long)s.gen_frames.load(std::memory_order_relaxed));
        }
    } else if (s.presents <= 5) {
        rt_log("xefg: xefgSwapChainGetLastPresentStatus -> %d (%s), Present hr=0x%08lx",
               (int)sr, xefg_err_str(sr), (unsigned long)hr);
    }

    uint64_t done_val = ++s.d3d_to_vk_seq;
    if (FAILED(s.queue->Signal(s.d3d_to_vk_fence, done_val))) { bb->Release(); return 0; }
    s.slot_d3d_done[slot] = done_val;

    bb->Release();
    return SUCCEEDED(hr) && tr_d == XEFG_SWAPCHAIN_RESULT_SUCCESS &&
           tr_m == XEFG_SWAPCHAIN_RESULT_SUCCESS && tr_c == XEFG_SWAPCHAIN_RESULT_SUCCESS &&
           tr_p == XEFG_SWAPCHAIN_RESULT_SUCCESS && sr == XEFG_SWAPCHAIN_RESULT_SUCCESS &&
           st.frameGenResult == XEFG_SWAPCHAIN_RESULT_SUCCESS && st.isFrameGenEnabled;
}
void vk_xefg_shutdown(const VkCtx *c) {
    XefgState &s = c->state;
    std::lock_guard<std::mutex> lk(s.mu);
    destroy_swapchain_locked(s, c);
    if (s.quarantined) return;

    s.xell_active.store(0, std::memory_order_release);
    s.xell_slept_fid.store(0, std::memory_order_release);
    if (s.presents > 0) {
        rt_log("xefg: shutdown summary (presents=%llu, totalGen=%llu)",
               (unsigned long long)s.presents, (unsigned long long)s.gen_frames.load(std::memory_order_relaxed));
    }
    if (s.xell_sleep_calls.load(std::memory_order_relaxed) > 0) {
        rt_log("xell: shutdown summary (calls=%llu, ok=%llu, err=%llu, markers=%llu)",
               (unsigned long long)s.xell_sleep_calls.load(std::memory_order_relaxed),
               (unsigned long long)s.xell_sleep_ok.load(std::memory_order_relaxed),
               (unsigned long long)s.xell_sleep_err.load(std::memory_order_relaxed),
               (unsigned long long)s.xell_marker_calls.load(std::memory_order_relaxed));
    }
    {
        std::unique_lock<std::shared_mutex> xlk(s.xell_mu);
        if (s.xell_ctx && s.fn_xell_destroy) {
            s.fn_xell_destroy(s.xell_ctx);
            s.xell_ctx = nullptr;
        }
    }
    s.xell_ctx_tried = false;
    s.xell_mode_en = -1;

    if (s.queue) { s.queue->Release(); s.queue = nullptr; }
    if (s.dev) { s.dev->Release(); s.dev = nullptr; }
    if (s.adapter) { s.adapter->Release(); s.adapter = nullptr; }
    if (s.factory2) { s.factory2->Release(); s.factory2 = nullptr; }
    if (s.factory4) { s.factory4->Release(); s.factory4 = nullptr; }
    s.d3d_tried = false;
    s.d3d_ok = false;
    for (HMODULE mod : {s.h_xefg, s.h_xell, s.h_d3d12, s.h_dxgi}) {
        if (mod) FreeLibrary(mod);
    }
}

bool Setup(VkCtx& c, const Device& device, Scheduler& scheduler) {
    if (!device.CanShareWithD3D12()) return false;
    c.device = *device.GetLogical();
    c.host = &device;
    c.scheduler = &scheduler;
    c.mem_props = device.GetPhysical().GetMemoryProperties().memoryProperties;
    u32 low{};
    s32 high{};
    c.device_luid_valid = device.GetDeviceLuid(low, high);
    if (!c.device_luid_valid) return false;
    std::memcpy(c.device_luid, &low, 4);
    std::memcpy(c.device_luid + 4, &high, 4);
    c.has_ext_mem_win32 = c.has_ext_sem_win32 = true;
    const auto get = device.GetDispatchLoader().vkGetDeviceProcAddr;
    if (!get) return false;
    const auto resolve = [&](auto& proc, const char* name) {
        proc = reinterpret_cast<std::remove_reference_t<decltype(proc)>>(get(c.device, name));
        return proc != nullptr;
    };
    if (!resolve(c.vkDestroyImageView, "vkDestroyImageView") ||
        !resolve(c.vkDestroyImage, "vkDestroyImage") ||
        !resolve(c.vkFreeMemory, "vkFreeMemory") ||
        !resolve(c.vkCreateImage, "vkCreateImage") ||
        !resolve(c.vkGetImageMemoryRequirements, "vkGetImageMemoryRequirements") ||
        !resolve(c.vkGetMemoryWin32HandlePropertiesKHR, "vkGetMemoryWin32HandlePropertiesKHR") ||
        !resolve(c.vkAllocateMemory, "vkAllocateMemory") ||
        !resolve(c.vkBindImageMemory, "vkBindImageMemory") ||
        !resolve(c.vkCreateImageView, "vkCreateImageView") ||
        !resolve(c.vkDestroySemaphore, "vkDestroySemaphore") ||
        !resolve(c.vkCreateSemaphore, "vkCreateSemaphore") ||
        !resolve(c.vkImportSemaphoreWin32HandleKHR, "vkImportSemaphoreWin32HandleKHR")) return false;
    const auto dir = Common::FS::GetEdenPath(Common::FS::EdenPath::XessDir);
    using VendorModule::Publisher;
    if (!VendorModule::TrustedPlugins(dir, Publisher::Intel) ||
        !VendorModule::Trusted(dir / L"libxell.dll", Publisher::Intel) ||
        !VendorModule::Trusted(dir / L"libxess_fg.dll", Publisher::Intel)) return false;
    return ensure_xell_ctx_locked(c.state, &c) && load_xefg_dll_locked(c.state);
}

// Acquire each shared resource from D3D, fill it on the graphics queue and release it
// back to EXTERNAL. Both API queues wait on the matching imported D3D12 fence values.
void CopyToShared(vk::CommandBuffer cmd, VkImage source, VkExtent2D input, SharedTex& target,
                  VkExtent2D output, u32 family) {
    const bool reused = target.released != 0;
    VkImageMemoryBarrier ownership{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = reused ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = reused ? VK_QUEUE_FAMILY_EXTERNAL : VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = reused ? family : VK_QUEUE_FAMILY_IGNORED,
        .image = target.vk_img,
        .subresourceRange = ColorRange,
    };
    cmd.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        0, {}, {}, ownership);
    Transition(cmd, source, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const VkImageBlit region{
        .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .srcOffsets = {{0, 0, 0}, {static_cast<s32>(input.width), static_cast<s32>(input.height), 1}},
        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .dstOffsets = {{0, 0, 0}, {static_cast<s32>(output.width), static_cast<s32>(output.height), 1}},
    };
    cmd.BlitImage(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.vk_img,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, region, VK_FILTER_NEAREST);
    Transition(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    ownership.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ownership.dstAccessMask = 0;
    ownership.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ownership.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ownership.srcQueueFamilyIndex = family;
    ownership.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    cmd.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                        0, {}, {}, ownership);
    target.released = 1;
}
} // namespace

struct IntelPresenter::Impl {
    VkCtx context;
    bool ready{};
    u32 serial{};
    VideoCore::FrameGen::PresentCounter counter;
    std::chrono::steady_clock::time_point previous{};

    ~Impl() {
        if (context.host) vk_xefg_shutdown(&context);
        counter.Reset();
    }

    bool Submit(Frame& frame, void* window, bool& consumed) {
        auto& c = context;
        auto& s = c.state;
        const auto& input = *frame.native_input;
        const VkExtent2D extent{frame.width, frame.height};
        if (!vk_xefg_ensure(&c, window, extent.width, extent.height,
                            static_cast<int>(Settings::FrameGenMultiplier()), 1)) return false;
        const auto id = ++serial;
        vk_xell_sleep(&c, id);
        vk_xell_marker(&c, id, XELL_SIMULATION_START);
        VkSemaphore wait{}, signal{};
        u64 wait_value{}, signal_value{};
        u32 slot{};
        if (!vk_xefg_begin_frame(&c, &slot, nullptr, nullptr, &wait, &wait_value,
                                 &signal, &signal_value, nullptr)) return false;
        s.mv_scale_x[slot] = static_cast<float>(extent.width) / static_cast<float>(input.size.width);
        s.mv_scale_y[slot] = static_cast<float>(extent.height) / static_cast<float>(input.size.height);
        s.jitter[0] = input.jitter[0] * s.mv_scale_x[slot];
        s.jitter[1] = input.jitter[1] * s.mv_scale_y[slot];
        const auto cmd = frame.cmdbuf;
        cmd.Begin({.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT});
        const auto family = c.host->GetGraphicsFamily();
        CopyToShared(cmd, *frame.image, extent, s.color[slot], extent, family);
        CopyToShared(cmd, *input.depth->image, input.size, s.depth[slot], extent, family);
        CopyToShared(cmd, *input.vectors->image, input.size, s.mv[slot], extent, family);
        cmd.End();
        vk_xell_marker(&c, id, XELL_SIMULATION_END);
        const std::array<VkSemaphore, 2> waits{*frame.render_ready, wait};
        const std::array<u64, 2> values{0, wait_value};
        const std::array<VkPipelineStageFlags, 2> stages{VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
        const VkTimelineSemaphoreSubmitInfo timeline{
            .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
            .waitSemaphoreValueCount = 2,
            .pWaitSemaphoreValues = values.data(),
            .signalSemaphoreValueCount = 1,
            .pSignalSemaphoreValues = &signal_value,
        };
        const VkSubmitInfo submit{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .pNext = &timeline,
            .waitSemaphoreCount = 2,
            .pWaitSemaphores = waits.data(),
            .pWaitDstStageMask = stages.data(),
            .commandBufferCount = 1,
            .pCommandBuffers = cmd.address(),
            .signalSemaphoreCount = 1,
            .pSignalSemaphores = &signal,
        };
        vk_xell_marker(&c, id, XELL_RENDERSUBMIT_START);
        {
            std::scoped_lock lock{c.scheduler->submit_mutex};
            const auto rc = c.host->GetGraphicsQueue().Submit(submit, *frame.present_done);
            if (rc == VK_ERROR_DEVICE_LOST) c.host->ReportLoss();
            vk::Check(rc);
            consumed = true;
        }
        vk_xell_marker(&c, id, XELL_RENDERSUBMIT_END);
        const auto now = std::chrono::steady_clock::now();
        const auto dt = std::chrono::duration<float, std::milli>(now - previous).count();
        previous = now;
        const u64 before = s.gen_frames.load(std::memory_order_relaxed);
        if (!vk_xefg_present(&c, slot, signal_value, id, dt, input.reset || dt > 100.0f, 1)) {
            return false;
        }
        const u64 generated = s.gen_frames.load(std::memory_order_relaxed) - before;
        const auto presented = std::chrono::steady_clock::now();
        counter.Record(false, presented);
        for (u64 i = 0; i < (std::min)(generated, u64{3}); ++i) counter.Record(true, presented);
        VideoCore::FrameGen::active_backend.store(generated ? VideoCore::FrameGen::Backend::XeFG
                                                            : VideoCore::FrameGen::Backend::Inactive,
                                                  std::memory_order_relaxed);
        return true;
    }
};
#else
struct IntelPresenter::Impl { bool ready{}; };
#endif

IntelPresenter::IntelPresenter(const Device& device, Scheduler& scheduler)
    : impl{std::make_unique<Impl>()} {
#ifdef _WIN32
    impl->ready = Setup(impl->context, device, scheduler);
#endif
}
IntelPresenter::~IntelPresenter() = default;
bool IntelPresenter::Ready() const { return impl->ready; }
bool IntelPresenter::Submit(Frame& frame, void* window, bool& consumed) {
#ifdef _WIN32
    return Ready() && frame.native_input && impl->Submit(frame, window, consumed);
#else
    return false;
#endif
}
} // namespace Vulkan::Temporal
