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
#include "shader_recompiler/frontend/ampere/instruction.h"
#include "shader_recompiler/frontend/ampere/instruction.h"
#include "shader_recompiler/frontend/ampere/native_translate.h"
#include "shader_recompiler/frontend/ir/program.h"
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

constexpr Instruction Sm86Exit(u32 pred_bits = 7U, u32 extra_bits = 7U) {
    return MakeSm86(0x94dU | ((pred_bits & 0xfU) << 12), 0U,
                    0x03800000U | ((extra_bits & 0xfU) << 23));
}

constexpr Instruction Sm86Trap(u32 pred_bits = 7U) {
    return MakeSm86(0x95cU | ((pred_bits & 0xfU) << 12), 4U, 0x00300000U);
}

constexpr Instruction Sm86Kill(u32 pred_bits = 7U) {
    return MakeSm86(0x95bU | ((pred_bits & 0xfU) << 12), 0U, 0x03800000U);
}

constexpr Instruction Sm86Bra(u32 pred_bits, s32 rel_insns, u32 extra_bits = 7U) {
    const s64 rel_bytes = static_cast<s64>(rel_insns) * 16;
    const u32 low = static_cast<u32>(rel_bytes) & ~3U;
    const u32 hi = static_cast<u32>(static_cast<u64>(rel_bytes) >> 32) & 0x3ffffU;
    return MakeSm86(0x947U | ((pred_bits & 0xfU) << 12), low,
                    hi | ((extra_bits & 0xfU) << 23));
}

constexpr Instruction Sm86Call(u32 pred_bits, s32 rel_insns) {
    const s64 rel_bytes = static_cast<s64>(rel_insns) * 16;
    const u32 low = static_cast<u32>(rel_bytes);
    const u32 hi = static_cast<u32>(static_cast<u64>(rel_bytes) >> 32) & 0x3ffffU;
    return MakeSm86(0x944U | ((pred_bits & 0xfU) << 12), low, hi | 0x03c00000U);
}

constexpr Instruction Sm86Ret(u32 link_reg, u32 pred_bits = 7U) {
    return MakeSm86(0x950U | ((pred_bits & 0xfU) << 12) | ((link_reg & 0xffU) << 24), 0U,
                    0x03c00000U);
}

constexpr Instruction Sm86ImnmxImm(u32 dst, u32 src, u32 max_val) {
    return MakeSm86(0x817U | (7U << 12) | ((dst & 0xffU) << 16) | ((src & 0xffU) << 24), max_val,
                    7U << 23);
}

constexpr Instruction Sm86ShfLeftImm(u32 dst, u32 src, u32 shift) {
    return MakeSm86(0x819U | (7U << 12) | ((dst & 0xffU) << 16) | ((src & 0xffU) << 24), shift,
                    255U);
}

constexpr Instruction Sm86LdcU32(u32 dst, u32 idx_reg, u32 bank, u32 byte_off) {
    return MakeSm86(0xb82U | (7U << 12) | ((dst & 0xffU) << 16) | ((idx_reg & 0xffU) << 24),
                    ((byte_off & 0xffffU) << 6) | ((bank & 0x1fU) << 22), 4U << 9);
}

constexpr Instruction Sm86Brx(u32 src_reg, u32 self_index) {
    const s64 rel_bytes = -static_cast<s64>(self_index + 1U) * 16;
    const u32 low = static_cast<u32>(rel_bytes);
    const u32 hi = static_cast<u32>(static_cast<u64>(rel_bytes) >> 32) & 0x3ffffU;
    return MakeSm86(0x949U | (7U << 12) | ((src_reg & 0xffU) << 24), low, hi | 0x03800000U);
}

constexpr Instruction Sm86Bssy() {
    return MakeSm86(0x945U | (7U << 12), 0U, 0U);
}

constexpr Instruction Sm86Bsync() {
    return MakeSm86(0x941U | (7U << 12), 0U, 0U);
}

constexpr Instruction Sm86WarpSync() {
    return MakeSm86(0x948U | (7U << 12), 0U, 0U);
}

