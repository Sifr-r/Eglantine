// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_funcs.h"
#include "common/cpu_features.h"
#include "common/fs/path_util.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "common/settings_enums.h"
#include "core/core.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/service/nvdrv/devices/nx2_stub_device.h"
#include "core/loader/loader.h"
#include "core/loader/nso.h"
#include "core/platform_profile.h"
#include "video_core/control/channel_state.h"
#include "video_core/engines/kepler_compute.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/macro.h"
#include "video_core/macro_turing_jit.h"
#include "video_core/nx2.h"
#include "video_core/video_core.h"

namespace {

using Tegra::Engines::Maxwell3D;

class DummyEmuWindow final : public Core::Frontend::EmuWindow {
public:
    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return std::make_unique<Core::Frontend::GraphicsContext>();
    }

    bool IsShown() const override {
        return false;
    }
};

struct IsolatedMacroTestEnv {
    std::filesystem::path root;
    std::filesystem::path prev_nand = Common::FS::GetEdenPath(Common::FS::EdenPath::NANDDir);
    std::filesystem::path prev_sdmc = Common::FS::GetEdenPath(Common::FS::EdenPath::SDMCDir);
    std::filesystem::path prev_load = Common::FS::GetEdenPath(Common::FS::EdenPath::LoadDir);
    std::filesystem::path prev_cache = Common::FS::GetEdenPath(Common::FS::EdenPath::CacheDir);
    std::filesystem::path prev_config = Common::FS::GetEdenPath(Common::FS::EdenPath::ConfigDir);
    std::filesystem::path prev_shader = Common::FS::GetEdenPath(Common::FS::EdenPath::ShaderDir);

    Settings::RendererBackend prev_renderer = Settings::values.renderer_backend.GetValue();
    Settings::AudioEngine prev_audio = Settings::values.sink_id.GetValue();
    Settings::MemoryLayout prev_memory = Settings::values.memory_layout_mode.GetValue();
    bool prev_multicore = Settings::values.use_multi_core.GetValue();
    bool prev_renderdoc = Settings::values.enable_renderdoc_hotkey.GetValue();
    s32 prev_user = Settings::values.current_user.GetValue();
    bool prev_nx2_ampere = Tegra::g_nx2_ampere.load(std::memory_order_relaxed);
    bool prev_nx2_driver = Service::Nvidia::Devices::g_nx2_driver.load(std::memory_order_relaxed);

    explicit IsolatedMacroTestEnv(std::string_view suffix) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() /
               ("eglantine-macro-context-" + std::string(suffix) + "-" + std::to_string(stamp));
        std::filesystem::create_directories(root / "nand");
        std::filesystem::create_directories(root / "sdmc");
        std::filesystem::create_directories(root / "load");
        std::filesystem::create_directories(root / "cache");
        std::filesystem::create_directories(root / "config");
        std::filesystem::create_directories(root / "shader");

        Common::FS::SetEdenPath(Common::FS::EdenPath::NANDDir, root / "nand");
        Common::FS::SetEdenPath(Common::FS::EdenPath::SDMCDir, root / "sdmc");
        Common::FS::SetEdenPath(Common::FS::EdenPath::LoadDir, root / "load");
        Common::FS::SetEdenPath(Common::FS::EdenPath::CacheDir, root / "cache");
        Common::FS::SetEdenPath(Common::FS::EdenPath::ConfigDir, root / "config");
        Common::FS::SetEdenPath(Common::FS::EdenPath::ShaderDir, root / "shader");

        Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Null);
        Settings::values.sink_id.SetValue(Settings::AudioEngine::Null);
        Settings::values.memory_layout_mode.SetGlobal(true);
        Settings::values.memory_layout_mode.SetValue(Settings::MemoryLayout::Memory_4Gb);
        Settings::values.use_multi_core.SetValue(false);
        Settings::values.enable_renderdoc_hotkey.SetValue(false);
        Tegra::g_nx2_ampere.store(false, std::memory_order_relaxed);
        Service::Nvidia::Devices::g_nx2_driver.store(false, std::memory_order_relaxed);
    }

    ~IsolatedMacroTestEnv() {
        Tegra::g_nx2_ampere.store(prev_nx2_ampere, std::memory_order_relaxed);
        Service::Nvidia::Devices::g_nx2_driver.store(prev_nx2_driver, std::memory_order_relaxed);
        Common::g_wall_clock.SetGuestCNTFRQ(Common::WallClock::CNTFRQ);
        Settings::SetCurrentProgramIsSwitch2(false);

        Settings::values.renderer_backend.SetValue(prev_renderer);
        Settings::values.sink_id.SetValue(prev_audio);
        Settings::values.memory_layout_mode.SetGlobal(true);
        Settings::values.memory_layout_mode.SetValue(prev_memory);
        Settings::values.use_multi_core.SetValue(prev_multicore);
        Settings::values.enable_renderdoc_hotkey.SetValue(prev_renderdoc);
        Settings::values.current_user = prev_user;

        Common::FS::SetEdenPath(Common::FS::EdenPath::NANDDir, prev_nand);
        Common::FS::SetEdenPath(Common::FS::EdenPath::SDMCDir, prev_sdmc);
        Common::FS::SetEdenPath(Common::FS::EdenPath::LoadDir, prev_load);
        Common::FS::SetEdenPath(Common::FS::EdenPath::CacheDir, prev_cache);
        Common::FS::SetEdenPath(Common::FS::EdenPath::ConfigDir, prev_config);
        Common::FS::SetEdenPath(Common::FS::EdenPath::ShaderDir, prev_shader);

        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    IsolatedMacroTestEnv(const IsolatedMacroTestEnv&) = delete;
    IsolatedMacroTestEnv& operator=(const IsolatedMacroTestEnv&) = delete;
};

