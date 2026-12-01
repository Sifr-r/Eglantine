// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>

#include "common/common_types.h"

namespace Vulkan {

[[nodiscard]] constexpr size_t GraphicsPipelineEvictionBudget(size_t resident_count,
                                                              u64 physical_memory) noexcept {
    // Driver memory per pipeline varies. Round the observed ~0.45 MB up to 512 KiB and
    // preserve at most 1 GiB or a sixteenth of host RAM before trimming old pipelines.
    constexpr u64 EstimatedPipelineBytes = 512 * 1024;
    constexpr u64 MaxRetainedPipelines = 2048;
    const size_t retained = static_cast<size_t>(
        std::min(MaxRetainedPipelines, physical_memory / 16 / EstimatedPipelineBytes));
    return resident_count - std::min(resident_count, retained);
}

} // namespace Vulkan
