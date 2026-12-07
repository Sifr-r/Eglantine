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

constexpr Instruction Sm86UldcU64(u32 dst_ur, u32 bank, u32 byte_off) {
    return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16), (bank << 22) | (byte_off << 6),
                    5U << 9);
}

constexpr Instruction Sm86StgUr(u32 src_reg, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x986U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    src_reg | ((imm_off & 0xff'ffffU) << 8), 0x0810a100U | ur | (4U << 9));
}

constexpr Instruction Sm86S2r(u32 dst, u32 special) {
    return MakeSm86(0x919U | (7U << 12) | ((dst & 0xffU) << 16), 0U, (special & 0xffU) << 8);
}

constexpr Instruction Sm86Hmma(u32 dst, u32 ra, u32 rb, u32 rc, bool k16) {
    return MakeSm86(0x23cU | (7U << 12) | ((dst & 0xffU) << 16) | ((ra & 0xffU) << 24), rb & 0xffU,
                    (rc & 0xffU) | (k16 ? 0x800U : 0U));
}

constexpr Instruction Sm86Ldsm(u32 dst, u32 base_reg, u32 count_bits, bool transpose,
                               std::optional<u32> uniform_reg = std::nullopt, s32 imm_offset = 0) {
    const u32 ur_bits = uniform_reg ? (*uniform_reg & 0xffU) : 0U;
    const u32 w2 = ((count_bits & 3U) << 8) | (transpose ? (1U << 14) : 0U) |
                   (uniform_reg ? (1U << 27) : 0U);
    return MakeSm86(0x83bU | (7U << 12) | ((dst & 0xffU) << 16) | ((base_reg & 0xffU) << 24),
                    ur_bits | ((static_cast<u32>(imm_offset) & 0xff'ffffU) << 8), w2);
}

constexpr Instruction Sm86Movm(u32 dst, u32 src) {
    return MakeSm86(0x23aU | (7U << 12) | ((dst & 0xffU) << 16) | ((src & 0xffU) << 24), 0U, 0U);
}

constexpr Instruction Sm86Ldgsts(u32 dst_shared_reg, u32 src_global_reg, u32 descriptor_ur,
                                 u32 enable_pred = 7U, s32 global_off = 0,
                                 s16 shared_off_qwords = 0) {
    const u32 w1 = (static_cast<u32>(global_off) & 0xfffU) |
                   (static_cast<u32>(static_cast<u16>(shared_off_qwords)) << 16);
    const u32 w2 = 0x0c101c00U | (descriptor_ur & 0x3fU) | (((enable_pred >> 3) & 1U) << 6) |
                   ((enable_pred & 7U) << 23);
    return MakeSm86(0xfaeU | (7U << 12) | ((dst_shared_reg & 0xffU) << 16) |
                        ((src_global_reg & 0xffU) << 24),
                    w1, w2);
}

constexpr Instruction Sm86Ldgdepbar() {
    return MakeSm86(0x9afU | (7U << 12), 0U, 0U);
}

constexpr Instruction Sm86Ldl(u32 dst, u32 base_reg, u32 width, s32 imm_offset = 0) {
    return MakeSm86(0x983U | (7U << 12) | ((dst & 0xffU) << 16) | ((base_reg & 0xffU) << 24),
                    (static_cast<u32>(imm_offset) & 0xff'ffffU) << 8,
                    0x00100000U | ((width & 7U) << 9));
}

constexpr Instruction Sm86Stl(u32 src_reg, u32 base_reg, u32 width, s32 imm_offset = 0) {
    return MakeSm86(0x387U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    (src_reg & 0xffU) | ((static_cast<u32>(imm_offset) & 0xff'ffffU) << 8),
                    0x00100000U | ((width & 7U) << 9));
}

constexpr Instruction Sm86Atoms64Exch(u32 dst, u32 base_reg, u32 src_reg, s32 imm_offset = 0) {
    return MakeSm86(0x38cU | (7U << 12) | ((dst & 0xffU) << 16) | ((base_reg & 0xffU) << 24),
                    (src_reg & 0xffU) | ((static_cast<u32>(imm_offset) & 0xff'ffffU) << 8),
                    (2U << 9) | (8U << 23));
}

constexpr Instruction Sm86AtomsInc(u32 dst, u32 base_reg, u32 ur = 63U, u32 stride = 0U,
                                   s32 imm_offset = 0) {
    return MakeSm86(0xf8cU | (7U << 12) | ((dst & 0xffU) << 16) | ((base_reg & 0xffU) << 24),
                    (static_cast<u32>(imm_offset) & 0xff'ffffU) << 8,
                    0x0d000000U | (ur & 0x3fU) | ((stride & 3U) << 14));
}

constexpr Instruction Sm86IsetpReg(u32 dst_p, u32 a, u32 b, u32 cmp, bool is_signed = false) {
    return MakeSm86(0x20cU | (7U << 12) | ((a & 0xffU) << 24), b,
                    ((is_signed ? 1U : 0U) << 9) | ((cmp & 7U) << 12) | ((dst_p & 7U) << 17) |
                        (7U << 20) | (7U << 23));
}

class MemTensorTestEnv final : public Shader::Environment {
public:
    explicit MemTensorTestEnv(Shader::Stage stage_, std::vector<Instruction> code_)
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
        return local_size;
    }

    u32 SharedMemorySize() const override {
        return shared_size;
    }

    std::array<u32, 3> WorkgroupSize() const override {
        return {32U, 2U, 1U};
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
    u32 local_size{128U};
    u32 shared_size{1024U};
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

std::vector<u32> CompileToSpirv(const std::vector<Instruction>& code) {
    MemTensorTestEnv env{Shader::Stage::Compute, code};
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

TEST_CASE("Native SM86 IR translates HMMA, LDSM, MOVM, LDGSTS, LDL/STL, ATOMS, and S2R",
          "[video_core][ampere][ampere-native-ir][ampere-native-mem-tensor]") {
    SECTION("HMMA K=8 and K=16 emit TensorMulAdd") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(0U, 0x3c003c00U),
            Sm86MovImm(1U, 0x3c003c00U),
            Sm86MovImm(2U, 0x3c003c00U),
            Sm86MovImm(3U, 0x3c003c00U),
            Sm86MovImm(4U, 0x3c003c00U),
            Sm86MovImm(5U, 0x3c003c00U),
            Sm86Hmma(8U, 0U, 4U, 255U, false), // K=8, C=RZ
            Sm86Hmma(10U, 0U, 4U, 8U, true),   // K=16, C=R8..R9
            Sm86MovImm(12U, 0U),
            Sm86StgUr(10U, 12U, 4U, 0U),
            Sm86Exit(),
        };
        const auto spirv = CompileToSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpGroupNonUniformShuffle));
    }

    SECTION("LDSM count 1/2/4 normal and transpose with uniform offset") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0U),
            Sm86Ldsm(8U, 2U, 0U, false),                 // count=1
            Sm86Ldsm(12U, 2U, 1U, true, 4U, 16),         // count=2, transpose, UR4, +16
            Sm86Ldsm(16U, 2U, 2U, false, std::nullopt),  // count=4
            Sm86StgUr(8U, 2U, 4U, 0U),
            Sm86StgUr(12U, 2U, 4U, 4U),
            Sm86StgUr(16U, 2U, 4U, 8U),
            Sm86Exit(),
        };
        const auto spirv = CompileToSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpGroupNonUniformShuffle));
    }

    SECTION("MOVM matrix register transpose") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(0U, 0x12345678U),
            Sm86Movm(8U, 0U),
            Sm86MovImm(2U, 0U),
            Sm86StgUr(8U, 2U, 4U, 0U),
            Sm86Exit(),
        };
        const auto spirv = CompileToSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpGroupNonUniformShuffle));
    }

    SECTION("LDGSTS and LDGDEPBAR global-to-shared async copy") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86MovImm(2U, 0U),
            Sm86MovImm(3U, 0U),
            Sm86IsetpReg(0U, 0U, 2U, 2U),
            Sm86Ldgsts(0U, 2U, 4U, 7U, 0, 0),   // enable=PT
            Sm86Ldgsts(0U, 2U, 4U, 0U, 16, 1),  // enable=P0
            Sm86Ldgsts(0U, 2U, 4U, 15U, 0, 2),  // enable=!PT (zfill)
            Sm86Ldgdepbar(),
            Sm86Exit(),
        };
        const auto spirv = CompileToSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpMemoryBarrier));
    }

    SECTION("Non-32-bit LDL and STL widths (8/16/64/128-bit)") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86MovImm(2U, 0x11223344U),
            Sm86Stl(2U, 0U, 0U, 0),   // U8
            Sm86Stl(2U, 0U, 2U, 4),   // U16
            Sm86Stl(4U, 0U, 5U, 8),   // B64 (R4..R5)
            Sm86Stl(8U, 0U, 6U, 16),  // B128 (R8..R11)
            Sm86Ldl(12U, 0U, 1U, 0),  // S8
            Sm86Ldl(13U, 0U, 3U, 4),  // S16
            Sm86Ldl(14U, 0U, 5U, 8),  // B64
            Sm86Ldl(16U, 0U, 6U, 16), // B128
            Sm86StgUr(12U, 0U, 4U, 0U),
            Sm86StgUr(14U, 0U, 4U, 4U),
            Sm86StgUr(16U, 0U, 4U, 8U),
            Sm86Exit(),
        };
        (void)CompileToSpirv(code);
    }

    SECTION("64-bit ATOMS and uniform-base 0xf8c") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86MovImm(2U, 1U),
            Sm86MovImm(3U, 2U),
            Sm86Atoms64Exch(6U, 0U, 2U, 0),
            Sm86AtomsInc(8U, 0U, 4U, 1U, 8),
            Sm86StgUr(6U, 0U, 4U, 0U),
            Sm86StgUr(8U, 0U, 4U, 4U),
            Sm86Exit(),
        };
        const auto spirv = CompileToSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicIAdd));
    }

    SECTION("Special registers 29..32 and 132") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86S2r(0U, 29U),  // NTID.X
            Sm86S2r(1U, 30U),  // NTID.Y
            Sm86S2r(2U, 31U),  // NTID.Z
            Sm86S2r(3U, 32U),  // SR_TID
            Sm86S2r(6U, 132U), // VariableRate
            Sm86MovImm(8U, 0U),
            Sm86StgUr(0U, 8U, 4U, 0U),
            Sm86StgUr(3U, 8U, 4U, 4U),
            Sm86StgUr(6U, 8U, 4U, 8U),
            Sm86Exit(),
        };
        (void)CompileToSpirv(code);
    }

    SECTION("Global RED (0x98e) UMin/SMin/UMax/SMax/And/Or/Xor and F32Add") {
        const auto make_red = [](u32 ur, u32 src, u32 type, u32 op) {
            return MakeSm86(0x98eU | (7U << 12) | (255U << 24), src,
                            (ur & 0x3fU) | ((type & 7U) << 9) | ((op & 7U) << 23));
        };
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 7U),
            make_red(4U, 2U, 0U, 1U), // UMin
            make_red(4U, 2U, 1U, 1U), // SMin
            make_red(4U, 2U, 0U, 2U), // UMax
            make_red(4U, 2U, 1U, 2U), // SMax
            make_red(4U, 2U, 0U, 5U), // And
            make_red(4U, 2U, 0U, 6U), // Or
            make_red(4U, 2U, 0U, 7U), // Xor
            make_red(4U, 2U, 3U, 0U), // F32Add
            Sm86Exit(),
        };
        const auto spirv = CompileToSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicUMin));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicSMin));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicUMax));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicSMax));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicAnd));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicOr));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicXor));
    }

    SECTION("ATOMG (0x9a8) and RED (0x98e) with UR base + GPR offset, and LDS/STS 6-bit UR base") {
        // ATOMG.E.ADD.U32 R5, [UR4 + R2], R3 (0x9a8: uniform=UR4 at 64..69, base=R2 at 24..31, src=R3 at 32..39)
        const Instruction atomg_ur_gpr =
            MakeSm86(0x9a8U | (7U << 12) | (5U << 16) | (2U << 24), 3U,
                     4U | 0x081ee140U);
        // RED.E.ADD.U32 [UR4 + R2], R3 (0x98e: uniform bit 91, base=R2 at 24..31, src=R3 at 32..39, ur=UR4)
        const Instruction red_ur_gpr =
            MakeSm86(0x98eU | (7U << 12) | (2U << 24), 3U, 4U | (1U << 27));
        // LDS R6, [R2 + UR8] with bit 38 set on UR field (0x48 in Bits(32, 8)), bit 91=1
        const Instruction lds_ur =
            MakeSm86(0x984U | (7U << 12) | (6U << 16) | (2U << 24), 0x48U, (4U << 9) | (1U << 27));
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            MakeSm86(0x882U | (7U << 12) | (8U << 16), 0U, 0U), // UMOV UR8, 0
            Sm86MovImm(2U, 16U),
            Sm86MovImm(3U, 1U),
            atomg_ur_gpr,
            red_ur_gpr,
            lds_ur,
            Sm86StgUr(5U, 2U, 4U, 0U),
            Sm86StgUr(6U, 2U, 4U, 4U),
            Sm86Exit(),
        };
        const auto spirv = CompileToSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicIAdd));
    }

    SECTION("Global RED (0x98e) F16x2 Add/Min/Max (type == 4)") {
        const auto make_red_f16x2 = [](u32 ur, u32 src, u32 op) {
            return MakeSm86(0x98eU | (7U << 12) | (255U << 24), src,
                            (ur & 0x3fU) | (4U << 9) | ((op & 7U) << 23));
        };
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86MovImm(2U, 0x3c003c00U),
            make_red_f16x2(4U, 2U, 0U), // F16x2 Add
            make_red_f16x2(4U, 2U, 1U), // F16x2 Min
            make_red_f16x2(4U, 2U, 2U), // F16x2 Max
            Sm86Exit(),
        };
        const auto spirv = CompileToSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicCompareExchange));
    }
}