template <typename T>
void WriteLe(std::vector<u8>& buf, std::size_t offset, T value) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(buf.data() + offset, &value, sizeof(T));
}

std::vector<u8> MakeNpdm(u64 title_id, bool is_switch2) {
    constexpr std::size_t AciOffset = 0x80;
    constexpr std::size_t AciSize = 0x80;
    constexpr std::size_t AcidOffset = 0x100;
    const std::size_t acid_sig_size = is_switch2 ? 0x300 : 0x200;
    const u32 fac_rel_offset = static_cast<u32>(acid_sig_size + 0x40);
    constexpr u32 FacSize = 0x2C;
    const u32 acid_size = fac_rel_offset + FacSize;

    std::vector<u8> npdm(AcidOffset + acid_size, 0);
    std::memcpy(npdm.data(), "META", 4);
    npdm[0x0C] = 0x07;
    npdm[0x0E] = 0x2C;
    WriteLe<u32>(npdm, 0x1C, 0x10000);
    WriteLe<u32>(npdm, 0x70, static_cast<u32>(AciOffset));
    WriteLe<u32>(npdm, 0x74, static_cast<u32>(AciSize));
    WriteLe<u32>(npdm, 0x78, static_cast<u32>(AcidOffset));
    WriteLe<u32>(npdm, 0x7C, acid_size);

    std::memcpy(npdm.data() + AciOffset, "ACI0", 4);
    WriteLe<u64>(npdm, AciOffset + 0x10, title_id);
    WriteLe<u32>(npdm, AciOffset + 0x20, 0x40);
    WriteLe<u32>(npdm, AciOffset + 0x24, 0x1C);
    WriteLe<u32>(npdm, AciOffset + 0x28, 0x5C);
    WriteLe<u32>(npdm, AciOffset + 0x2C, 0x00);
    WriteLe<u32>(npdm, AciOffset + 0x30, 0x60);
    WriteLe<u32>(npdm, AciOffset + 0x34, 0x04);

    npdm[AciOffset + 0x40] = 1;
    WriteLe<u64>(npdm, AciOffset + 0x44, 0xFFFFFFFFFFFFFFFFULL);
    WriteLe<u32>(npdm, AciOffset + 0x60, 0x30043F7U);

    const std::size_t body = AcidOffset + acid_sig_size;
    std::memcpy(npdm.data() + body, "ACID", 4);
    WriteLe<u64>(npdm, body + 0x10, 0);
    WriteLe<u64>(npdm, body + 0x18, 0xFFFFFFFFFFFFFFFFULL);
    WriteLe<u32>(npdm, body + 0x20, fac_rel_offset);
    WriteLe<u32>(npdm, body + 0x24, FacSize);

    const std::size_t fac = AcidOffset + fac_rel_offset;
    npdm[fac] = 1;
    WriteLe<u64>(npdm, fac + 0x04, 0xFFFFFFFFFFFFFFFFULL);
    return npdm;
}

std::vector<u8> MakeMinimalNso() {
    Loader::NSOHeader header{};
    header.magic = Common::MakeMagic('N', 'S', 'O', '0');
    header.flags = 0;
    for (std::size_t i = 0; i < 3; ++i) {
        header.segments[i].offset = static_cast<u32>(sizeof(Loader::NSOHeader) + i * 0x1000);
        header.segments[i].location = static_cast<u32>(i * 0x1000);
        header.segments[i].size = 0x1000;
        header.segments[i].alignment = 1;
        header.segments_compressed_size[i] = 0x1000;
    }
    std::vector<u8> nso(sizeof(Loader::NSOHeader) + 3 * 0x1000, 0);
    std::memcpy(nso.data(), &header, sizeof(header));
    WriteLe<u32>(nso, sizeof(Loader::NSOHeader), 0xD65F03C0U);
    return nso;
}

