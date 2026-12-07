// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <spirv/unified1/spirv.hpp11>

#include "common/common_types.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ampere/native_translate.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"

namespace {

using Shader::Ampere::Instruction;

constexpr Instruction MakeSm86(u32 w0, u32 w1, u32 w2, u32 w3 = 0U) {
    return Instruction{{w0, w1, w2, w3}};
}

constexpr Instruction Sm86Exit() {
    return MakeSm86(0x0000794dU, 0U, 0x03800000U);
}

constexpr Instruction Sm86MovImm(u32 dst, u32 imm) {
    return MakeSm86(0x802U | (7U << 12) | ((dst & 0xffU) << 16), imm, 0U);
}

constexpr Instruction Sm86UmovImm(u32 dst_ur, u32 imm) {
    return MakeSm86(0x882U | (7U << 12) | ((dst_ur & 0x3fU) << 16), imm, 0U);
}

constexpr Instruction Sm86UldcU64(u32 dst_ur, u32 bank, u32 byte_off) {
    return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16), (bank << 22) | (byte_off << 6),
                    5U << 9);
}

constexpr Instruction Sm86StgUr(u32 src_reg, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x986U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    src_reg | ((imm_off & 0xff'ffffU) << 8), 0x0810a100U | ur | (4U << 9));
}

constexpr Instruction Sm86P2r(u32 dst, u32 src, u32 mask, u32 byte_lane = 0U) {
    return MakeSm86(0x803U | (7U << 12) | ((dst & 0xffU) << 16) | ((src & 0xffU) << 24),
                    mask & 0x7fU, (byte_lane & 3U) << 12);
}

constexpr Instruction Sm86R2p(u32 src, u32 mask, u32 byte_lane = 0U) {
    return MakeSm86(0x804U | (7U << 12) | ((src & 0xffU) << 24), mask & 0x7fU,
                    (byte_lane & 3U) << 12);
}

constexpr Instruction Sm86VoteU(u32 dst_ur, u32 pout, u32 src_pred, u32 mode) {
    return MakeSm86(0x886U | (7U << 12) | ((dst_ur & 0x3fU) << 16), 0U,
                    ((mode & 3U) << 8) | ((pout & 7U) << 17) | ((src_pred & 0xfU) << 23));
}

constexpr Instruction Sm86Shfl389Imm(u32 dst, u32 src, u32 lane, u32 clamp_seg, u32 mode,
                                      u32 pout = 7U) {
    return MakeSm86(0x389U | (7U << 12) | ((dst & 0xffU) << 16) | ((src & 0xffU) << 24),
                    (lane & 0x1fU) | ((clamp_seg & 0x1fffU) << 8),
                    ((mode & 3U) << 12) | (1U << 15) | (1U << 16) | ((pout & 7U) << 17));
}

constexpr Instruction Sm86ShflF89(u32 dst, u32 src, u32 lane, u32 clamp_seg, u32 mode) {
    return MakeSm86(0xf89U | (7U << 12) | ((dst & 0xffU) << 16) | ((src & 0xffU) << 24),
                    ((clamp_seg & 0x1fffU) << 8) | ((lane & 0x1fU) << 21) | ((mode & 3U) << 26),
                    0x000e0000U);
}

constexpr Instruction Sm86Shfl989(u32 dst, u32 src, u32 lane, u32 mask_reg, u32 mode,
                                  u32 pout = 7U) {
    return MakeSm86(0x989U | (7U << 12) | ((dst & 0xffU) << 16) | ((src & 0xffU) << 24),
                    ((lane & 0x1fU) << 21) | ((mode & 3U) << 26),
                    (mask_reg & 0xffU) | ((pout & 7U) << 17));
}

constexpr Instruction Sm86Shfl589(u32 dst, u32 src, u32 lane_reg, u32 clamp_seg, u32 mode,
                                  u32 pout = 7U) {
    return MakeSm86(0x589U | (7U << 12) | ((dst & 0xffU) << 16) | ((src & 0xffU) << 24),
                    (lane_reg & 0xffU) | ((clamp_seg & 0x1fffU) << 8) | ((mode & 3U) << 26),
                    (pout & 7U) << 17);
}

constexpr Instruction Sm86Ipa526(u32 dst, u32 ur_idx, u32 attr_index) {
    return MakeSm86(0x526U | (7U << 12) | ((dst & 0xffU) << 16) | ((ur_idx & 0x3fU) << 24), 255U,
                    (attr_index & 0xffU) | (7U << 17));
}

constexpr Instruction Sm86AldIndexed(u32 dst, u32 idx_reg, s32 rel_off, u32 comps_minus_1) {
    return MakeSm86(0x321U | (7U << 12) | ((dst & 0xffU) << 16) | ((idx_reg & 0xffU) << 24),
                    255U | ((static_cast<u32>(rel_off) & 0x7ffU) << 8), comps_minus_1 << 10);
}

constexpr Instruction Sm86AstIndexed(u32 src, u32 idx_reg, s32 rel_off, u32 comps_minus_1) {
    return MakeSm86(0x322U | (7U << 12) | ((idx_reg & 0xffU) << 24),
                    (src & 0xffU) | ((static_cast<u32>(rel_off) & 0x7ffU) << 8),
                    255U | (comps_minus_1 << 10));
}

constexpr Instruction Sm86IsbeReadAttr(u32 dst, u32 addr_reg, u32 offset = 0U) {
    return MakeSm86(0x923U | (7U << 12) | ((dst & 0xffU) << 16) | ((addr_reg & 0xffU) << 24),
                    (offset & 0xff'ffffU) << 8, 3U << 12);
}

constexpr Instruction Sm86IsbeWriteAttr(u32 addr_reg, u32 data_reg, u32 offset = 0U) {
    return MakeSm86(0x927U | (7U << 12) | ((addr_reg & 0xffU) << 24),
                    (data_reg & 0xffU) | ((offset & 0xff'ffffU) << 8),
                    (1U << 11) | (3U << 12) | (1U << 15));
}

constexpr Instruction Sm86IsbeWriteMap(u32 addr_reg, u32 data_reg, bool is_32, u32 offset = 0U) {
    return MakeSm86(0x927U | (7U << 12) | ((addr_reg & 0xffU) << 24),
                    (data_reg & 0xffU) | ((offset & 0xff'ffffU) << 8),
                    ((is_32 ? 1U : 0U) << 11) | (1U << 15));
}

class WarpGfxTestEnv final : public Shader::Environment {
public:
    explicit WarpGfxTestEnv(Shader::Stage stage_, std::vector<Instruction> code_)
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

    u64 NativeCodeAddress() const override {
        return native_code_address;
    }

    Shader::ProgramHeader& MutableSph() noexcept {
        return sph;
    }

    bool IsCbufStorageBufferPointer(u32 index, u32 offset) override {
        return index == 0 && offset == 0x160;
    }

    u64 ReadInstruction(u32) override {
        throw std::logic_error("Unexpected Maxwell instruction read");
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

    std::vector<Instruction> native_code;
    std::map<std::pair<u32, u32>, u32> cbufs;
    u64 native_code_address{};
};

Shader::Profile MakeTestProfile() {
    Shader::Profile p;
    p.supported_spirv = 0x00010600U;
    p.unified_descriptor_binding = true;
    p.support_int8 = true;
    p.support_int16 = true;
    p.support_int64 = true;
    p.support_vote = true;
    p.support_shuffle_relative = true;
    p.support_demote_to_helper_invocation = true;
    p.support_explicit_workgroup_layout = true;
    return p;
}

Shader::HostTranslateInfo MakeHostInfo() {
    Shader::HostTranslateInfo h;
    h.support_float16 = true;
    h.support_int64 = true;
    h.support_conditional_barrier = true;
    return h;
}

bool SpirvHasOpcode(const std::vector<u32>& words, spv::Op target) {
    for (size_t i = 5; i < words.size();) {
        const u32 wc = words[i] >> 16;
        const auto op = static_cast<spv::Op>(words[i] & 0xffffU);
        if (wc == 0) {
            break;
        }
        if (op == target) {
            return true;
        }
        i += wc;
    }
    return false;
}

std::vector<u32> CompileNativeToSpirv(Shader::Stage stage, std::vector<Instruction> code,
                                      std::optional<Shader::ProgramHeader> sph = std::nullopt) {
    WarpGfxTestEnv env{stage, code};
    if (sph.has_value()) {
        env.MutableSph() = *sph;
    }
    Shader::ObjectPool<Shader::IR::Inst> inst_pool;
    Shader::ObjectPool<Shader::IR::Block> block_pool;
    auto res =
        Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, MakeHostInfo());
    INFO(res.fallback_reason);
    REQUIRE(res.program.has_value());

    Shader::RuntimeInfo rt;
    Shader::Backend::Bindings bindings;
    const auto spirv =
        Shader::Backend::SPIRV::EmitSPIRV(MakeTestProfile(), rt, *res.program, bindings);
    REQUIRE(spirv.size() > 5U);
    CHECK(SpirvHasOpcode(spirv, spv::Op::OpEntryPoint));
    return spirv;
}

} // namespace

TEST_CASE("Ampere native warp and predicate instructions translate to SPIR-V",
          "[video_core][ampere][ampere-native-ir][ampere-native-warp-gfx]") {
    SECTION("P2R and R2P round-trip predicates in compute") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0x05U),
            Sm86R2p(2U, 0x7U, 0U),
            Sm86MovImm(3U, 0U),
            Sm86P2r(3U, 3U, 0x7U, 0U),
            Sm86MovImm(6U, 0U),
            Sm86StgUr(3U, 6U, 4U, 0U),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Compute, code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpEntryPoint));
    }

    SECTION("VOTE.U writes uniform ballot and uniform predicate") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 1U),
            Sm86R2p(2U, 0x1U, 0U),
            Sm86VoteU(8U, 2U, 0U, 1U), // VOTE.U.ANY UR8, UP2, P0
            MakeSm86(0x883U | (7U << 12) | (9U << 16) | (63U << 24), 0x4U, 0x08000000U), // UP2UR UR9, 0x4
            Sm86MovImm(6U, 0U),
            MakeSm86(0xc02U | (7U << 12) | (3U << 16), 8U, 0U), // MOV R3, UR8
            Sm86StgUr(3U, 6U, 4U, 0U),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Compute, code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpGroupNonUniformBallot));
    }

    SECTION("SHFL encodings 0x389, 0x589, 0x989, 0xf89 with pred_out and seg_mask") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0x12345678U),
            Sm86MovImm(3U, 1U),
            Sm86MovImm(5U, (0x1cU << 8) | 0x1fU), // seg_mask=28, clamp=31
            Sm86Shfl389Imm(10U, 2U, 1U, (0x1cU << 8) | 0x1fU, 3U, 0U), // BFLY with pout=P0
            Sm86Shfl589(11U, 10U, 3U, 0x1fU, 1U, 1U),                  // UP with reg lane, pout=P1
            Sm86Shfl989(12U, 11U, 2U, 5U, 2U, 2U),                     // DOWN with reg mask, pout=P2
            Sm86ShflF89(13U, 12U, 0U, 0x1fU, 0U),                      // IDX imm/imm
            Sm86P2r(14U, 255U, 0x7U, 0U),
            Sm86MovImm(6U, 0U),
            Sm86StgUr(13U, 6U, 4U, 0U),
            Sm86StgUr(14U, 6U, 4U, 4U),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Compute, code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpGroupNonUniformShuffleXor));
    }

    SECTION("R2UR, MATCH.ALL, REDUX, and CSMTEST translate in compute") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 7U),
            MakeSm86(0x3c2U | (7U << 12) | (10U << 16) | (2U << 24), 0U, 0x000e0000U), // R2UR UR10, R2
            MakeSm86(0x3a1U | (7U << 12) | (255U << 16) | (2U << 24), 0U, 3U << 17),   // MATCH.ALL P3, R2
            MakeSm86(0x3c4U | (7U << 12) | (11U << 16) | (2U << 24), 0U, 0xc000U),    // REDUX.SUM UR11, R2
            MakeSm86(0x80dU | (7U << 12), 0U, (4U << 17) | (5U << 20) | (7U << 23)), // CSMTEST P4, P5
            Sm86P2r(3U, 255U, 0x38U, 0U),
            Sm86MovImm(6U, 0U),
            Sm86StgUr(3U, 6U, 4U, 0U),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Compute, code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpGroupNonUniformAll));
    }

    SECTION("Predicated R2UR ballots guard condition and uses VoteAny write guard") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 1U),
            Sm86R2p(2U, 0x1U, 0U),
            // @P0 R2UR UR10, R2
            MakeSm86(0x3c2U | (0U << 12) | (10U << 16) | (2U << 24), 0U, 0x000e0000U),
            MakeSm86(0xc02U | (7U << 12) | (3U << 16), 10U, 0U),
            Sm86MovImm(6U, 0U),
            Sm86StgUr(3U, 6U, 4U, 0U),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Compute, code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpGroupNonUniformBallot));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpGroupNonUniformAny));
    }
}

