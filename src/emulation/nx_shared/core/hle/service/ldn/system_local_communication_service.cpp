// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/hle/service/cmif_serialization.h"
#include "core/hle/service/ldn/system_local_communication_service.h"

namespace Service::LDN {

ISystemLocalCommunicationService::ISystemLocalCommunicationService(Core::System& system_)
    : ServiceFramework{system_, "ISystemLocalCommunicationService"} {
    // clang-format off
        static const FunctionInfo functions[] = {
            {0, nullptr, "GetState"},
            {1, nullptr, "GetNetworkInfo"},
            {2, nullptr, "GetIpv4Address"},
            {3, nullptr, "GetDisconnectReason"},
            {4, nullptr, "GetSecurityParameter"},
            {5, nullptr, "GetNetworkConfig"},
            {100, nullptr, "AttachStateChangeEvent"},
            {101, nullptr, "GetNetworkInfoLatestUpdate"},
            {102, nullptr, "Scan"},
            {103, nullptr, "ScanPrivate"},
            {104, nullptr, "SetWirelessControllerRestriction"},
            {200, nullptr, "OpenAccessPoint"},
            {201, nullptr, "CloseAccessPoint"},
            {202, nullptr, "CreateNetwork"},
            {203, nullptr, "CreateNetworkPrivate"},
            {204, nullptr, "DestroyNetwork"},
            {205, nullptr, "Reject"},
            {206, nullptr, "SetAdvertiseData"},
            {207, nullptr, "SetStationAcceptPolicy"},
            {208, nullptr, "AddAcceptFilterEntry"},
            {209, nullptr, "ClearAcceptFilter"},
            {300, nullptr, "OpenStation"},
            {301, nullptr, "CloseStation"},
            {302, nullptr, "Connect"},
            {303, nullptr, "ConnectPrivate"},
            {304, nullptr, "Disconnect"},
            {400, C<&ISystemLocalCommunicationService::InitializeSystem>, "InitializeSystem"},
            {401, C<&ISystemLocalCommunicationService::FinalizeSystem>, "FinalizeSystem"},
            {402, C<&ISystemLocalCommunicationService::SetOperationMode>, "SetOperationMode"},
            {403, C<&ISystemLocalCommunicationService::InitializeSystem2>, "InitializeSystem2"},
        };
    // clang-format on

    RegisterHandlers(functions);
}

ISystemLocalCommunicationService::~ISystemLocalCommunicationService() = default;

Result ISystemLocalCommunicationService::InitializeSystem(ClientProcessId process_id) {
    LOG_WARNING(Service_LDN, "(STUBBED) called, process_id={}", process_id.pid);
    is_initialized = true;
    R_SUCCEED();
}

Result ISystemLocalCommunicationService::FinalizeSystem() {
    LOG_WARNING(Service_LDN, "(STUBBED) called");
    is_initialized = false;
    R_SUCCEED();
}

Result ISystemLocalCommunicationService::SetOperationMode(u32 mode) {
    LOG_INFO(Service_LDN, "called, operation_mode={}", mode);
    operation_mode = mode;
    R_SUCCEED();
}

Result ISystemLocalCommunicationService::InitializeSystem2(u32 version,
                                                           ClientProcessId process_id) {
    LOG_WARNING(Service_LDN, "(STUBBED) called, version={}, process_id={}", version,
                process_id.pid);
    is_initialized = true;
    R_SUCCEED();
}

} // namespace Service::LDN