void WriteBytes(const std::filesystem::path& path, const std::vector<u8>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    REQUIRE(file.is_open());
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    REQUIRE(file.good());
}

std::filesystem::path WriteLooseExeFs(const std::filesystem::path& dir, u64 title_id,
                                      bool is_switch2) {
    const auto main_path = dir / "main";
    WriteBytes(main_path, MakeMinimalNso());
    WriteBytes(dir / "main.npdm", MakeNpdm(title_id, is_switch2));
    return main_path;
}

Core::PlatformProfile ResolveAndApplyProfile(Core::System& system,
                                               const std::filesystem::path& main_path,
                                               u64 title_id) {
    auto vfs = std::make_shared<FileSys::RealVfsFilesystem>();
    const auto file = vfs->OpenFile(main_path.string(), FileSys::OpenMode::Read);
    REQUIRE(file != nullptr);
    auto loader = Loader::GetLoader(system, file, title_id, 0);
    REQUIRE(loader != nullptr);
    const auto profile = Core::ResolvePlatformProfile(system, loader.get());
    system.SetPlatformProfile(profile);
    Settings::SetCurrentProgramIsSwitch2(profile.IsSwitch2());
    return profile;
}

std::shared_ptr<Tegra::Control::ChannelState> CreateSessionChannel(Tegra::GPU& gpu,
                                                                   Tegra::Host1x::Host1x& host1x,
                                                                   u64 program_id) {
    auto channel = gpu.AllocateChannel();
    REQUIRE(channel != nullptr);
    channel->memory_manager = &host1x.gmmu_manager;
    gpu.InitChannel(*channel, program_id);
    REQUIRE(channel->payload.has_value());
    return channel;
}

} // namespace

