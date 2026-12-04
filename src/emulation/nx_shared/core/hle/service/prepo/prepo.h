// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

namespace Core {
class System;
}

namespace Service {
class ServiceFrameworkBase;
}

namespace Service::PlayReport {

std::shared_ptr<ServiceFrameworkBase> CreatePlayReportService(const char* name, Core::System& system);
void LoopProcess(Core::System& system);

} // namespace Service::PlayReport
