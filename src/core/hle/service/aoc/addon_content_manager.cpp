// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <numeric>
#include <vector>

#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/file_sys/common_funcs.h"
#include "core/file_sys/content_archive.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/nca_metadata.h"
#include "core/file_sys/patch_manager.h"
#include "core/file_sys/registered_cache.h"
#include "core/hle/kernel/k_event.h"
#include "core/hle/service/aoc/addon_content_manager.h"
#include "core/hle/service/aoc/purchase_event_manager.h"
#include "core/hle/service/cmif_serialization.h"
#include "core/hle/service/ipc_helpers.h"
#include "core/hle/service/server_manager.h"
#include "core/hle/service/am/am_results.h"
#include "core/loader/loader.h"
#include "core/loader/nup.h"

namespace Service::AOC {

static const Loader::AppLoader_NUP* GetCallerNup(Core::System& system, u64 program_id) {
    if (program_id == 0 || FileSys::GetBaseTitleID(program_id) !=
                               FileSys::GetBaseTitleID(system.GetApplicationProcessProgramID())) {
        return nullptr;
    }
    const auto& loader = system.GetAppLoader();
    return loader.GetFileType() == Loader::FileType::NUP
               ? static_cast<const Loader::AppLoader_NUP*>(&loader)
               : nullptr;
}

static u64 GetCallerAOCBaseTitleID(Core::System& system, u64 program_id) {
    if (const auto* nup = GetCallerNup(system, program_id)) {
        return nup->GetAddonBaseId();
    }
    const FileSys::PatchManager pm{program_id, system.GetFileSystemController(),
                                   system.GetContentProvider()};
    const auto metadata = pm.GetControlMetadata();
    return metadata.first && metadata.first->GetDLCBaseTitleId() != 0
               ? metadata.first->GetDLCBaseTitleId()
               : FileSys::GetAOCBaseTitleID(program_id);
}

static std::vector<u32> GetCallerAddons(Core::System& system, u64 program_id,
                                        const std::vector<u64>& installed) {
    const auto& disabled = Settings::values.disabled_addons;
    const auto it = disabled.find(FileSys::GetBaseTitleID(program_id));
    if (it != disabled.end() && std::ranges::find(it->second, "DLC") != it->second.end()) {
        return {};
    }
    const auto* nup = GetCallerNup(system, program_id);
    if (!nup && installed.empty()) {
        return {};
    }
    const u64 base = nup ? nup->GetAddonBaseId() : GetCallerAOCBaseTitleID(system, program_id);
    std::vector<u32> ids;
    const auto append = [&](u64 tid) {
        if (tid >= base && tid - base <= FileSys::AOC_TITLE_ID_MASK) {
            const auto id = static_cast<u32>(tid - base);
            if (std::ranges::find(ids, id) == ids.end()) {
                ids.push_back(id);
            }
        }
    };
    for (const u64 tid : installed) {
        append(tid);
    }
    if (nup) {
        for (const auto& entry : nup->GetAddonRomFS()) {
            append(entry.first);
        }
    }
    return ids;
}

static std::vector<u64> AccumulateAOCTitleIDs(Core::System& system) {
    std::vector<u64> add_on_content;
    const auto& rcu = system.GetContentProvider();
    const auto list =
        rcu.ListEntriesFilter(FileSys::TitleType::AOC, FileSys::ContentRecordType::Data);
    std::transform(list.begin(), list.end(), std::back_inserter(add_on_content),
                   [](const FileSys::ContentProviderEntry& rce) { return rce.title_id; });
    add_on_content.erase(
        std::remove_if(
            add_on_content.begin(), add_on_content.end(),
            [&rcu](u64 tid) {
                const auto entry = rcu.GetEntry(tid, FileSys::ContentRecordType::Data);
                return !entry || entry->GetStatus() != Loader::ResultStatus::Success;
            }),
        add_on_content.end());
    return add_on_content;
}

IAddOnContentManager::IAddOnContentManager(Core::System& system_)
    : ServiceFramework{system_, "aoc:u"}, add_on_content{AccumulateAOCTitleIDs(system)},
      service_context{system_, "aoc:u"} {
    // clang-format off
    static const FunctionInfo functions[] = {
        {0, nullptr, "CountAddOnContentByApplicationId"},
        {1, nullptr, "ListAddOnContentByApplicationId"},
        {2, D<&IAddOnContentManager::CountAddOnContent>, "CountAddOnContent"},
        {3, D<&IAddOnContentManager::ListAddOnContent>, "ListAddOnContent"},
        {4, nullptr, "GetAddOnContentBaseIdByApplicationId"},
        {5, D<&IAddOnContentManager::GetAddOnContentBaseId>, "GetAddOnContentBaseId"},
        {6, nullptr, "PrepareAddOnContentByApplicationId"},
        {7, D<&IAddOnContentManager::PrepareAddOnContent>, "PrepareAddOnContent"},
        {8, D<&IAddOnContentManager::GetAddOnContentListChangedEvent>, "GetAddOnContentListChangedEvent"},
        {9, &IAddOnContentManager::StubReplyZeroed, "GetAddOnContentLostErrorCode"},
        {10, D<&IAddOnContentManager::GetAddOnContentListChangedEventWithProcessId>, "GetAddOnContentListChangedEventWithProcessId"},
        {11, D<&IAddOnContentManager::NotifyMountAddOnContent>, "NotifyMountAddOnContent"},
        {12, D<&IAddOnContentManager::NotifyUnmountAddOnContent>, "NotifyUnmountAddOnContent"},
        {13, &IAddOnContentManager::StubReplyZeroed, "IsAddOnContentMountedForDebug"},
        {50, D<&IAddOnContentManager::CheckAddOnContentMountStatus>, "CheckAddOnContentMountStatus"},
        {100, D<&IAddOnContentManager::CreateEcPurchasedEventManager>, "CreateEcPurchasedEventManager"},
        {101, D<&IAddOnContentManager::CreatePermanentEcPurchasedEventManager>, "CreatePermanentEcPurchasedEventManager"},
        {110, &IAddOnContentManager::StubReplyInterface, "CreateContentsServiceManager"},
        {200, &IAddOnContentManager::StubReplyZeroed, "SetRequiredAddOnContentsOnContentsAvailabilityTransition"},
        {300, &IAddOnContentManager::StubReplyZeroed, "SetupHostAddOnContent"},
        {301, &IAddOnContentManager::StubReplyZeroed, "GetRegisteredAddOnContentPath"},
        {302, &IAddOnContentManager::StubReplyZeroed, "UpdateCachedList"},
    };
    // clang-format on

    RegisterHandlers(functions);

    aoc_change_event = service_context.CreateEvent("GetAddOnContentListChanged:Event");
}

IAddOnContentManager::~IAddOnContentManager() {
    service_context.CloseEvent(aoc_change_event);
}

Result IAddOnContentManager::CountAddOnContent(Out<u32> out_count, ClientProcessId process_id) {
    LOG_DEBUG(Service_AOC, "called. process_id={}", process_id.pid);

    const auto current = system.ResolveCallerProgramId(*process_id);
    *out_count = static_cast<u32>(GetCallerAddons(system, current, add_on_content).size());

    R_SUCCEED();
}

Result IAddOnContentManager::ListAddOnContent(Out<u32> out_count,
                                              OutBuffer<BufferAttr_HipcMapAlias> out_addons,
                                              u32 offset, u32 count, ClientProcessId process_id) {
    LOG_DEBUG(Service_AOC, "called with offset={}, count={}, process_id={}", offset, count,
              process_id.pid);

    const auto current = system.ResolveCallerProgramId(*process_id);
    const auto out = GetCallerAddons(system, current, add_on_content);

    R_UNLESS(out.size() >= offset, AM::ResultApplicationRecordNotFound);

    *out_count = static_cast<u32>(
        std::min<size_t>({out.size() - offset, count, out_addons.size_bytes() / sizeof(u32)}));
    if (*out_count != 0) {
        std::memcpy(out_addons.data(), out.data() + offset, *out_count * sizeof(u32));
    }

    R_SUCCEED();
}

Result IAddOnContentManager::GetAddOnContentBaseId(Out<u64> out_title_id,
                                                   ClientProcessId process_id) {
    LOG_DEBUG(Service_AOC, "called. process_id={}", process_id.pid);

    *out_title_id = GetCallerAOCBaseTitleID(system, system.ResolveCallerProgramId(*process_id));

    R_SUCCEED();
}

Result IAddOnContentManager::PrepareAddOnContent(s32 addon_index, ClientProcessId process_id) {
    LOG_WARNING(Service_AOC, "(STUBBED) called with addon_index={}, process_id={}", addon_index,
                process_id.pid);

    R_SUCCEED();
}

Result IAddOnContentManager::GetAddOnContentListChangedEvent(
    OutCopyHandle<Kernel::KReadableEvent> out_event) {
    LOG_WARNING(Service_AOC, "(STUBBED) called");

    *out_event = &aoc_change_event->GetReadableEvent();

    R_SUCCEED();
}

Result IAddOnContentManager::GetAddOnContentListChangedEventWithProcessId(
    OutCopyHandle<Kernel::KReadableEvent> out_event, ClientProcessId process_id) {
    LOG_WARNING(Service_AOC, "(STUBBED) called");

    *out_event = &aoc_change_event->GetReadableEvent();

    R_SUCCEED();
}

Result IAddOnContentManager::NotifyMountAddOnContent() {
    LOG_WARNING(Service_AOC, "(STUBBED) called");

    R_SUCCEED();
}

Result IAddOnContentManager::NotifyUnmountAddOnContent() {
    LOG_WARNING(Service_AOC, "(STUBBED) called");

    R_SUCCEED();
}

Result IAddOnContentManager::CheckAddOnContentMountStatus() {
    LOG_WARNING(Service_AOC, "(STUBBED) called");

    R_SUCCEED();
}

Result IAddOnContentManager::CreateEcPurchasedEventManager(
    OutInterface<IPurchaseEventManager> out_interface) {
    LOG_WARNING(Service_AOC, "(STUBBED) called");

    *out_interface = std::make_shared<IPurchaseEventManager>(system);

    R_SUCCEED();
}

Result IAddOnContentManager::CreatePermanentEcPurchasedEventManager(
    OutInterface<IPurchaseEventManager> out_interface) {
    LOG_WARNING(Service_AOC, "(STUBBED) called");

    *out_interface = std::make_shared<IPurchaseEventManager>(system);

    R_SUCCEED();
}

void LoopProcess(Core::System& system) {
    auto server_manager = std::make_unique<ServerManager>(system);
    server_manager->RegisterNamedService("aoc:u", std::make_shared<IAddOnContentManager>(system));
    ServerManager::RunServer(std::move(server_manager));
}

} // namespace Service::AOC