TEST_CASE("NativeMacroContext is shared across channels and isolated per session",
          "[video_core][nx2-macro-context]") {
    IsolatedMacroTestEnv env{"sessions"};

    constexpr u64 Sw2Tid1 = 0x0100EEEE00000000ULL;
    constexpr u64 Sw2Tid2 = 0x0100EEEE00002000ULL;
    constexpr u64 Sw1Tid = 0x0100FFFF00000000ULL;

    const auto sw2_main_1 = WriteLooseExeFs(env.root / "sw2_1", Sw2Tid1, true);
    const auto sw2_main_2 = WriteLooseExeFs(env.root / "sw2_2", Sw2Tid2, true);
    const auto sw1_main = WriteLooseExeFs(env.root / "sw1", Sw1Tid, false);

    DummyEmuWindow window;
    Core::System system;
    SCOPE_EXIT {
        system.ShutdownMainProcess();
    };

    SECTION("Two channels in one Switch 2 session share NativeMacroContext") {
        system.Initialize();
        REQUIRE(ResolveAndApplyProfile(system, sw2_main_1, Sw2Tid1).resolution ==
                Core::PlatformResolution::ConfirmedSwitch2);
        system.Kernel().Initialize();

        auto host1x = std::make_unique<Tegra::Host1x::Host1x>(system);
        std::optional<Tegra::GPU> gpu;
        VideoCore::CreateGPU(gpu, window, system);
        REQUIRE(gpu.has_value());
        CHECK(gpu->GetNativeMacroContext() == nullptr);

        {
            auto ch_a = CreateSessionChannel(*gpu, *host1x, Sw2Tid1);
            auto ch_b = CreateSessionChannel(*gpu, *host1x, Sw2Tid1);

            const auto ctx = gpu->GetNativeMacroContext();
            REQUIRE(ctx != nullptr);
            CHECK(&ch_a->payload->maxwell_3d.GetNativeMacroEngine() == &ctx->engine);
            CHECK(&ch_b->payload->maxwell_3d.GetNativeMacroEngine() == &ctx->engine);
            CHECK(ch_a->payload->maxwell_3d.GetNativeMacroPositions().data() ==
                  ctx->positions.data());
            CHECK(ch_b->payload->maxwell_3d.GetNativeMacroPositions().data() ==
                  ctx->positions.data());
            CHECK(ch_a->payload->maxwell_3d.GetNativeMacroEngine().native_turing);
            CHECK(ch_b->payload->kepler_compute.MayWriteMemory(0x45));

            // Upload macro code and start position via ch_a and observe it via ch_b
            constexpr u32 InstrIndex = 2;
            constexpr std::array<u32, 3> MacroWords{0x11112222U, 0x33334444U, 0x55556666U};
            constexpr u32 StartSlot = 1;
            auto& m3d_a = ch_a->payload->maxwell_3d;
            m3d_a.CallMethod(system, MAXWELL3D_REG_INDEX(load_mme.instruction_ptr), InstrIndex,
                             true);
            for (const u32 word : MacroWords) {
                m3d_a.CallMethod(system, MAXWELL3D_REG_INDEX(load_mme.instruction), word, true);
            }
            m3d_a.CallMethod(system, MAXWELL3D_REG_INDEX(load_mme.start_address_ptr), StartSlot,
                             true);
            m3d_a.CallMethod(system, MAXWELL3D_REG_INDEX(load_mme.start_address), InstrIndex, true);

            const auto& m3d_b_engine = ch_b->payload->maxwell_3d.GetNativeMacroEngine();
            CHECK(m3d_b_engine.native_code[InstrIndex * 3 + 0] == MacroWords[0]);
            CHECK(m3d_b_engine.native_code[InstrIndex * 3 + 1] == MacroWords[1]);
            CHECK(m3d_b_engine.native_code[InstrIndex * 3 + 2] == MacroWords[2]);
            CHECK(ch_b->payload->maxwell_3d.GetNativeMacroPositions()[StartSlot] == InstrIndex);
        }

        gpu->NotifyShutdown();
        gpu.reset();
    }

    SECTION("Consecutive Switch 2 sessions isolate NativeMacroContext across shutdown") {
        std::weak_ptr<Tegra::NativeMacroContext> session1_ctx;
        constexpr u32 InstrIndex = 4;
        constexpr u32 StartSlot = 3;

        {
            system.Initialize();
            REQUIRE(ResolveAndApplyProfile(system, sw2_main_1, Sw2Tid1).resolution ==
                    Core::PlatformResolution::ConfirmedSwitch2);
            system.Kernel().Initialize();

            auto host1x = std::make_unique<Tegra::Host1x::Host1x>(system);
            std::optional<Tegra::GPU> gpu;
            VideoCore::CreateGPU(gpu, window, system);
            REQUIRE(gpu.has_value());

            {
                auto ch1 = CreateSessionChannel(*gpu, *host1x, Sw2Tid1);
                session1_ctx = gpu->GetNativeMacroContext();
                REQUIRE_FALSE(session1_ctx.expired());

                auto& m3d = ch1->payload->maxwell_3d;
                m3d.CallMethod(system, MAXWELL3D_REG_INDEX(load_mme.instruction_ptr), InstrIndex,
                               true);
                m3d.CallMethod(system, MAXWELL3D_REG_INDEX(load_mme.instruction), 0xCAFEBABEU,
                               true);
                m3d.CallMethod(system, MAXWELL3D_REG_INDEX(load_mme.start_address_ptr), StartSlot,
                               true);
                m3d.CallMethod(system, MAXWELL3D_REG_INDEX(load_mme.start_address), InstrIndex,
                               true);
            }

            gpu->NotifyShutdown();
            gpu.reset();
            CHECK(session1_ctx.expired());
        }

        system.ShutdownMainProcess();
        CHECK(system.Platform().resolution == Core::PlatformResolution::DefaultSwitch1);
        CHECK_FALSE(Settings::CurrentProgramIsSwitch2());

        system.Initialize();

        {
            REQUIRE(ResolveAndApplyProfile(system, sw2_main_2, Sw2Tid2).resolution ==
                    Core::PlatformResolution::ConfirmedSwitch2);
            system.Kernel().Initialize();

            auto host1x = std::make_unique<Tegra::Host1x::Host1x>(system);
            std::optional<Tegra::GPU> gpu;
            VideoCore::CreateGPU(gpu, window, system);
            REQUIRE(gpu.has_value());

            {
                auto ch2 = CreateSessionChannel(*gpu, *host1x, Sw2Tid2);
                const auto session2_ctx = gpu->GetNativeMacroContext();
                REQUIRE(session2_ctx != nullptr);
                CHECK(ch2->payload->maxwell_3d.GetNativeMacroEngine()
                          .native_code[InstrIndex * 3] == 0);
                CHECK(ch2->payload->maxwell_3d.GetNativeMacroPositions()[StartSlot] == 0);
            }

            gpu->NotifyShutdown();
            gpu.reset();
        }
    }

    SECTION("Switch 1 session does not allocate NativeMacroContext") {
        system.Initialize();
        REQUIRE(ResolveAndApplyProfile(system, sw1_main, Sw1Tid).resolution ==
                Core::PlatformResolution::ConfirmedSwitch1);
        system.Kernel().Initialize();

        auto host1x = std::make_unique<Tegra::Host1x::Host1x>(system);
        std::optional<Tegra::GPU> gpu;
        VideoCore::CreateGPU(gpu, window, system);
        REQUIRE(gpu.has_value());

        {
            auto ch = CreateSessionChannel(*gpu, *host1x, Sw1Tid);
            CHECK(gpu->GetNativeMacroContext() == nullptr);
            CHECK_FALSE(ch->payload->maxwell_3d.GetNativeMacroEngine().native_turing);
            CHECK_FALSE(ch->payload->kepler_compute.MayWriteMemory(0x45));
        }

        gpu->NotifyShutdown();
        gpu.reset();
    }
}

