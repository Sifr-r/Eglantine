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

class AluIntTestEnv final : public Shader::Environment {
public:
    explicit AluIntTestEnv(std::vector<Instruction> code_) : native_code{std::move(code_)} {
        stage = Shader::Stage::Compute;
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
        return 0U;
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

std::vector<u32> TranslateAndEmitCompute(const std::vector<Instruction>& body) {
    std::vector<Instruction> code;
    code.push_back(Sm86UldcU64(4U, 0U, 0x160U));
    code.push_back(Sm86MovImm(0U, 0U));
    code.insert(code.end(), body.begin(), body.end());
    code.push_back(Sm86Exit());

    AluIntTestEnv env{code};
    Shader::ObjectPool<Shader::IR::Inst> inst_pool;
    Shader::ObjectPool<Shader::IR::Block> block_pool;
    const auto host_info = MakeHostInfo();
    auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
    INFO(res.fallback_reason);
    REQUIRE(res.program.has_value());

    const auto profile = MakeTestProfile();
    Shader::RuntimeInfo rt;
    Shader::Backend::Bindings bindings;
    const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
    REQUIRE(spirv.size() > 5U);
    CHECK(SpirvHasOpcode(spirv, spv::Op::OpEntryPoint));
    return spirv;
}

} // namespace

TEST_CASE("Native SM86 integer & bitfield ALU translation",
          "[video_core][ampere][ampere-native-ir][ampere-native-alu-int]") {

    SECTION("IMAD.WIDE, IMAD.HI, IMAD.X, and UIMAD.WIDE") {
        const std::vector<Instruction> body{
            Sm86MovImm(2U, 0x12345678U),
            Sm86MovImm(3U, 0x9abcdef0U),
            Sm86MovImm(6U, 0x10U),
            Sm86MovImm(7U, 0x20U),
            // IMAD.WIDE.S32 R8, R2, R3, R6 (0x225, signed=bit 73, cout=P0=bit 81..83)
            MakeSm86(0x225U | (7U << 12) | (8U << 16) | (2U << 24), 3U,
                     6U | (1U << 9) | (0U << 17)),
            // IMAD.WIDE.U32.IMM R10, R2, 0x100, RZ (0x825)
            MakeSm86(0x825U | (7U << 12) | (10U << 16) | (2U << 24), 0x100U, 255U | (7U << 17)),
            // IMAD.HI.U32 R12, R2, R3, R6 (0x227)
            MakeSm86(0x227U | (7U << 12) | (12U << 16) | (2U << 24), 3U, 6U | (7U << 17)),
            // IMAD.X R14, R2, R3, R6, P0 (0x224, x_mode=bit 74, cin=P0, cout=P1)
            MakeSm86(0x224U | (7U << 12) | (14U << 16) | (2U << 24), 3U,
                     6U | (1U << 10) | (1U << 17) | (0U << 23)),
            // UIMAD.WIDE UR8, UR4, 3, URZ (0x8a5)
            MakeSm86(0x8a5U | (7U << 12) | (8U << 16) | (4U << 24), 3U, 63U | (7U << 17)),
            Sm86StgUr(8U, 0U, 4U, 0U),
            Sm86StgUr(9U, 0U, 4U, 4U),
            Sm86StgUr(10U, 0U, 4U, 8U),
            Sm86StgUr(12U, 0U, 4U, 12U),
            Sm86StgUr(14U, 0U, 4U, 16U),
            Sm86StgUr(0U, 0U, 8U, 20U),
        };
        const auto spirv = TranslateAndEmitCompute(body);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpIMul));
    }

    SECTION("IADD3 complex carry with neg_a/neg_b/neg_c/x_mode and 3rd operand") {
        const std::vector<Instruction> body{
            Sm86MovImm(2U, 10U),
            Sm86MovImm(3U, 20U),
            Sm86MovImm(4U, 30U),
            // IADD3 R5, P0, P1, -R2, -R3, R4 (0x210: neg_a=bit72, neg_b=bit63, cout0=P0, cout1=P1)
            MakeSm86(0x210U | (7U << 12) | (5U << 16) | (2U << 24), 3U | (1U << 31),
                     4U | (1U << 8) | (15U << 13) | (0U << 17) | (1U << 20) | (15U << 23)),
            // IADD3.X R6, P2, R2, R3, -R4, P0, P1 (0x210: x_mode=bit74, neg_c=bit75, cin0=P0, cin1=P1)
            MakeSm86(0x210U | (7U << 12) | (6U << 16) | (2U << 24), 3U,
                     4U | (1U << 10) | (1U << 11) | (1U << 13) | (2U << 17) | (7U << 20) |
                         (0U << 23)),
            Sm86StgUr(5U, 0U, 4U, 0U),
            Sm86StgUr(6U, 0U, 4U, 4U),
        };
        TranslateAndEmitCompute(body);
    }

    SECTION("LEA.HI, ULEA carry to UP3, and LEA 0xc11") {
        const std::vector<Instruction> body{
            Sm86MovImm(2U, 0x80000001U),
            Sm86MovImm(3U, 0x00000002U),
            // LEA.HI R5, R2, 4, R3, 4 (0x811: hi=bit80, scale=4=bits75..79)
            MakeSm86(0x811U | (7U << 12) | (5U << 16) | (2U << 24), 4U,
                     3U | (4U << 11) | (1U << 16) | (7U << 17)),
            // ULEA UR6, UR4, UR4, 2, UP3 (0x291: scale=2, cout=UP3=3)
            MakeSm86(0x291U | (7U << 12) | (6U << 16) | (4U << 24), 4U,
                     63U | (2U << 11) | (3U << 17)),
            // LEA R7, R2, UR6, 1 (0xc11: form=6)
            MakeSm86(0xc11U | (7U << 12) | (7U << 16) | (2U << 24), 6U,
                     255U | (1U << 11) | (7U << 17)),
            // USEL UR8, UR6, UR4, UP3 (0x287)
            MakeSm86(0x287U | (7U << 12) | (8U << 16) | (6U << 24), 4U, 3U << 23),
            Sm86StgUr(5U, 0U, 4U, 0U),
            Sm86StgUr(7U, 0U, 8U, 4U),
        };
        TranslateAndEmitCompute(body);
    }

    SECTION("PRMT (imm, reg, uniform) and IDP2A") {
        const std::vector<Instruction> body{
            Sm86MovImm(2U, 0x11223344U),
            Sm86MovImm(3U, 0x55667788U),
            Sm86MovImm(4U, 0x7610U),
            // PRMT.IMM R5, R2, 0x9410, R3 (0x816)
            MakeSm86(0x816U | (7U << 12) | (5U << 16) | (2U << 24), 0x9410U, 3U),
            // PRMT.REG R6, R2, R4, R3 (0x216)
            MakeSm86(0x216U | (7U << 12) | (6U << 16) | (2U << 24), 4U, 3U),
            // UPRMT.IMM UR8, UR4, 0x5410, UR5 (0x896)
            MakeSm86(0x896U | (7U << 12) | (8U << 16) | (4U << 24), 0x5410U, 5U),
            // IDP2A.S8 R7, R2, R3, R5 (0x226)
            MakeSm86(0x226U | (7U << 12) | (7U << 16) | (2U << 24), 3U, 5U | (1U << 9) | (1U << 12)),
            Sm86StgUr(5U, 0U, 4U, 0U),
            Sm86StgUr(6U, 0U, 4U, 4U),
            Sm86StgUr(7U, 0U, 8U, 8U),
        };
        const auto spirv = TranslateAndEmitCompute(body);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpBitFieldUExtract));
        CHECK(spirv.size() > 5U);
    }

    SECTION("SHF clamp/64-bit, form-2, 0xc19, and USHF 0x499") {
        const std::vector<Instruction> body{
            Sm86MovImm(2U, 0x12345678U),
            Sm86MovImm(3U, 0x9abcdef0U),
            Sm86MovImm(4U, 40U),
            Sm86UmovImm(8U, 12U),
            // SHF.R.S32.HI R5, R2, 40, R3 (0x819: right=bit76, hi=bit80, ty=2)
            MakeSm86(0x819U | (7U << 12) | (5U << 16) | (2U << 24), 40U,
                     3U | (2U << 9) | (1U << 12) | (1U << 16)),
            // SHF.L.U64.HI R6, R2, UR8, R3 (0xc19: hi=bit80, ty=3)
            MakeSm86(0xc19U | (7U << 12) | (6U << 16) | (2U << 24), 8U,
                     3U | (3U << 9) | (1U << 16)),
            // SHF.L form-2 (0x419: c=imm, shift=R4)
            MakeSm86(0x419U | (7U << 12) | (7U << 16) | (2U << 24), 0xdeadbeefU,
                     4U | (3U << 9) | (1U << 16)),
            // USHF.L form-2 (0x499: c=imm, shift=UR8)
            MakeSm86(0x499U | (7U << 12) | (9U << 16) | (4U << 24), 0xcafebabeU,
                     8U | (3U << 9) | (1U << 16)),
            Sm86StgUr(5U, 0U, 4U, 0U),
            Sm86StgUr(6U, 0U, 4U, 4U),
            Sm86StgUr(7U, 0U, 4U, 8U),
        };
        TranslateAndEmitCompute(body);
    }

    SECTION("Uniform-operand forms: UMOV/MOV, UFLO/UBREV/UPOPC, SGXT, SEL, ISETP, LOP3, INT_MISC") {
        const std::vector<Instruction> body{
            Sm86UmovImm(6U, 0x00f00f00U),
            // UMOV UR7, UR6 (0xc82)
            MakeSm86(0xc82U | (7U << 12) | (7U << 16), 6U, 0U),
            // MOV R2, UR7 (0xc02)
            MakeSm86(0xc02U | (7U << 12) | (2U << 16), 7U, 0U),
            // UFLO.SH UR8, UR7 (0x2bd, shamt=bit74)
            MakeSm86(0x2bdU | (7U << 12) | (8U << 16), 7U, 1U << 10),
            // UBREV UR9, UR7 (0x2be)
            MakeSm86(0x2beU | (7U << 12) | (9U << 16), 7U, 0U),
            // UPOPC UR10, ~UR7 (0x2bf, inv=bit63)
            MakeSm86(0x2bfU | (7U << 12) | (10U << 16), 7U | (1U << 31), 0U),
            // SGXT.S32 R3, R2, 16 (0x81a)
            MakeSm86(0x81aU | (7U << 12) | (3U << 16) | (2U << 24), 16U, 1U << 9),
            // ISETP.LT.S32 P0, PT, R2, UR8, PT (0xc0c)
            MakeSm86(0xc0cU | (7U << 12) | (2U << 24), 8U,
                     (1U << 9) | (1U << 12) | (0U << 17) | (7U << 20) | (7U << 23)),
            // SEL R4, R2, UR9, P0 (0xc07)
            MakeSm86(0xc07U | (7U << 12) | (4U << 16) | (2U << 24), 9U, 0U << 23),
            // LOP3.LUT R5, R2, UR10, R3, 0xca (0xc12)
            MakeSm86(0xc12U | (7U << 12) | (5U << 16) | (2U << 24), 10U,
                     3U | (0xcaU << 8) | (7U << 17) | (7U << 23)),
            // IABS R6, UR8 (0xc13)
            MakeSm86(0xc13U | (7U << 12) | (6U << 16), 8U, 0U),
            // IMNMX R7, R5, UR9, P0 (0xc17)
            MakeSm86(0xc17U | (7U << 12) | (7U << 16) | (5U << 24), 9U, 0U << 23),
            // FLO.SH R8, UR7 (0xd00)
            MakeSm86(0xd00U | (7U << 12) | (8U << 16), 7U, 1U << 10),
            // POPC R9, UR7 (0xd09)
            MakeSm86(0xd09U | (7U << 12) | (9U << 16), 7U, 0U),
            Sm86StgUr(4U, 0U, 4U, 0U),
            Sm86StgUr(5U, 0U, 4U, 4U),
            Sm86StgUr(6U, 0U, 4U, 8U),
            Sm86StgUr(7U, 0U, 4U, 12U),
            Sm86StgUr(8U, 0U, 4U, 16U),
            Sm86StgUr(9U, 0U, 4U, 20U),
        };
        const auto spirv = TranslateAndEmitCompute(body);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpBitReverse));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpBitCount));
    }

    SECTION("LDC and ULDC 8/16-bit widths (U8/S8/U16/S16)") {
        const auto make_ldc = [](u32 dst, u32 bank, u32 off, u32 width) {
            return MakeSm86(0xb82U | (7U << 12) | ((dst & 0xffU) << 16) | (255U << 24),
                            (bank << 22) | (off << 6), (width & 7U) << 9);
        };
        const auto make_uldc = [](u32 dst_ur, u32 bank, u32 off, u32 width) {
            return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16),
                            (bank << 22) | (off << 6), (width & 7U) << 9);
        };
        const std::vector<Instruction> body{
            make_ldc(10U, 2U, 0x10U, 0U),  // U8
            make_ldc(11U, 2U, 0x11U, 1U),  // S8
            make_ldc(12U, 2U, 0x12U, 2U),  // U16
            make_ldc(13U, 2U, 0x14U, 3U),  // S16
            make_uldc(10U, 2U, 0x20U, 0U), // U8
            make_uldc(11U, 2U, 0x21U, 1U), // S8
            make_uldc(12U, 2U, 0x22U, 2U), // U16
            make_uldc(13U, 2U, 0x24U, 3U), // S16
            Sm86MovImm(0U, 0U),
            Sm86StgUr(10U, 0U, 4U, 0U),
            Sm86StgUr(11U, 0U, 4U, 4U),
            Sm86StgUr(12U, 0U, 4U, 8U),
            Sm86StgUr(13U, 0U, 4U, 12U),
        };
        (void)TranslateAndEmitCompute(body);
    }
}