constexpr Instruction Sm86MovImm(u32 dst, u32 imm) {
    return MakeSm86(0x802U | (7U << 12) | ((dst & 0xffU) << 16), imm, 0U);
}

constexpr Instruction Sm86Iadd3Imm(u32 dst, u32 a, u32 imm) {
    return MakeSm86(0x810U | (7U << 12) | ((dst & 0xffU) << 16) | ((a & 0xffU) << 24), imm,
                    255U | (7U << 17) | (7U << 20));
}

constexpr Instruction Sm86IsetpReg(u32 dst_p, u32 a, u32 b, u32 cmp, bool is_signed = false) {
    return MakeSm86(0x20cU | (7U << 12) | ((a & 0xffU) << 24), b,
                    ((is_signed ? 1U : 0U) << 9) | ((cmp & 7U) << 12) | ((dst_p & 7U) << 17) |
                        (7U << 20) | (7U << 23));
}

constexpr Instruction Sm86Ald(u32 dst, u32 byte_addr, u32 comps_minus_1) {
    return MakeSm86(0x321U | (7U << 12) | ((dst & 0xffU) << 16) | (255U << 24),
                    255U | ((byte_addr & 0x3ffU) << 8), comps_minus_1 << 10);
}

constexpr Instruction Sm86Ast(u32 src, u32 byte_addr, u32 comps_minus_1) {
    return MakeSm86(0x322U | (7U << 12) | (255U << 24), src | ((byte_addr & 0x3ffU) << 8),
                    255U | (comps_minus_1 << 10));
}

constexpr Instruction Sm86Ipa(u32 dst, u32 attr_index) {
    return MakeSm86(0x326U | (7U << 12) | ((dst & 0xffU) << 16) | (255U << 24), 255U,
                    (attr_index & 0xffU) | (7U << 17));
}

constexpr Instruction Sm86UldcU64(u32 dst_ur, u32 bank, u32 byte_off) {
    return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16), (bank << 22) | (byte_off << 6),
                    5U << 9);
}