namespace {

u32 MakeLegacyAddImmediate(u32 dst, u32 src_a, s32 imm, Tegra::Macro::ResultOperation result_op,
                           bool is_exit = false) {
    Tegra::Macro::Opcode op{};
    op.operation.Assign(Tegra::Macro::Operation::AddImmediate);
    op.result_operation.Assign(result_op);
    op.is_exit.Assign(is_exit ? 1U : 0U);
    op.dst.Assign(dst);
    op.src_a.Assign(src_a);
    op.immediate.Assign(imm);
    return op.raw;
}

u32 MakeLegacyRead(u32 dst, u32 src_a, s32 imm, Tegra::Macro::ResultOperation result_op,
                   bool is_exit = false) {
    Tegra::Macro::Opcode op{};
    op.operation.Assign(Tegra::Macro::Operation::Read);
    op.result_operation.Assign(result_op);
    op.is_exit.Assign(is_exit ? 1U : 0U);
    op.dst.Assign(dst);
    op.src_a.Assign(src_a);
    op.immediate.Assign(imm);
    return op.raw;
}

u32 MakeLegacyBranch(u32 src_a, s32 target_ops, Tegra::Macro::BranchCondition cond, bool annul,
                     bool is_exit = false) {
    Tegra::Macro::Opcode op{};
    op.operation.Assign(Tegra::Macro::Operation::Branch);
    op.branch_condition.Assign(cond);
    op.branch_annul.Assign(annul ? 1U : 0U);
    op.is_exit.Assign(is_exit ? 1U : 0U);
    op.src_a.Assign(src_a);
    op.immediate.Assign(target_ops);
    return op.raw;
}

std::array<u32, 3> EncodeTuringInstruction(bool end, u32 pred_mode, u32 pred_reg, u32 imm0,
                                           u32 imm1, u32 out_method0, u32 out_emit0,
                                           u32 out_method1 = 0, u32 out_emit1 = 0) {
    std::array<u32, 3> bits{};
    const auto field = [&](u32 offset, u32 count, u32 value) {
        for (u32 bit = 0; bit < count; ++bit) {
            bits[(offset + bit) / 32] |= ((value >> bit) & 1U) << ((offset + bit) % 32);
        }
    };
    field(0, 1, end ? 1U : 0U);
    field(1, 4, pred_mode);
    field(5, 5, pred_reg);
    for (u32 lane = 0; lane < 2; ++lane) {
        field(15 + lane * 36, 5, 24);
        field(20 + lane * 36, 5, 24);
        field(25 + lane * 36, 5, 24);
    }
    field(30, 16, imm0);
    field(66, 16, imm1);
    field(82, 3, out_method0);
    field(85, 4, out_emit0);
    field(89, 3, out_method1);
    field(92, 4, out_emit1);
    return {bits[2], bits[1], bits[0]};
}

} // namespace

