// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <spirv/unified1/spirv.hpp11>

#include "common/common_types.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/native_translate.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/frontend/maxwell/control_flow.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/shader_environment.h"

namespace {

using Shader::Ampere::Instruction;

constexpr Instruction MakeSm86(u32 w0, u32 w1, u32 w2, u32 w3 = 0U) {
    return Instruction{{w0, w1, w2, w3}};
}

constexpr Instruction Sm86Exit() {
    return MakeSm86(0x0000794dU, 0U, 0x03800000U);
}

constexpr Instruction Sm86MovImm(u32 dst, u32 imm) {
    return MakeSm86(0x802U | (7U << 12) | ((dst & 0xffU) << 16), imm, 0x00000f00U);
}

constexpr Instruction Sm86UldcU64(u32 dst_ur, u32 bank, u32 byte_off) {
    return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16), (bank << 22) | (byte_off << 6),
                    5U << 9);
}

constexpr Instruction Sm86StgUr(u32 src_reg, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x986U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    src_reg | ((imm_off & 0xff'ffffU) << 8), 0x0810a100U | ur | (4U << 9));
}

constexpr Instruction Sm86Out(u32 attr_reg, u32 val_reg) {
    return MakeSm86(0x324U | (7U << 12) | ((attr_reg & 0xffU) << 24), val_reg & 0xffU, 0U);
}

class NativeParityEnv final : public Shader::Environment {
public:
    explicit NativeParityEnv(Shader::Stage stage_, std::vector<Instruction> code_)
        : native_code{std::move(code_)} {
        stage = stage_;
        is_proprietary_driver = true;
    }

    bool IsNativeProgram() const override {
        return true;
    }

    std::span<const Instruction> NativeInstructions() const override {
        return native_code;
    }

    Shader::ProgramHeader& MutableSph() noexcept {
        return sph;
    }

    bool IsCbufStorageBufferPointer(u32 index, u32 offset) override {
        return index == 0 && offset == 0x160;
    }

    u64 ReadInstruction(u32) override {
        throw std::logic_error("Unexpected Maxwell instruction read on native path");
    }

    u32 ReadCbufValue(u32 index, u32 offset) override {
        const auto it = cbufs.find({index, offset});
        return it != cbufs.end() ? it->second : 0U;
    }

    Shader::TextureType ReadTextureType(u32) override {
        return Shader::TextureType::Color2D;
    }

    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return Shader::TexturePixelFormat::A8B8G8R8_UNORM;
    }

    bool IsTexturePixelFormatInteger(u32) override {
        return false;
    }

    u32 ReadViewportTransformState() override {
        return 1U;
    }

    u32 TextureBoundBuffer() const override {
        return 0U;
    }

    u32 LocalMemorySize() const override {
        return 0U;
    }

    u32 SharedMemorySize() const override {
        return 64U;
    }

    std::array<u32, 3> WorkgroupSize() const override {
        return {32U, 1U, 1U};
    }

    bool HasHLEMacroState() const override {
        return false;
    }

    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }

    void Dump(u64, u64) override {}

    std::map<std::pair<u32, u32>, u32> cbufs;

private:
    std::vector<Instruction> native_code;
};

class LoweredMaxwellEnv final : public Shader::Environment {
public:
    LoweredMaxwellEnv(Shader::Stage stage_, Shader::ProgramHeader sph_,
                      std::vector<u64> lowered_raw, std::map<std::pair<u32, u32>, u32> cbufs_)
        : cbufs{std::move(cbufs_)} {
        stage = stage_;
        sph = sph_;
        is_proprietary_driver = true;
        for (const u64 instruction : lowered_raw) {
            if ((lowered.size() * sizeof(u64)) % 32 == 0) {
                lowered.push_back(0ULL);
            }
            lowered.push_back(instruction);
        }
        lowered.push_back(0ULL);
    }

    bool IsNativeProgram() const override {
        return false;
    }

    bool IsCbufStorageBufferPointer(u32 index, u32 offset) override {
        return index == 0 && offset == 0x160;
    }

    u64 ReadInstruction(u32 address) override {
        const size_t index = address / sizeof(u64);
        return index < lowered.size() ? lowered[index] : 0ULL;
    }

    u32 ReadCbufValue(u32 index, u32 offset) override {
        const auto it = cbufs.find({index, offset});
        return it != cbufs.end() ? it->second : 0U;
    }

