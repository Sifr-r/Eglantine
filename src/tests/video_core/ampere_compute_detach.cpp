// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstring>
#include <optional>
#include <span>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "common/scope_exit.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/kernel.h"
#include "core/memory.h"
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "tests/core/system_test_context.h"
#include "video_core/engines/kepler_compute.h"
#include "video_core/memory_manager.h"
#include "video_core/query_cache/types.h"
#include "video_core/rasterizer_interface.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/shader_environment.h"

namespace {

using Shader::Ampere::Instruction;
using VideoCommon::ComputeEnvironment;

constexpr Instruction MakeSm86(u32 w0, u32 w1, u32 w2, u32 w3 = 0U) {
    return Instruction{{w0, w1, w2, w3}};
}

constexpr Instruction Sm86Exit() {
    return MakeSm86(0x0000794dU, 0U, 0U);
}

constexpr Instruction Sm86MovCbuf(u32 dst, u32 bank, u32 byte_off) {
    return MakeSm86(0xa02U | (7U << 12) | ((dst & 0xffU) << 16), (bank << 22) | (byte_off << 6), 0U);
}

constexpr Instruction Sm86UldcU64(u32 dst_ur, u32 bank, u32 byte_off) {
    return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16), (bank << 22) | (byte_off << 6),
                    5U << 9);
}