TEST_CASE("MacroEngine enforces code-size, branch, and register-read bounds (C1)",
          "[video_core][nx2-macro-context][security]") {
    IsolatedMacroTestEnv env{"c1-bounds"};
    constexpr u64 Sw1Tid = 0x0100FFFF00000100ULL;
    const auto sw1_main = WriteLooseExeFs(env.root / "sw1_c1", Sw1Tid, false);

    DummyEmuWindow window;
    Core::System system;
    SCOPE_EXIT {
        system.ShutdownMainProcess();
    };
    system.Initialize();
    REQUIRE(ResolveAndApplyProfile(system, sw1_main, Sw1Tid).resolution ==
            Core::PlatformResolution::ConfirmedSwitch1);
    system.Kernel().Initialize();

    auto host1x = std::make_unique<Tegra::Host1x::Host1x>(system);
    std::optional<Tegra::GPU> gpu;
    VideoCore::CreateGPU(gpu, window, system);
    REQUIRE(gpu.has_value());

    {
        auto ch = CreateSessionChannel(*gpu, *host1x, Sw1Tid);
        auto& m3d = ch->payload->maxwell_3d;

        SECTION("AddCode caps uploaded macro code at MAX_CODE_SIZE") {
            Tegra::MacroEngine engine{false};
            for (std::size_t i = 0; i < Tegra::Macro::MAX_CODE_SIZE + 64; ++i) {
                engine.AddCode(0, 0x00000011U);
            }
            CHECK(engine.uploaded_macro_code[0].size() == Tegra::Macro::MAX_CODE_SIZE);
        }

        SECTION("Compile falls back safely when code exceeds MAX_CODE_SIZE") {
            Tegra::MacroEngine engine{false};
            std::vector<u32> oversized(Tegra::Macro::MAX_CODE_SIZE + 8, 0x00000011U);
            auto compiled = engine.Compile(system, m3d, oversized);
            CHECK(std::holds_alternative<Tegra::MacroInterpreterImpl>(compiled));
        }

        SECTION("Out-of-bounds branch targets exit cleanly in JIT and interpreter") {
            const std::array<std::vector<u32>, 4> programs{{
                // Negative OOB annulled branch
                {MakeLegacyBranch(0, -1000, Tegra::Macro::BranchCondition::Zero, true)},
                // Positive OOB annulled branch beyond MAX_CODE_SIZE
                {MakeLegacyBranch(0, 0x1FFFF, Tegra::Macro::BranchCondition::Zero, true)},
                // Non-annulled delay-slot OOB branch with trailing exit on last instruction
                {
                    MakeLegacyBranch(0, 0x1FFFF, Tegra::Macro::BranchCondition::Zero, false),
                    MakeLegacyAddImmediate(0, 0, 0, Tegra::Macro::ResultOperation::Move, true),
                },
                // Non-annulled negative OOB branch on final instruction
                {MakeLegacyBranch(0, -500, Tegra::Macro::BranchCondition::Zero, false)},
            }};

            const std::array<u32, 1> params{0U};
            for (const bool interpreted : {false, true}) {
                for (std::size_t idx = 0; idx < programs.size(); ++idx) {
                    Tegra::MacroEngine engine{interpreted};
                    for (const u32 word : programs[idx]) {
                        engine.AddCode(static_cast<u32>(idx), word);
                    }
                    engine.Execute(system, m3d, static_cast<u32>(idx), params);
                }
            }
        }

        SECTION("Register Read bounds-checks against NUM_REGS and returns 0 when out of bounds") {
            constexpr u32 OutScratchIndex = 10;
            constexpr u32 InScratchIndex = 11;
            const u32 out_method =
                static_cast<u32>(MAXWELL3D_REG_INDEX(shadow_scratch)) + OutScratchIndex;
            const u32 in_method =
                static_cast<u32>(MAXWELL3D_REG_INDEX(shadow_scratch)) + InScratchIndex;

            const std::array<u32, 2> read_macro{
                MakeLegacyAddImmediate(2, 0, static_cast<s32>(out_method),
                                       Tegra::Macro::ResultOperation::MoveAndSetMethod, true),
                MakeLegacyRead(2, 1, 0, Tegra::Macro::ResultOperation::MoveAndSend, false),
            };

            for (const bool interpreted : {false, true}) {
                Tegra::MacroEngine engine{interpreted};
                for (const u32 word : read_macro) {
                    engine.AddCode(0, word);
                }

                // In-bounds read returns the register value
                m3d.regs.shadow_scratch[InScratchIndex] = 0x12345678U;
                m3d.regs.shadow_scratch[OutScratchIndex] = 0U;
                const std::array<u32, 1> in_bounds_param{in_method};
                engine.Execute(system, m3d, 0, in_bounds_param);
                CHECK(m3d.regs.shadow_scratch[OutScratchIndex] == 0x12345678U);

                // Out-of-bounds read (>= NUM_REGS) returns 0 instead of reading host memory
                m3d.regs.shadow_scratch[OutScratchIndex] = 0xDEADBEEFU;
                const std::array<u32, 1> oob_param{0x00100000U};
                engine.Execute(system, m3d, 0, oob_param);
                CHECK(m3d.regs.shadow_scratch[OutScratchIndex] == 0U);

                // Wrap-around 0xFFFFFFFF index also returns 0
                m3d.regs.shadow_scratch[OutScratchIndex] = 0xCAFEBABEU;
                const std::array<u32, 1> wrap_param{0xFFFFFFFFU};
                engine.Execute(system, m3d, 0, wrap_param);
                CHECK(m3d.regs.shadow_scratch[OutScratchIndex] == 0U);
            }
        }
    }

    gpu->NotifyShutdown();
    gpu.reset();
}