    Shader::TextureType ReadTextureType(u32) override {
        return Shader::TextureType::Color2D;
    }

    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return Shader::TexturePixelFormat::A8B8G8R8_UNORM;
    }

    bool IsTexturePixelFormatInteger(u32) override {
        return false;
    }

    u32 ReadViewportTransformState() override {
        return 1U;
    }

    u32 TextureBoundBuffer() const override {
        return 0U;
    }

    u32 LocalMemorySize() const override {
        return 0U;
    }

    u32 SharedMemorySize() const override {
        return 64U;
    }

    std::array<u32, 3> WorkgroupSize() const override {
        return {32U, 1U, 1U};
    }

    bool HasHLEMacroState() const override {
        return false;
    }

    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }

    void Dump(u64, u64) override {}

private:
    std::vector<u64> lowered;
    std::map<std::pair<u32, u32>, u32> cbufs;
};

Shader::Profile MakeTestProfile() {
    Shader::Profile profile{};
    profile.supported_spirv = 0x00010600U;
    profile.unified_descriptor_binding = true;
    profile.support_descriptor_aliasing = true;
    profile.support_int8 = true;
    profile.support_int16 = true;
    profile.support_int64 = true;
    profile.support_vote = true;
    profile.support_demote_to_helper_invocation = true;
    profile.support_fp16_denorm_preserve = true;
    profile.support_fp32_denorm_preserve = true;
    profile.support_explicit_workgroup_layout = true;
    profile.support_typeless_image_loads = true;
    profile.warp_size_potentially_larger_than_guest = false;
    return profile;
}

Shader::HostTranslateInfo MakeHostInfo() {
    Shader::HostTranslateInfo host_info{};
    host_info.support_float16 = true;
    host_info.support_int64 = true;
    host_info.support_conditional_barrier = true;
    host_info.support_snorm_render_buffer = true;
    host_info.support_viewport_index_layer = true;
    return host_info;
}

bool SpirvHasOpcode(std::span<const u32> spirv, spv::Op target) {
    if (spirv.size() < 5U || spirv[0] != spv::MagicNumber) {
        return false;
    }
    for (size_t i = 5; i < spirv.size();) {
        const u32 word = spirv[i];
        const u32 wc = word >> 16;
        const auto op = static_cast<spv::Op>(word & 0xffffU);
        if (wc == 0U || i + wc > spirv.size()) {
            break;
        }
        if (op == target) {
            return true;
        }
        i += wc;
    }
    return false;
}

struct ParityResult {
    Shader::Info native_info;
    Shader::Info lowered_info;
    std::vector<u32> native_spirv;
    std::vector<u32> lowered_spirv;
};

ParityResult RunDifferentialParity(
    Shader::Stage stage, std::vector<Instruction> code,
    Shader::Ampere::LoweringOptions lowering_opts = {},
    const std::function<void(NativeParityEnv&)>& setup_env = {}) {
    const Shader::Profile profile = MakeTestProfile();
    const Shader::HostTranslateInfo host_info = MakeHostInfo();

    NativeParityEnv native_env{stage, code};
    if (setup_env) {
        setup_env(native_env);
    }

    VideoCommon::ResetLowerToMaxwellInvocationCount();
    Shader::ObjectPool<Shader::IR::Inst> native_inst_pool;
    Shader::ObjectPool<Shader::IR::Block> native_block_pool;
    auto native_res = Shader::Ampere::TryTranslateProgram(native_inst_pool, native_block_pool,
                                                          native_env, code, host_info);
    INFO("Native fallback reason: " << native_res.fallback_reason);
    REQUIRE(native_res.program.has_value());
    CHECK(VideoCommon::LowerToMaxwellInvocationCount() == 0U);

    Shader::RuntimeInfo native_rt;
    Shader::Backend::Bindings native_bindings;
    auto native_spirv =
        Shader::Backend::SPIRV::EmitSPIRV(profile, native_rt, *native_res.program, native_bindings);
    REQUIRE(native_spirv.size() > 5U);
    CHECK(SpirvHasOpcode(native_spirv, spv::Op::OpEntryPoint));

    // Lowered Maxwell reference path
    const auto lowered = Shader::Ampere::LowerToMaxwellWith(code, 0U, lowering_opts);
    INFO("LowerToMaxwell error: " << lowered.error);
    REQUIRE(static_cast<bool>(lowered));

    LoweredMaxwellEnv lowered_env{stage, native_env.MutableSph(), lowered.instructions,
                                  native_env.cbufs};
    Shader::ObjectPool<Shader::IR::Inst> maxwell_inst_pool;
    Shader::ObjectPool<Shader::IR::Block> maxwell_block_pool;
    Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_block_pool;
    Shader::Maxwell::Flow::CFG cfg{lowered_env, flow_block_pool, 0U,
                                   stage == Shader::Stage::VertexA};
    auto maxwell_program = Shader::Maxwell::TranslateProgram(maxwell_inst_pool, maxwell_block_pool,
                                                             lowered_env, cfg, host_info);

    Shader::RuntimeInfo lowered_rt;
    Shader::Backend::Bindings lowered_bindings;
    auto lowered_spirv =
        Shader::Backend::SPIRV::EmitSPIRV(profile, lowered_rt, maxwell_program, lowered_bindings);
    REQUIRE(lowered_spirv.size() > 5U);
    CHECK(SpirvHasOpcode(lowered_spirv, spv::Op::OpEntryPoint));

    return {
        .native_info = std::move(native_res.program->info),
        .lowered_info = std::move(maxwell_program.info),
        .native_spirv = std::move(native_spirv),
        .lowered_spirv = std::move(lowered_spirv),
    };
}

} // namespace

