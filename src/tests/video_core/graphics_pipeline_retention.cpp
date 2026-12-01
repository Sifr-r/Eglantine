// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/graphics_pipeline_retention.h"

TEST_CASE("Graphics pipeline eviction preserves a working set sized to host memory",
          "[video_core][vulkan][graphics_pipeline_retention]") {
    constexpr u64 GiB = 1024ULL * 1024 * 1024;
    using Vulkan::GraphicsPipelineEvictionBudget;

    CHECK(GraphicsPipelineEvictionBudget(1575, 16 * GiB) == 0);
    CHECK(GraphicsPipelineEvictionBudget(2048, 16 * GiB) == 0);
    CHECK(GraphicsPipelineEvictionBudget(2049, 16 * GiB) == 1);
    CHECK(GraphicsPipelineEvictionBudget(3000, 64 * GiB) == 952);
    CHECK(GraphicsPipelineEvictionBudget(1575, 8 * GiB) == 551);
    CHECK(GraphicsPipelineEvictionBudget(1575, 0) == 1575);
}