TEST_CASE("HLE GPU macros validate parameters, indices, stride, and clear size (C2)",
          "[video_core][nx2-macro-context][security]") {
    IsolatedMacroTestEnv env{"c2-hle"};
    constexpr u64 Sw1Tid = 0x0100FFFF00000200ULL;
    const auto sw1_main = WriteLooseExeFs(env.root / "sw1_c2", Sw1Tid, false);

    DummyEmuWindow window;
    Core::System system;
    SCOPE_EXIT {
        system.ShutdownMainProcess();
    };
    system.Initialize();
    REQUIRE(ResolveAndApplyProfile(system, sw1_main, Sw1Tid).resolution ==
            Core::PlatformResolution::ConfirmedSwitch1);
    system.Kernel().Initialize();

    auto host1x = std::make_unique<Tegra::Host1x::Host1x>(system);
    std::optional<Tegra::GPU> gpu;
    VideoCore::CreateGPU(gpu, window, system);
    REQUIRE(gpu.has_value());

    {
        auto ch = CreateSessionChannel(*gpu, *host1x, Sw1Tid);
        auto& m3d = ch->payload->maxwell_3d;

        SECTION("Short or empty parameter spans return safely across all HLE handlers") {
            const std::span<const u32> empty{};
            const std::array<u32, 4> four_words{0, 0, 0, 0};
            const std::array<u32, 5> five_words{0, 0, 0, 0, 0};

            Tegra::HLE_DrawArraysIndirect{false}.Execute(system, m3d, empty, 0);
            Tegra::HLE_DrawArraysIndirect{true}.Execute(system, m3d, four_words, 0);
            Tegra::HLE_DrawArraysIndirect{false}.Fallback(system, m3d, four_words);
            Tegra::HLE_DrawIndexedIndirect{false}.Execute(system, m3d, empty, 0);
            Tegra::HLE_DrawIndexedIndirect{true}.Execute(system, m3d, five_words, 0);
            Tegra::HLE_DrawIndexedIndirect{false}.Fallback(system, m3d, five_words);
            Tegra::HLE_MultiLayerClear{}.Execute(system, m3d, empty, 0);
            Tegra::HLE_MultiDrawIndexedIndirectCount{}.Execute(system, m3d, four_words, 0);
            Tegra::HLE_MultiDrawIndexedIndirectCount{}.Fallback(system, m3d, four_words);
            Tegra::HLE_DrawIndirectByteCount{}.Execute(system, m3d, empty, 0);
            Tegra::HLE_DrawIndirectByteCount{}.Fallback(system, m3d, std::span{four_words}.first(2));
            Tegra::HLE_C713C83D8F63CCF3{}.Execute(system, m3d, empty, 0);
            Tegra::HLE_D7333D26E0A93EDE{}.Execute(system, m3d, empty, 0);
            Tegra::HLE_BindShader{}.Execute(system, m3d, four_words, 0);
            Tegra::HLE_SetRasterBoundingBox{}.Execute(system, m3d, empty, 0);
            Tegra::HLE_ClearConstBuffer{0x7000}.Execute(system, m3d, std::span{four_words}.first(2), 0);
            Tegra::HLE_ClearMemory{}.Execute(system, m3d, std::span{four_words}.first(2), 0);
            Tegra::HLE_TransformFeedbackSetup{}.Execute(system, m3d, std::span{four_words}.first(1), 0);
        }

        SECTION("HLE_D7333D26E0A93EDE rejects out-of-bounds and wrapping shadow_scratch indices") {
            Tegra::HLE_D7333D26E0A93EDE handler{};
            m3d.regs.const_buffer.size = 0x55AAU;
            m3d.regs.shadow_scratch[42] = 0x11223344U;
            m3d.regs.shadow_scratch[47] = 0x7788U;

            const std::array<u32, 1> oob_idx{209U}; // 47 + 209 == 256 == shadow_scratch.size()
            handler.Execute(system, m3d, oob_idx, 0);
            CHECK(m3d.regs.const_buffer.size == 0x55AAU);

            const std::array<u32, 1> wrap_idx{0xFFFFFFD1U}; // wraps to 0 in u32 if unchecked
            handler.Execute(system, m3d, wrap_idx, 0);
            CHECK(m3d.regs.const_buffer.size == 0x55AAU);

            const std::array<u32, 1> valid_idx{0U};
            handler.Execute(system, m3d, valid_idx, 0);
            CHECK(m3d.regs.const_buffer.size == 0x7788U);
        }

        SECTION("HLE_MultiLayerClear rejects out-of-bounds RT index and HLE_BindShader rejects OOB pipeline") {
            Maxwell3D::Regs::ClearSurface bad_clear{};
            bad_clear.RT.Assign(15U); // >= NumRenderTargets (8)
            m3d.regs.clear_surface.raw = 0x1234U;
            const std::array<u32, 1> bad_clear_param{bad_clear.raw};
            Tegra::HLE_MultiLayerClear{}.Execute(system, m3d, bad_clear_param, 0);
            CHECK(m3d.regs.clear_surface.raw == 0x1234U);

            m3d.regs.const_buffer.size = 0x3333U;
            const std::array<u32, 5> bad_pipeline{6U, 1U, 0x100U, 0U, 0x200U};
            Tegra::HLE_BindShader{}.Execute(system, m3d, bad_pipeline, 0);
            CHECK(m3d.regs.const_buffer.size == 0x3333U);
        }

        SECTION("HLE_MultiDrawIndexedIndirectCount::Fallback stops before OOB or index overflow") {
            Tegra::HLE_MultiDrawIndexedIndirectCount handler{};
            // Quads (9) forces fallback; only 5 header words exist, zero indirect payloads
            const std::array<u32, 5> truncated{0U, 100U, 9U, 0U, 100U};
            handler.Fallback(system, m3d, truncated);

            // Huge start_indirect + huge padding would overflow u32 base calculation
            const std::array<u32, 5> overflow_params{0x10000000U, 0x10000005U, 9U, 0xFFFFFFFFU, 5U};
            handler.Fallback(system, m3d, overflow_params);
            CHECK(m3d.engine_state == Maxwell3D::EngineHint::None);
        }

        SECTION("HLE_DrawIndirectByteCount::Fallback guards against zero stride divide-by-zero") {
            Tegra::HLE_DrawIndirectByteCount handler{};
            const std::array<u32, 3> zero_stride{0U, 0U, 128U};
            handler.Fallback(system, m3d, zero_stride);
            CHECK(m3d.regs.draw_auto_stride == 0U);
        }

        SECTION("HLE_ClearMemory rejects oversized clear requests without allocating") {
            Tegra::HLE_ClearMemory handler{};
            const std::array<u32, 3> huge_clear{0U, 0U, 0xFFFFFFFFU};
            handler.Execute(system, m3d, huge_clear, 0);
            CHECK(handler.zero_memory.empty());
        }
    }

    gpu->NotifyShutdown();
    gpu.reset();
}