TEST_CASE("Differential parity between LowerToMaxwell+Maxwell and Native SM86 IR",
          "[video_core][ampere][ampere-native-ir][ampere-native-parity]") {
    SECTION("Textures: TEX bound cbuf") {
        // TEX.2D R4, R0, c[0x0][0x40]
        const u32 w0 = 0xb60U | (7U << 12) | (4U << 16) | (0U << 24);
        const u32 w1 = 255U | ((0x40U / 4U) << 8) | (0U << 22) | (1U << 28) | (1U << 29);
        const u32 w2 = 255U | (0xfU << 8) | (7U << 17);
        const auto res = RunDifferentialParity(
            Shader::Stage::Fragment,
            {
                Sm86MovImm(0U, 0x3f000000U),
                Sm86MovImm(1U, 0x3f000000U),
                MakeSm86(w0, w1, w2),
                Sm86UldcU64(8U, 0U, 0x160U),
                Sm86MovImm(2U, 0U),
                Sm86StgUr(4U, 2U, 8U, 0U),
                Sm86Exit(),
            },
            {},
            [](NativeParityEnv& env) { env.MutableSph().ps.omap.target = 0x1U; });
        CHECK(res.native_info.texture_descriptors == res.lowered_info.texture_descriptors);
        CHECK(res.native_info.constant_buffer_descriptors ==
              res.lowered_info.constant_buffer_descriptors);
    }

    SECTION("Surfaces: SULD, SUST, and SUATOM") {
        // SULD.P (0xb97): w2 = 0x001e0000 | (channels << 8)
        // SUST.P (0xb9b): w2 = 0x00100000 | (channels << 8)
        // SUATOM.ADD (0x593): w2 = 0x001e0000 | (channels << 8) | (op << 20)
        const auto make_surf = [](u32 opcode, u32 dst, u32 coord, u32 data, u32 w2_base) {
            const u32 w0 = (opcode & 0xfffU) | (7U << 12) | ((dst & 0xffU) << 16) |
                           ((coord & 0xffU) << 24);
            const u32 w1 = (data & 0xffU) | ((0x40U / 4U) << 8) | (0U << 22) | (1U << 29);
            return MakeSm86(w0, w1, w2_base);
        };
        const auto res = RunDifferentialParity(
            Shader::Stage::Compute,
            {
                Sm86MovImm(0U, 0U),
                Sm86MovImm(1U, 0U),
                make_surf(0xb97U, 4U, 0U, 255U, 0x001e0f00U),  // SULD
                make_surf(0xb9bU, 255U, 0U, 4U, 0x00100f00U),  // SUST
                make_surf(0x593U, 6U, 0U, 4U, 0x001ee000U),    // SUATOM.ADD
                Sm86Exit(),
            });
        CHECK(res.native_info.image_descriptors == res.lowered_info.image_descriptors);
    }

    SECTION("Tensor & Async: HMMA, LDSM, MOVM, and LDGSTS + LDGDEPBAR") {
        const auto res = RunDifferentialParity(
            Shader::Stage::Compute,
            {
                Sm86UldcU64(4U, 0U, 0x160U),
                Sm86MovImm(0U, 0U),
                // LDGSTS R0, [R2], UR4
                MakeSm86(0xfaeU | (7U << 12) | (0U << 16) | (2U << 24), 0U,
                         0x0c101c00U | 4U | (7U << 23)),
                MakeSm86(0x9afU | (7U << 12), 0U, 0U), // LDGDEPBAR
                // LDSM R4, [R0]
                MakeSm86(0x83bU | (7U << 12) | (4U << 16) | (0U << 24), 0U, 0U),
                // MOVM R8, R4
                MakeSm86(0x23aU | (7U << 12) | (8U << 16) | (4U << 24), 0U, 0U),
                // HMMA R12, R4, R8, R12
                MakeSm86(0x23cU | (7U << 12) | (12U << 16) | (4U << 24), 8U, 12U),
                Sm86StgUr(12U, 0U, 4U, 0U),
                Sm86Exit(),
            },
            {.tensor = true, .compact_tensor = true});
        CHECK(res.native_info.storage_buffers_descriptors ==
              res.lowered_info.storage_buffers_descriptors);
        CHECK(res.native_info.uses_cooperative_matrix ==
              res.lowered_info.uses_cooperative_matrix);
    }

    SECTION("Control flow: CALL/RET and BRX jump table") {
        // 1. Subroutine CALL and RET
        const std::vector<Instruction> call_code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0U),
            // 2: MOV R9, 0x40 (link); CALL +2 (to index 6)
            MakeSm86(0x00097802U, 0x40U, 0x00000f00U),
            MakeSm86(0x00007944U, 2U * 16U, 0x03c00000U),
            // 4: STG R6; EXIT
            Sm86StgUr(6U, 2U, 4U, 0U),
            Sm86Exit(),
            // 6: subroutine: MOV R6, 7; RET
            Sm86MovImm(6U, 7U),
            MakeSm86(0x09007950U, 0xffffff80U, 0x03c3ffffU),
        };
        const auto call_res = RunDifferentialParity(Shader::Stage::Compute, call_code);
        CHECK(call_res.native_info.storage_buffers_descriptors ==
              call_res.lowered_info.storage_buffers_descriptors);

        // 2. BRX jump table (native path; LowerToMaxwell does not lower BRX)
        const std::vector<Instruction> brx_code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0U),
            MakeSm86(0x981U | (7U << 12) | (3U << 16) | (2U << 24), 4U,
                     0x081e8100U | (4U << 9)), // LDG R3
            MakeSm86(0x817U | (7U << 12) | (3U << 16) | (3U << 24), 1U,
                     7U << 23), // IMNMX R3, R3, 1, PT
            MakeSm86(0x819U | (7U << 12) | (3U << 16) | (3U << 24), 2U, 255U), // SHF.L R3, R3, 2, RZ
            MakeSm86(0xb82U | (7U << 12) | (5U << 16) | (3U << 24), (1U << 22) | (0x20U << 6),
                     4U << 9), // LDC.U32 R5, c[0x1][R3 + 0x20]
            MakeSm86(0x949U | (7U << 12) | (5U << 24), static_cast<u32>(-7 * 16),
                     0x0383ffffU),
            Sm86StgUr(2U, 2U, 4U, 0U),
            Sm86Exit(),
            Sm86StgUr(3U, 2U, 4U, 0U),
            Sm86Exit(),
        };
        NativeParityEnv brx_env{Shader::Stage::Compute, brx_code};
        brx_env.cbufs[{1U, 0x20U}] = 7U * 16U;
        brx_env.cbufs[{1U, 0x24U}] = 9U * 16U;
        VideoCommon::ResetLowerToMaxwellInvocationCount();
        Shader::ObjectPool<Shader::IR::Inst> ip;
        Shader::ObjectPool<Shader::IR::Block> bp;
        auto brx_res =
            Shader::Ampere::TryTranslateProgram(ip, bp, brx_env, brx_code, MakeHostInfo());
        INFO(brx_res.fallback_reason);
        REQUIRE(brx_res.program.has_value());
        CHECK(VideoCommon::LowerToMaxwellInvocationCount() == 0U);
    }

    SECTION("Integer ALU: IMAD.WIDE, LEA.HI, and PRMT") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0x1234U),
            Sm86MovImm(3U, 0x5678U),
            // IMAD.WIDE R6, R2, R3, R2 (0x225, wide=Bit 73, carry_out=7 at Bits 81..83, w2 base 0x07800000)
            MakeSm86(0x225U | (7U << 12) | (6U << 16) | (2U << 24), 3U,
                     0x07800000U | 2U | (1U << 9) | (7U << 17)),
            // LEA R8, R6, R7, 4 (0x211)
            MakeSm86(0x211U | (7U << 12) | (8U << 16) | (6U << 24), 7U,
                     (4U << 11) | (7U << 17)),
            // PRMT R9, R8, 0x3210, R2 (0x816)
            MakeSm86(0x816U | (7U << 12) | (9U << 16) | (8U << 24), 0x3210U, 2U),
            Sm86MovImm(10U, 0U),
            Sm86StgUr(9U, 10U, 4U, 0U),
            Sm86Exit(),
        };
        const auto res = RunDifferentialParity(Shader::Stage::Compute, code);
        CHECK(res.native_info.storage_buffers_descriptors ==
              res.lowered_info.storage_buffers_descriptors);
    }

    SECTION("Float & Half ALU: F2FP and HSET2") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0x3f800000U), // 1.0f
            Sm86MovImm(3U, 0x40000000U), // 2.0f
            // F2FP.F16.F32 R6, R2, R3 (0x23e)
            MakeSm86(0x23eU | (7U << 12) | (6U << 16) | (2U << 24), 3U, 0U),
            // HSET2.BF.LT R8, R6, R6 (0x233, w1=6, w2=lt | bf | pt)
            MakeSm86(0x233U | (7U << 12) | (8U << 16) | (6U << 24), 6U,
                     (1U << 12) | (7U << 23)),
            Sm86MovImm(10U, 0U),
            Sm86StgUr(8U, 10U, 4U, 0U),
            Sm86Exit(),
        };
        const auto res = RunDifferentialParity(Shader::Stage::Compute, code);
        CHECK(res.native_info.storage_buffers_descriptors ==
              res.lowered_info.storage_buffers_descriptors);
    }

    SECTION("Warp & Graphics: SHFL, IPA, ISBE, and Geometry EMIT/CUT") {
        // 1. Compute SHFL
        const auto shfl_res = RunDifferentialParity(
            Shader::Stage::Compute,
            {
                Sm86UldcU64(4U, 0U, 0x160U),
                Sm86MovImm(2U, 42U),
                Sm86MovImm(3U, 1U),
                // SHFL.BFLY P0, R6, R2, R3, 0x1f (0x389: mode=2 at Bits(76,2) -> 2<<12, pout=0 at Bits(81,3))
                MakeSm86(0x389U | (7U << 12) | (6U << 16) | (2U << 24), 3U,
                         0x1fU | (2U << 12)),
                Sm86MovImm(10U, 0U),
                Sm86StgUr(6U, 10U, 4U, 0U),
                Sm86Exit(),
            });
        CHECK(shfl_res.native_info.uses_subgroup_shuffles ==
              shfl_res.lowered_info.uses_subgroup_shuffles);

        // 2. Fragment IPA
        const auto ipa_res = RunDifferentialParity(
            Shader::Stage::Fragment,
            {
                // IPA R0, a[0x80]
                MakeSm86(0x326U | (7U << 12) | (0U << 16) | (255U << 24), 255U,
                         0x20U | (7U << 17)),
                Sm86Exit(),
            },
            {},
            [](NativeParityEnv& env) {
                env.MutableSph().ps.omap.target = 0x1U;
                env.MutableSph().ps.imap_generic_vector[0].x.Assign(
                    Shader::PixelImap::Perspective);
            });
        CHECK(ipa_res.native_info.loads == ipa_res.lowered_info.loads);

        // 3. Geometry ISBERD + OUT (EMIT/CUT)
        const auto geom_res = RunDifferentialParity(
            Shader::Stage::Geometry,
            {
                MakeSm86(0x34eU | (7U << 12), 0U, 0U),
                MakeSm86(0x923U | (7U << 12) | (2U << 16), 0U, 0U), // ISBERD R2
                Sm86Out(2U, 255U),
                MakeSm86(0x924U | (7U << 12) | (2U << 24), 0U, 0x8000U), // OUT.EMIT.CUT
                Sm86Exit(),
            },
            {.geometry = true},
            [](NativeParityEnv& env) {
                env.MutableSph().common3.output_topology.Assign(
                    Shader::OutputTopology::TriangleStrip);
                env.MutableSph().common4.max_output_vertices.Assign(3U);
            });
        CHECK(geom_res.native_spirv.size() > 5U);
        CHECK(geom_res.lowered_spirv.size() > 5U);
    }
}