constexpr Instruction Sm86StgUr(u32 src_reg, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x986U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    src_reg | ((imm_off & 0xff'ffffU) << 8), 0x0810a100U | ur | (4U << 9));
}

class DummyComputeDetachRasterizer final : public VideoCore::RasterizerInterface {
public:
    void Draw(bool, u32) override {}
    void DrawTexture() override {}
    void Clear(u32) override {}
    void DispatchCompute() override {}
    void ResetCounter(VideoCommon::QueryType) override {}
    void Query(GPUVAddr, VideoCommon::QueryType, VideoCommon::QueryPropertiesFlags, u32,
               u32) override {}
    void BindGraphicsUniformBuffer(size_t, u32, GPUVAddr, u32) override {}
    void DisableGraphicsUniformBuffer(size_t, u32) override {}
    void SignalFence(std::function<void()>&& func, bool) override {
        func();
    }
    void SyncOperation(std::function<void()>&&) override {}
    void SignalSyncPoint(u32) override {}
    void SignalReference() override {}
    void ReleaseFences(bool) override {}
    void FlushAll() override {}
    void FlushRegion(DAddr, u64, VideoCommon::CacheType) override {}
    bool MustFlushRegion(DAddr, u64, VideoCommon::CacheType) override {
        return false;
    }
    VideoCore::RasterizerDownloadArea GetFlushArea(DAddr addr, u64 size) override {
        return {addr, addr + size, false};
    }
    void InvalidateRegion(DAddr, u64, VideoCommon::CacheType) override {}
    void OnCacheInvalidation(PAddr, u64) override {}
    bool OnCPUWrite(PAddr, u64) override {
        return false;
    }
    void InvalidateGPUCache() override {}
    void UnmapMemory(DAddr, u64) override {}
    void ModifyGPUMemory(size_t, GPUVAddr, u64) override {}
    void FlushAndInvalidateRegion(DAddr, u64, VideoCommon::CacheType) override {}
    void WaitForIdle() override {}
    void FragmentBarrier() override {}
    void TiledCacheBarrier() override {}
    void FlushCommands() override {}
    void TickFrame() override {}
    Tegra::Engines::AccelerateDMAInterface& AccessAccelerateDMA() override {
        std::terminate();
    }
    void AccelerateInlineToMemory(GPUVAddr, size_t, std::span<const u8>) override {}
};

struct InitializedSystem {
    Core::System system;
    InitializedSystem() {
        system.Initialize();
    }
};

struct ComputeDetachTestFixture {
    static constexpr GPUVAddr MappedBase = 0x2000'0000ULL;
    static constexpr DAddr DeviceBase = 0x1000'0000ULL;
    static constexpr PAddr PhysicalBase = 0x4000ULL;
    static constexpr size_t PageSize = 0x1000;

    static constexpr GPUVAddr ProgramOffset = 0x000ULL;
    static constexpr GPUVAddr Cbuf0Offset = 0x400ULL;
    static constexpr GPUVAddr TicPoolOffset = 0x800ULL;
    static constexpr GPUVAddr StorageOffset = 0xC00ULL;

    ScopedSystemTestContext context;
    InitializedSystem init_system;
    Core::System& system{init_system.system};
    Core::DeviceMemory physical;
    DummyComputeDetachRasterizer rasterizer;
    Tegra::MaxwellDeviceMemoryManager device_memory{physical};
    Kernel::KProcess process{system.Kernel()};
    Core::Asid asid{};
    Tegra::MemoryManager memory{system, device_memory, 32, 1ULL << 31, 16};
    Tegra::Engines::KeplerCompute compute{memory};
    Tegra::MacroEngine compute_macro{true};
    std::array<u32, 0x80> compute_macro_positions{};

    ComputeDetachTestFixture() {
        device_memory.BindInterface(&rasterizer);
        auto& table = process.GetPageTable().GetImpl();
        table.Resize(20, 12);
        u8* const backing = physical.GetPointerFromRaw<u8>(0x10000);
        std::memset(backing, 0, PageSize);
        table.entries.GetAndFault(4).Store(false, Common::PageType::Memory, 1,
                                         reinterpret_cast<uintptr_t>(backing) - PhysicalBase);
        process.GetMemory().SetCurrentPageTable(process);
        asid = device_memory.RegisterProcess(&process.GetMemory());
        device_memory.Map(DeviceBase, PhysicalBase, PageSize, asid);
        memory.BindRasterizer(&rasterizer);
        memory.Map(MappedBase, DeviceBase, PageSize, Tegra::PTEKind::PITCH, false);

        compute.BindRasterizer(&rasterizer);
        compute.SetNativeMacroMode(&compute_macro, compute_macro_positions);
        compute.regs.code_loc.address_high = static_cast<u32>(MappedBase >> 32);
        compute.regs.code_loc.address_low = static_cast<u32>(MappedBase);
        compute.regs.tex_cb_index = 0;

        const GPUVAddr tic_addr = MappedBase + TicPoolOffset;
        compute.regs.tic.address_high = static_cast<u32>(tic_addr >> 32);
        compute.regs.tic.address_low = static_cast<u32>(tic_addr);
        compute.regs.tic.limit = 15U;

        compute.launch_description.block_dim_x.Assign(1U);
        compute.launch_description.block_dim_y.Assign(1U);
        compute.launch_description.block_dim_z.Assign(1U);
        compute.launch_description.const_buffer_enable_mask.Assign(1U << 0);

        const GPUVAddr cbuf0_addr = MappedBase + Cbuf0Offset;
        compute.launch_description.const_buffer_config[0].address_low =
            static_cast<u32>(cbuf0_addr);
        compute.launch_description.const_buffer_config[0].address_high.Assign(
            static_cast<u32>(cbuf0_addr >> 32));
        compute.launch_description.const_buffer_config[0].size.Assign(0x200U);

        const GPUVAddr storage_addr = MappedBase + StorageOffset;
        memory.WriteBlock(cbuf0_addr + 0x160ULL, &storage_addr, sizeof(storage_addr));
        const u32 cbuf_val = 0x3f800000U;
        memory.WriteBlock(cbuf0_addr + 0x20ULL, &cbuf_val, sizeof(cbuf_val));
    }

    ~ComputeDetachTestFixture() {
        device_memory.Unmap(DeviceBase, PageSize);
        device_memory.UnregisterProcess(asid);
        system.Kernel().UnregisterKernelObject(&process);
    }

    void WriteComputeProgram(GPUVAddr offset, std::span<const Instruction> instructions) {
        memory.WriteBlock(MappedBase + offset, instructions.data(), instructions.size_bytes());
    }
};

Shader::Profile MakeSpirv16Profile() {
    Shader::Profile profile;
    profile.supported_spirv = 0x00010600U;
    profile.unified_descriptor_binding = true;
    profile.support_int8 = true;
    profile.support_int16 = true;
    profile.support_int64 = true;
    return profile;
}

Shader::HostTranslateInfo MakeHostInfo() {
    Shader::HostTranslateInfo host_info;
    host_info.support_int64 = true;
    host_info.support_float16 = true;
    host_info.support_float64 = true;
    host_info.support_viewport_index_layer = true;
    host_info.ApplyDescriptorLimitPolicy();
    return host_info;
}

TEST_CASE("ComputeEnvironment::Detach compiles byte-identical SPIR-V off-thread",
          "[ampere][compute_detach]") {
    ComputeDetachTestFixture fix;
    const std::array program{
        Sm86UldcU64(4U, 0U, 0x160U),
        Sm86MovCbuf(3U, 0U, 0x20U),
        Sm86StgUr(3U, 255U, 4U),
        Sm86Exit(),
    };
    fix.WriteComputeProgram(fix.ProgramOffset, program);

    Vulkan::SetDirectSm86EnabledOverride(true);
    SCOPE_EXIT { Vulkan::SetDirectSm86EnabledOverride(std::nullopt); };

    const GPUVAddr program_addr = fix.MappedBase + fix.ProgramOffset;
    ComputeEnvironment live_env{fix.compute, fix.memory, program_addr, 0};
    REQUIRE(live_env.IsNativeProgram());
    REQUIRE_FALSE(live_env.IsDetached());
    CHECK(live_env.SnapshotSizeBytes() == 0);

    Vulkan::ShaderPools live_pools;
    const auto live_compiled = Vulkan::CompileComputeStageWithLazyFallback(
        live_pools, live_env, MakeSpirv16Profile(), MakeHostInfo(), 0, 1U);
    REQUIRE(live_compiled.spirv.size() >= 5U);

    ComputeEnvironment detached_env{fix.compute, fix.memory, program_addr, 0,
                                    live_env.LoweredNative()};
    detached_env.SetCachedSize(live_env.SourceSizeBytes());
    REQUIRE_FALSE(detached_env.IsDetached());
    REQUIRE(detached_env.Detach(fix.device_memory));
    CHECK(detached_env.IsDetached());
    CHECK(detached_env.SnapshotSizeBytes() > 0);

    Vulkan::DirectSm86CompileResult worker_compiled;
    std::thread worker([&] {
        Vulkan::ShaderPools worker_pools;
        worker_compiled = Vulkan::CompileComputeStageWithLazyFallback(
            worker_pools, detached_env, MakeSpirv16Profile(), MakeHostInfo(), 0, 1U);
    });
    worker.join();

    CHECK(worker_compiled.compiled_direct == live_compiled.compiled_direct);
    CHECK(worker_compiled.spirv == live_compiled.spirv);
    CHECK(worker_compiled.info.constant_buffer_mask == live_compiled.info.constant_buffer_mask);
    CHECK(worker_compiled.info.constant_buffer_descriptors ==
          live_compiled.info.constant_buffer_descriptors);
    CHECK(worker_compiled.info.storage_buffers_descriptors ==
          live_compiled.info.storage_buffers_descriptors);
    CHECK(worker_compiled.info.texture_buffer_descriptors ==
          live_compiled.info.texture_buffer_descriptors);
    CHECK(worker_compiled.info.image_buffer_descriptors ==
          live_compiled.info.image_buffer_descriptors);
    CHECK(worker_compiled.info.texture_descriptors == live_compiled.info.texture_descriptors);
    CHECK(worker_compiled.info.image_descriptors == live_compiled.info.image_descriptors);
    CHECK(worker_compiled.info == live_compiled.info);

    detached_env.ReleaseSnapshotBuffers();
    CHECK(detached_env.SnapshotSizeBytes() == 0);
    CHECK(detached_env.IsDetached());
}

TEST_CASE("ComputeEnvironment::Detach fails cleanly on invalid TIC pool",
          "[ampere][compute_detach]") {
    ComputeDetachTestFixture fix;
    const std::array program{Sm86Exit()};
    fix.WriteComputeProgram(fix.ProgramOffset, program);
    const GPUVAddr program_addr = fix.MappedBase + fix.ProgramOffset;

    SECTION("tic.limit exceeds MaxTexturePoolLimit") {
        fix.compute.regs.tic.limit = 1U << 20;
        ComputeEnvironment env{fix.compute, fix.memory, program_addr, 0};
        CHECK_FALSE(env.Detach(fix.device_memory));
        CHECK_FALSE(env.IsDetached());
        CHECK(env.SnapshotSizeBytes() == 0);
    }

    SECTION("tic pool address is unmapped") {
        const GPUVAddr unmapped_addr = 0xdead'0000ULL;
        fix.compute.regs.tic.address_high = static_cast<u32>(unmapped_addr >> 32);
        fix.compute.regs.tic.address_low = static_cast<u32>(unmapped_addr);
        fix.compute.regs.tic.limit = 15U;
        ComputeEnvironment env{fix.compute, fix.memory, program_addr, 0};
        CHECK_FALSE(env.Detach(fix.device_memory));
        CHECK_FALSE(env.IsDetached());
        CHECK(env.SnapshotSizeBytes() == 0);
    }
}

} // namespace
