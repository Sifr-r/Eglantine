// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Umbrella header for the Switch 2 Graphics Supervisor (nx2:gsv) services and shared helpers.
// Implementations live in per-session translation units under core/hle/service/nx2_gsv/.

#include "core/hle/service/nx2_gsv/chat_camera_session.h"
#include "core/hle/service/nx2_gsv/common.h"
#include "core/hle/service/nx2_gsv/gpu_session.h"
#include "core/hle/service/nx2_gsv/graphics_system_session.h"
#include "core/hle/service/nx2_gsv/syncpt_session.h"
#include "core/hle/service/nx2_gsv/vi2_session.h"
#include "core/hle/service/nx2_gsv/video_session.h"
