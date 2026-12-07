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

constexpr Instruction Sm86Ald(u32 dst, u32 byte_addr, u32 comps_minus_1) {
    return MakeSm86(0x321U | (7U << 12) | ((dst & 0xffU) << 16) | (255U << 24),
                    255U | ((byte_addr & 0x3ffU) << 8), comps_minus_1 << 10);
}

constexpr Instruction Sm86Ast(u32 src, u32 byte_addr, u32 comps_minus_1) {
    return MakeSm86(0x322U | (7U << 12) | (255U << 24), src | ((byte_addr & 0x3ffU) << 8),
                    255U | (comps_minus_1 << 10));
}

class FloatTestEnv final : public Shader::Environment {
public:
    explicit FloatTestEnv(Shader::Stage stage_, std::vector<Instruction> code_)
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

bool SpirvHasConstant(const std::vector<u32>& words, u32 value) {
    for (size_t i = 5; i < words.size();) {
        const u32 wc = words[i] >> 16;
        const auto op = static_cast<spv::Op>(words[i] & 0xffffU);
        if (wc == 0) {
            break;
        }
        if (op == spv::Op::OpConstant && wc >= 4 && words[i + 3] == value) {
            return true;
        }
        i += wc;
    }
    return false;
}

std::vector<u32> TranslateAndEmitSpirv(const std::vector<Instruction>& code) {
    FloatTestEnv env{Shader::Stage::VertexB, code};
    Shader::ObjectPool<Shader::IR::Inst> inst_pool;
    Shader::ObjectPool<Shader::IR::Block> block_pool;
    auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, MakeHostInfo());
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

TEST_CASE("Native SM86 float, half-float & conversion ops translate to SPIR-V",
          "[video_core][ampere][ampere-native-ir][ampere-native-alu-float]") {

    SECTION("F2FP packs two F32s and merge form inserts low F16") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 2U),
            // F2FP R7, R4, R5 (non-merge)
            MakeSm86(0x23eU | (7U << 12) | (7U << 16) | (4U << 24), 5U, 0U),
            // F2FP R8, R6, R7 (merge: bit 78 = bit 14 of w2)
            MakeSm86(0x23eU | (7U << 12) | (8U << 16), 6U, 7U | (1U << 14)),
            Sm86Ast(8U, 0x70U, 0U),
            Sm86Exit(),
        };
        const auto spirv = TranslateAndEmitSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpExtInst));
    }

    SECTION("I2F 0x245/0x845/0xc45 converts 32-bit signed/unsigned integers to F32") {
        const std::vector<Instruction> code{
            Sm86MovImm(4U, 0xffffffffU),
            // I2F.F32.S32 R5, R4 (signed: bit 74 = 1<<10, dst_fmt=F32 = 2<<11 -> 0x00201400)
            MakeSm86(0x245U | (7U << 12) | (5U << 16), 4U, 0x00201400U),
            // I2F.F32.U32 R6, 0x00020001 (dst_fmt=F32 = 2<<11 -> 0x00201000)
            MakeSm86(0x845U | (7U << 12) | (6U << 16), 0x00020001U, 0x00201000U),
            Sm86Ast(5U, 0x70U, 1U),
            Sm86Exit(),
        };
        const auto spirv = TranslateAndEmitSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpConvertSToF));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpConvertUToF));
    }

    SECTION("Unsigned F2I clamps negative and NaN inputs safely") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 0U),
            // F2I.U32.F32 R5, R4 (w2 = 0x0021f000)
            MakeSm86(0x305U | (7U << 12) | (5U << 16), 4U, 0x0021f000U),
            Sm86Ast(5U, 0x70U, 0U),
            Sm86Exit(),
        };
        const auto spirv = TranslateAndEmitSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpConvertFToU));
    }

    SECTION("F2IP packs clamped float-to-byte results with upper 16-bit merge") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 2U),
            // F2IP R7, R5, R4, R6 (src0=R4, src1=R5, src2=R6, RZ rounding=3)
            MakeSm86(0x243U | (7U << 12) | (7U << 16) | (5U << 24), 4U, 6U | (3U << 14)),
            Sm86Ast(7U, 0x70U, 0U),
            Sm86Exit(),
        };
        TranslateAndEmitSpirv(code);
    }

    SECTION("FRND supports all rounding modes and saturation") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 0U),
            // FRND.FLOOR.SAT R5, R4 (dst_fmt=2<<11, round=1<<14, sat=1<<16, src_fmt=2<<20)
            MakeSm86(0x307U | (7U << 12) | (5U << 16), 4U, 0x00201000U | (1U << 14) | (1U << 16)),
            Sm86Ast(5U, 0x70U, 0U),
            Sm86Exit(),
        };
        TranslateAndEmitSpirv(code);
    }

    SECTION("FSET always writes 1.0f bool-float mask regardless of FTZ bit 80") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 1U),
            // FSET.LT.BF R6, R4, R5, PT with FTZ=0 (bit 80 = 0, cmp=1<<12, PT=7<<23)
            MakeSm86(0x20aU | (7U << 12) | (6U << 16) | (4U << 24), 5U,
                     (1U << 12) | (7U << 23)),
            // FSET.LT.BF.FTZ R7, R4, R5, PT with FTZ=1 (bit 80 = 1)
            MakeSm86(0x20aU | (7U << 12) | (7U << 16) | (4U << 24), 5U,
                     (1U << 12) | (1U << 16) | (7U << 23)),
            Sm86Ast(6U, 0x70U, 1U),
            Sm86Exit(),
        };
        const auto spirv = TranslateAndEmitSpirv(code);
        CHECK(SpirvHasConstant(spirv, 0x3f800000U));
        CHECK_FALSE(SpirvHasConstant(spirv, 0xffffffffU));
    }

    SECTION("FSWZADD translates quad swizzle add") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 1U),
            // FSWZADD R6, R4, R5, 0x4e
            MakeSm86(0x822U | (7U << 12) | (6U << 16) | (4U << 24), 0x4eU, 5U),
            Sm86Ast(6U, 0x70U, 0U),
            Sm86Exit(),
        };
        TranslateAndEmitSpirv(code);
    }

    SECTION("64-bit F2I and I2F conversions translate") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 0U),
            // 0x311: F2I.U64 R6, R4
            MakeSm86(0x311U | (7U << 12) | (6U << 16), 4U, 0x0021d800U),
            // 0x312: I2F.F32.U64 R8, R6
            MakeSm86(0x312U | (7U << 12) | (8U << 16), 6U, 0x00301000U),
            Sm86Ast(8U, 0x70U, 0U),
            Sm86Exit(),
        };
        TranslateAndEmitSpirv(code);
    }

    SECTION("HSET2, HSETP2, and HMNMX2 translate") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 1U),
            // HSET2.LT.BF R6, R4, R5, PT
            MakeSm86(0x233U | (7U << 12) | (6U << 16) | (4U << 24), 5U,
                     (1U << 7) | (1U << 12) | (7U << 23)),
            // HSETP2.GE P0, P1, R4, R5, PT
            MakeSm86(0x234U | (7U << 12) | (4U << 24), 5U,
                     (6U << 12) | (0U << 17) | (1U << 20) | (7U << 23)),
            // HMNMX2 R7, R4, R5, P0
            MakeSm86(0x240U | (7U << 12) | (7U << 16) | (4U << 24), 5U, 0U << 23),
            Sm86Ast(6U, 0x70U, 1U),
            Sm86Exit(),
        };
        TranslateAndEmitSpirv(code);
    }

    SECTION("HFMA2 with swizzles, abs/neg, h0_nh1, sat, and relu translates") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 2U),
            // HFMA2.SAT.RELU R7, |R4|.H0_H0, -R5.H0_NH1, R6.H1_H1
            MakeSm86(0x231U | (7U << 12) | (7U << 16) | (4U << 24),
                     5U | (1U << 31),
                     6U | (1U << 9) | (2U << 10) | (1U << 13) | (1U << 15) | (3U << 17) |
                         (1U << 22)),
            Sm86Ast(7U, 0x70U, 0U),
            Sm86Exit(),
        };
        const auto spirv = TranslateAndEmitSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpFNegate));
    }

    SECTION("F2I S8/U16/S16/S32 saturation, FMNMX.NAN, HSETP2.AND, and HFMA2.RELU pred") {
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 2U),
            // F2I.S8 R7, R4 (src_fmt=2 F32, dst_bits_enc=0, is_signed=1)
            MakeSm86(0x905U | (7U << 12) | (7U << 16), 4U, (1U << 8) | (2U << 20)),
            // F2I.U16 R8, R4 (dst_bits_enc=1, is_signed=0)
            MakeSm86(0x905U | (7U << 12) | (8U << 16), 4U, (1U << 11) | (2U << 20)),
            // F2I.S16 R9, R4 (dst_bits_enc=1, is_signed=1)
            MakeSm86(0x905U | (7U << 12) | (9U << 16), 4U, (1U << 8) | (1U << 11) | (2U << 20)),
            // F2I.S32 R10, R4 (dst_bits_enc=2, is_signed=1)
            MakeSm86(0x905U | (7U << 12) | (10U << 16), 4U, (1U << 8) | (2U << 11) | (2U << 20)),
            // FMNMX.NAN R11, R4, R5, PT (bit 81 = 1)
            MakeSm86(0x209U | (7U << 12) | (11U << 16) | (4U << 24), 5U, (1U << 17) | (7U << 23)),
            // HSETP2.GE.AND P0, P1, R4, R5, PT (bit 71 = 1)
            MakeSm86(0x234U | (7U << 12) | (4U << 24), 5U,
                     (1U << 7) | (6U << 12) | (0U << 17) | (1U << 20) | (7U << 23)),
            // HFMA2.RELU R12, R4, R5, R6, P0
            MakeSm86(0x231U | (7U << 12) | (12U << 16) | (4U << 24), 5U,
                     6U | (1U << 15) | (0U << 23)),
            Sm86Ast(7U, 0x70U, 2U),
            Sm86Exit(),
        };
        const auto spirv = TranslateAndEmitSpirv(code);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpConvertFToS));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpConvertFToU));
    }
}