constexpr Instruction Sm86LdgUr(u32 dst, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x981U | (7U << 12) | ((dst & 0xffU) << 16) | ((base_reg & 0xffU) << 24),
                    (ur & 0x3fU) | ((imm_off & 0xff'ffffU) << 8), 0x081e8100U | (4U << 9));
}

constexpr Instruction Sm86StgUr(u32 src_reg, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x986U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    src_reg | ((imm_off & 0xff'ffffU) << 8), 0x0810a100U | ur | (4U << 9));
}

class CfgTestEnv final : public Shader::Environment {
public:
    explicit CfgTestEnv(Shader::Stage stage_, std::vector<Instruction> code_)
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
};

Shader::Profile MakeTestProfile() {
    Shader::Profile p;
    p.supported_spirv = 0x00010600U;
    p.unified_descriptor_binding = true;
    p.support_int8 = true;
    p.support_int16 = true;
    p.support_int64 = true;
    p.support_vote = true;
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

std::vector<u32> CompileToSpirv(CfgTestEnv& env) {
    const Shader::Profile profile = MakeTestProfile();
    const Shader::HostTranslateInfo host_info = MakeHostInfo();
    Shader::ObjectPool<Shader::IR::Inst> inst_pool;
    Shader::ObjectPool<Shader::IR::Block> block_pool;
    auto res =
        Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, env.native_code, host_info);
    INFO(res.fallback_reason);
    REQUIRE(res.program.has_value());

    Shader::RuntimeInfo rt;
    Shader::Backend::Bindings bindings;
    auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
    REQUIRE(spirv.size() > 5U);
    CHECK(SpirvHasOpcode(spirv, spv::Op::OpEntryPoint));
    return spirv;
}

} // namespace

TEST_CASE("Native SM86 CFG structurizer handles CALL/RET, BRX, loops, irreducible CF, and EXIT/KILL",
          "[video_core][ampere][ampere-native-ir][ampere-native-cfg]") {

    SECTION("Subroutine CALL and RET with predicated CALL.REL.NOINC") {
        // 0: ALD R4, [a[0x80]]
        // 1: MOV R2, 0
        // 2: ISETP P0, R4 == R2
        // 3: @P0 CALL.REL.NOINC +1 (skip BRA at 4 -> 5)
        // 4: BRA +1 (jump to 6)
        // 5: MOV R4, 1
        // 6: CALL +2 (subroutine at 9)
        // 7: AST [a[0x70]], R4
        // 8: EXIT
        // 9: IADD3 R4, R4, 10, RZ
        // 10: RET R20
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 0U),
            Sm86MovImm(2U, 0U),
            Sm86IsetpReg(0U, 4U, 2U, 2U),
            Sm86Call(0U, 1),
            Sm86Bra(7U, 1),
            Sm86MovImm(4U, 1U),
            Sm86Call(7U, 2),
            Sm86Ast(4U, 0x70U, 0U),
            Sm86Exit(),
            Sm86Iadd3Imm(4U, 4U, 10U),
            Sm86Ret(20U),
        };
        CfgTestEnv env{Shader::Stage::VertexB, code};
        CompileToSpirv(env);
    }

    SECTION("BRX jump table resolved in native 16-byte PC space") {
        // 0: ULDC.U64 UR4, c[0x0][0x160]
        // 1: MOV R2, 0
        // 2: LDG.E R3, [UR4 + R2]
        // 3: IMNMX R3, R3, 2, PT
        // 4: SHF.L R3, R3, 2, RZ
        // 5: LDC.U32 R5, c[0x1][R3 + 0x20]
        // 6: BRX R5 (-7*16 = 0 base)
        // 7: MOV R6, 10
        // 8: BRA +3 (-> 12)
        // 9: MOV R6, 20
        // 10: BRA +1 (-> 12)
        // 11: MOV R6, 30
        // 12: STG.E [UR4 + R2], R6
        // 13: EXIT
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0U),
            Sm86LdgUr(3U, 2U, 4U, 0U),
            Sm86ImnmxImm(3U, 3U, 2U),
            Sm86ShfLeftImm(3U, 3U, 2U),
            Sm86LdcU32(5U, 3U, 1U, 0x20U),
            Sm86Brx(5U, 6U),
            Sm86MovImm(6U, 10U),
            Sm86Bra(7U, 3),
            Sm86MovImm(6U, 20U),
            Sm86Bra(7U, 1),
            Sm86MovImm(6U, 30U),
            Sm86StgUr(6U, 2U, 4U, 0U),
            Sm86Exit(),
        };
        CfgTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{1U, 0x20U}] = 7U * 16U;
        env.cbufs[{1U, 0x24U}] = 9U * 16U;
        env.cbufs[{1U, 0x28U}] = 11U * 16U;
        const auto spirv = CompileToSpirv(env);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpSelectionMerge));
    }

    SECTION("BRX jump table with signed IMNMX, LEA offset, and MOV forwarding") {
        // 0: ULDC.U64 UR4, c[0x0][0x160]
        // 1: MOV R2, 0
        // 2: LDG.E R3, [UR4 + R2]
        // 3: IMNMX.S32 R3, R3, 1, PT
        // 4: MOV R7, R3
        // 5: LEA R3, R7.SHL(2), 0x10
        // 6: LDC.U32 R5, c[0x1][R3 + 0x10]
        // 7: BRX R5 (-8*16 = 0 base)
        // 8: MOV R6, 10
        // 9: BRA +2 (-> 12)
        // 10: MOV R6, 20
        // 11: BRA +0 (-> 12)
        // 12: STG.E [UR4 + R2], R6
        // 13: EXIT
        const Instruction imnmx_s32 =
            MakeSm86(0x817U | (7U << 12) | (3U << 16) | (3U << 24), 1U,
                     (1U << 9) | (7U << 23) | (0x380U << 12));
        const Instruction mov_r7_r3 =
            MakeSm86(0x202U | (7U << 12) | (7U << 16), 3U, 0U);
        const Instruction lea_scale2_off =
            MakeSm86(0x811U | (7U << 12) | (3U << 16) | (7U << 24), 0x10U, 2U << 11);
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0U),
            Sm86LdgUr(3U, 2U, 4U, 0U),
            imnmx_s32,
            mov_r7_r3,
            lea_scale2_off,
            Sm86LdcU32(5U, 3U, 1U, 0x10U),
            Sm86Brx(5U, 7U),
            Sm86MovImm(6U, 10U),
            Sm86Bra(7U, 2),
            Sm86MovImm(6U, 20U),
            Sm86Bra(7U, 0),
            Sm86StgUr(6U, 2U, 4U, 0U),
            Sm86Exit(),
        };
        CfgTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{1U, 0x20U}] = 8U * 16U;
        env.cbufs[{1U, 0x24U}] = 10U * 16U;
        const auto spirv = CompileToSpirv(env);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpSelectionMerge));
    }

    SECTION("Mid-body unconditional continue and nested continue") {
        // Outer loop [2..12]:
        // 0: MOV R2, 0
        // 1: MOV R3, 4
        // 2: IADD3 R2, R2, 1, RZ       (outer header)
        // 3: ISETP P0, R2 < R3
        // 4: @!P0 BRA +7 (-> 12 exit)
        // 5: MOV R4, 0                 (inner loop header)
        // 6: IADD3 R4, R4, 1, RZ
        // 7: ISETP P1, R4 < R3
        // 8: @P1 BRA -7 (-> 2 mid-body/nested continue to outer header!)
        // 9: IADD3 R2, R2, 1, RZ
        // 10: BRA -9 (-> 2 unconditional continue)
        // 11: MOV R5, 1
        // 12: EXIT
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0U),
            Sm86MovImm(3U, 4U),
            Sm86Iadd3Imm(2U, 2U, 1U),
            Sm86IsetpReg(0U, 2U, 3U, 1U),
            Sm86Bra(8U, 7),
            Sm86MovImm(4U, 0U),
            Sm86Iadd3Imm(4U, 4U, 1U),
            Sm86IsetpReg(1U, 4U, 3U, 1U),
            Sm86Bra(1U, -7),
            Sm86Iadd3Imm(2U, 2U, 1U),
            Sm86Bra(7U, -9),
            Sm86MovImm(5U, 1U),
            Sm86Exit(),
        };
        CfgTestEnv env{Shader::Stage::Compute, code};
        const auto spirv = CompileToSpirv(env);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpLoopMerge));
    }

    SECTION("Irreducible CFG with cross-region jump and reconvergence no-ops") {
        // 0: BSSY
        // 1: MOV R2, 0
        // 2: MOV R3, 1
        // 3: ISETP P0, R2 == R3
        // 4: @P0 BRA +3 (-> 8, middle of second region)
        // 5: IADD3 R2, R2, 1, RZ
        // 6: ISETP P1, R2 < R3
        // 7: @P1 BRA +2 (-> 10)
        // 8: IADD3 R2, R2, 2, RZ       (target from 4)
        // 9: @P0 BRA -5 (-> 5, cross-edge back into first region -> irreducible!)
        // 10: BSYNC
        // 11: WARPSYNC
        // 12: EXIT
        const std::vector<Instruction> code{
            Sm86Bssy(),
            Sm86MovImm(2U, 0U),
            Sm86MovImm(3U, 1U),
            Sm86IsetpReg(0U, 2U, 3U, 2U),
            Sm86Bra(0U, 3),
            Sm86Iadd3Imm(2U, 2U, 1U),
            Sm86IsetpReg(1U, 2U, 3U, 1U),
            Sm86Bra(1U, 2),
            Sm86Iadd3Imm(2U, 2U, 2U),
            Sm86Bra(0U, -5),
            Sm86Bsync(),
            Sm86WarpSync(),
            Sm86Exit(),
        };
        CfgTestEnv env{Shader::Stage::Compute, code};
        CompileToSpirv(env);
    }

    SECTION("Fragment shader with dual-predicated BRA, predicated early EXIT, and KILL coalescing") {
        // 0: IPA R0, 0x20
        // 1: MOV R3, 0
        // 2: ISETP P0, R0 == R3
        // 3: @P0 KILL
        // 4: ISETP P1, R0 < R3
        // 5: @P1 EXIT
        // 6: @P0 && @P1 BRA +1 (-> 8)
        // 7: TRAP
        // 8: EXIT
        const std::vector<Instruction> code{
            Sm86Ipa(0U, 0x20U),
            Sm86MovImm(3U, 0U),
            Sm86IsetpReg(0U, 0U, 3U, 2U),
            Sm86Kill(0U),
            Sm86IsetpReg(1U, 0U, 3U, 1U),
            Sm86Exit(1U),
            Sm86Bra(0U, 1, 1U),
            Sm86Trap(7U),
            Sm86Exit(),
        };
        CfgTestEnv env{Shader::Stage::Fragment, code};
        env.MutableSph().ps.omap.target = 0x1U;
        env.MutableSph().ps.imap_generic_vector[0].x.Assign(Shader::PixelImap::Perspective);
        const auto spirv = CompileToSpirv(env);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpDemoteToHelperInvocation));
    }

    SECTION("UBRX (0x958) jump table with 6-bit uniform source register") {
        // 0: ULDC.U64 UR4, c[0x0][0x160]
        // 1: MOV R2, 0
        // 2: LDG.E R3, [UR4 + R2]
        // 3: IMNMX.S32 R3, R3, 1, PT
        // 4: R2UR UR8, R3
        // 5: ULEA UR8, UR8.SHL(2), 0x10
        // 6: ULDC.U32 UR10, c[0x1][UR8 + 0x10]
        // 7: UBRX UR10 (with upper bit 30 set: 0x4a in Bits(24,8), -8*16 = 0 base)
        // 8: MOV R6, 10
        // 9: BRA +2 (-> 12)
        // 10: MOV R6, 20
        // 11: BRA +0 (-> 12)
        // 12: STG.E [UR4 + R2], R6
        // 13: EXIT
        const Instruction imnmx_s32 =
            MakeSm86(0x817U | (7U << 12) | (3U << 16) | (3U << 24), 1U,
                     (1U << 9) | (7U << 23) | (0x380U << 12));
        const Instruction r2ur =
            MakeSm86(0x3c2U | (7U << 12) | (8U << 16) | (3U << 24), 0U, 0x000e0000U);
        const Instruction ulea_scale2_off =
            MakeSm86(0x891U | (7U << 12) | (8U << 16) | (8U << 24), 0x10U, 2U << 11);
        const Instruction uldc_tbl =
            MakeSm86(0xabbU | (7U << 12) | (10U << 16) | (8U << 24), (1U << 22) | (0x10U << 6),
                     4U << 9);
        const s64 rel = -8 * 16;
        const u64 raw_rel = static_cast<u64>(rel) & ((u64{1} << 50) - 1);
        const Instruction ubrx =
            MakeSm86(0x958U | (7U << 12) | (0x4aU << 24), static_cast<u32>(raw_rel),
                     (static_cast<u32>(raw_rel >> 32) & 0x3ffffU) | 0x0b800000U);
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0U),
            Sm86LdgUr(3U, 2U, 4U, 0U),
            imnmx_s32,
            r2ur,
            ulea_scale2_off,
            uldc_tbl,
            ubrx,
            Sm86MovImm(6U, 10U),
            Sm86Bra(7U, 2),
            Sm86MovImm(6U, 20U),
            Sm86Bra(7U, 0),
            Sm86StgUr(6U, 2U, 4U, 0U),
            Sm86Exit(),
        };
        CfgTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{1U, 0x20U}] = 8U * 16U;
        env.cbufs[{1U, 0x24U}] = 10U * 16U;
        const auto spirv = CompileToSpirv(env);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpSelectionMerge));
    }
}