TEST_CASE("TuringMacroJit handles full-RAM predicated programs without buffer overflow (H0)",
          "[video_core][nx2-macro-context][security]") {
    constexpr std::size_t MaxInstructions = 0x8000 / 3;
    std::vector<u32> code;
    code.reserve(MaxInstructions * 3);

    // Instruction 0: END, set method = 0x500 (inc 0) and emit 0x1234.
    const auto instr0 = EncodeTuringInstruction(true, 0, 24, 0x0500U, 0x1234U, 5, 6);
    code.insert(code.end(), instr0.begin(), instr0.end());

    // Instruction 1: delay slot after END (predicated no-op).
    const auto instr1 = EncodeTuringInstruction(false, 1, 24, 0U, 0U, 0, 0);
    code.insert(code.end(), instr1.begin(), instr1.end());

    // Fill the remainder of 0x8000-word macro RAM with predicated instructions that emit dual
    // bodies (the exact expansion pattern that previously overflowed ARM64's 1 MiB CodeBlock).
    const auto heavy = EncodeTuringInstruction(false, 3, 24, 0x0500U, 0x5678U, 5, 6, 5, 6);
    for (std::size_t pc = 2; pc < MaxInstructions; ++pc) {
        code.insert(code.end(), heavy.begin(), heavy.end());
    }

    Tegra::TuringMacroJit jit;
    jit.Prepare(code, 1);

    std::array<u32, 0xc00> dram{};
    std::vector<u32> fifo;
    std::vector<std::pair<u32, u32>> emitted;
    const auto result = jit.Execute(
        0, fifo, dram, [](u32) { return 0U; },
        [&](u32 method, u32 value) {
            emitted.emplace_back(method, value);
            return true;
        });

    REQUIRE(result.success);
    REQUIRE(emitted.size() == 1);
    CHECK(emitted[0].first == 0x500U);
    CHECK(emitted[0].second == 0x1234U);
}