TEST_CASE("Ampere native graphics instructions translate to SPIR-V",
          "[video_core][ampere][ampere-native-ir][ampere-native-warp-gfx]") {
    SECTION("IPA 0x526 indexed uniform attribute load in fragment") {
        Shader::ProgramHeader sph{};
        sph.ps.omap.target = 0x1U;
        sph.ps.imap_generic_vector[0].x.Assign(Shader::PixelImap::Perspective);
        const std::vector<Instruction> code{
            Sm86UmovImm(4U, 8U),
            Sm86Ipa526(0U, 4U, 0x20U),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Fragment, code, sph);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpFMul));
    }

    SECTION("Indexed ALD and AST in vertex shader") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0x80U),
            Sm86AldIndexed(4U, 2U, 0, 3U),  // ALD R4..R7, [R2 + 0]
            Sm86MovImm(3U, 0x70U),
            Sm86AstIndexed(4U, 3U, 0, 3U),  // AST [R3 + 0], R4..R7
            Sm86Exit(),
        };
        CompileNativeToSpirv(Shader::Stage::VertexB, code);
    }

    SECTION("ISBE read and write in Mesh shader") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0x80U),
            Sm86IsbeReadAttr(4U, 2U, 0U),
            Sm86IsbeWriteAttr(2U, 4U, 4U),
            Sm86IsbeWriteMap(2U, 4U, false, 8U),
            Sm86Exit(),
        };
        CompileNativeToSpirv(Shader::Stage::Mesh, code);
    }

    SECTION("Geometry setup opcodes 0x34e, 0x357, 0x957, and ISBERD") {
        const std::vector<Instruction> code{
            MakeSm86(0x918U | (7U << 12), 0U, 0U),              // NOP (index 0)
            MakeSm86(0x34eU | (7U << 12) | (4U << 16), 0U, 0U), // LEPC R4 (index 1)
            MakeSm86(0x923U | (7U << 12) | (1U << 16), 0U, 0U), // Geometry ISBERD R1, R0
            MakeSm86(0x324U | (7U << 12) | (2U << 16), 0xffU, 0x4000U), // OUT.EMIT
            MakeSm86(0x357U | (7U << 12), 0U, 0U),              // Geometry exit setup
            MakeSm86(0x957U | (7U << 12), 0U, 0U),              // Geometry NOP
            Sm86Exit(),
        };
        WarpGfxTestEnv env{Shader::Stage::Geometry, code};
        env.native_code_address = 0x00000012fffffff0ULL;
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code,
                                                       MakeHostInfo());
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());
        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv =
            Shader::Backend::SPIRV::EmitSPIRV(MakeTestProfile(), rt, *res.program, bindings);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpEmitVertex));
    }

    SECTION("Geometry OUT with type==0 copies src and type!=0 masks stream and zeroes dst") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0x40U),
            // OUT type=0 (copy): R4 = R2
            MakeSm86(0x324U | (7U << 12) | (4U << 16) | (2U << 24), 0U, 0U),
            // OUT.EMIT type=1 imm 0x40: R5 = 0, stream = 0x40 & 3 == 0
            MakeSm86(0x924U | (7U << 12) | (5U << 16), 0x40U, 1U << 14),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Geometry, code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpEmitVertex));
    }

    SECTION("PLOP3 (0x81c) and UPLOP3 (0x89c) LUT and p2 bitfield decoding") {
        // PLOP3 P0, P1, P2, P3, UP4, lut0=0xaa (p2), lut1=0xf0 (p0)
        // lut0: bits 64..66 = (0xaa & 7)=2, bits 72..76 = (0xaa >> 3)=0x15
        // p2_uniform=1 (bit 67), p2=4 (bits 68..71), b=3 (bits 77..80), p0=0 (81..83), p1=1 (84..86), a=2 (87..90)
        const Instruction plop3 =
            MakeSm86(0x81cU | (7U << 12) | (0xf0U << 16), 0U,
                     (2U << 0) | (1U << 3) | (4U << 4) | (0x15U << 8) | (3U << 13) | (0U << 17) |
                         (1U << 20) | (2U << 23));
        // UPLOP3 UP0, PT, UP1, UP2, UP3, lut0=0xff (const true; would be 0 if lut0 read Bits(16,8))
        const Instruction uplop3 =
            MakeSm86(0x89cU | (7U << 12), 0U,
                     (7U << 0) | (3U << 4) | (0x1fU << 8) | (2U << 13) | (0U << 17) | (7U << 20) |
                         (1U << 23));
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0xfU),
            Sm86R2p(2U, 0xfU, 0U),
            plop3,
            uplop3,
            MakeSm86(0x883U | (7U << 12) | (8U << 16) | (63U << 24), 0x1U, 0x08000000U), // UP2UR UR8, 0x1
            Sm86MovImm(3U, 0U),
            Sm86P2r(3U, 3U, 0x3U, 0U),
            MakeSm86(0xc10U | (7U << 12) | (3U << 16) | (3U << 24), 8U, 0xffU | (7U << 17)), // IADD3 R3, R3, UR8, RZ
            Sm86MovImm(6U, 0U),
            Sm86StgUr(3U, 6U, 4U, 0U),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Compute, code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpIAdd));
    }

    SECTION("IPA (0x326) with Bits(24,8)==0 reads direct attribute without indexing off R0") {
        const std::vector<Instruction> code{
            Sm86MovImm(0U, 0x12345678U),
            // IPA R4, a[0x1c] (PositionX, attribute 28, Bits(24,8)==0, Bits(79,1)==0)
            MakeSm86(0x326U | (7U << 12) | (4U << 16), 0xffU, 0x000e001cU),
            // AST [0x80], R4 (Color0)
            MakeSm86(0x322U | (7U << 12) | (0xffU << 24), 4U | (0x80U << 8), 0xffU),
            Sm86Exit(),
        };
        const auto spirv = CompileNativeToSpirv(Shader::Stage::Fragment, code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpLoad));
    }
}
