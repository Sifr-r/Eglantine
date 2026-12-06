// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>

namespace Emulation::Handheld {

enum class AccessKind : std::uint8_t {
    Fetch,
    Read,
    Write,
};

} // namespace Emulation::Handheld
