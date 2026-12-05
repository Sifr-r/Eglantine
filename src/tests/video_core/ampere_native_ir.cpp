// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>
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
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/native_translate.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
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
    return MakeSm86(0x802U | (7U << 12) | ((dst & 0xffU) << 16), imm, 0U);
}

constexpr Instruction Sm86UldcU64(u32 dst_ur, u32 bank, u32 byte_off) {
    return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16), (bank << 22) | (byte_off << 6),
                    5U << 9);
}

constexpr Instruction Sm86Uiadd3Imm(u32 dst_ur, u32 a_ur, u32 imm) {
    // 0x890: UIADD3 dst_ur, a_ur, imm, URZ
    return MakeSm86(0x890U | (7U << 12) | ((dst_ur & 0x3fU) << 16) | ((a_ur & 0x3fU) << 24), imm,
                    63U | (7U << 17) | (7U << 20));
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

constexpr Instruction Sm86Kill(u32 pred_bits) {
    return MakeSm86(0x95bU | ((pred_bits & 0xfU) << 12), 0U, 0U);
}

constexpr Instruction Sm86LdgUr(u32 dst, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x981U | (7U << 12) | ((dst & 0xffU) << 16) | ((base_reg & 0xffU) << 24),
                    (ur & 0x3fU) | ((imm_off & 0xff'ffffU) << 8), 0x081e8100U | (4U << 9));
}

constexpr Instruction Sm86StgUr(u32 src_reg, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x986U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    src_reg | ((imm_off & 0xff'ffffU) << 8), 0x0810a100U | ur | (4U << 9));
}

constexpr Instruction Sm86StsB32(u32 src_reg, u32 base_reg, u32 imm_off = 0U) {
    return MakeSm86(0x388U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    src_reg | ((imm_off & 0xff'ffffU) << 8), 4U << 9);
}

constexpr Instruction Sm86AtomsCas(u32 dst, u32 base_reg, u32 cmp_reg, u32 new_reg, u32 op = 0U) {
    return MakeSm86(0x38dU | (7U << 12) | ((dst & 0xffU) << 16) | ((base_reg & 0xffU) << 24),
                    cmp_reg, new_reg | (op << 23));
}

constexpr Instruction Sm86BarSync() {
    return MakeSm86(0xb1dU | (7U << 12), 0U, 0U);
}

constexpr Instruction Sm86IsetpReg(u32 dst_p, u32 a, u32 b, u32 cmp, bool is_signed = false) {
    // ISETP dst_p, PT, a, b, PT
    return MakeSm86(0x20cU | (7U << 12) | ((a & 0xffU) << 24), b,
                    ((is_signed ? 1U : 0U) << 9) | ((cmp & 7U) << 12) | ((dst_p & 7U) << 17) |
                        (7U << 20) | (7U << 23));
}

constexpr Instruction Sm86Bra(u32 pred_bits, s32 rel_insns) {
    const s64 rel_bytes = static_cast<s64>(rel_insns) * 16;
    const u32 low = static_cast<u32>(rel_bytes) & ~3U;
    const u32 hi = static_cast<u32>(static_cast<u64>(rel_bytes) >> 32) & 0x3ffffU;
    return MakeSm86(0x947U | ((pred_bits & 0xfU) << 12), low, hi | (7U << 23));
}

class NativeTestEnv final : public Shader::Environment {
public:
    explicit NativeTestEnv(Shader::Stage stage_, std::vector<Instruction> code_)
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
        return shared_size;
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
    u32 shared_size{64U};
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

} // namespace

TEST_CASE("Native SM86 IR compiles Vertex, Fragment, and Compute without LowerToMaxwell",
          "[video_core][ampere][ampere-native-ir]") {
    VideoCommon::ResetLowerToMaxwellInvocationCount();
    const Shader::Profile profile = MakeTestProfile();
    const Shader::HostTranslateInfo host_info = MakeHostInfo();

    SECTION("Vertex shader ALD -> FADD -> AST translates directly to SPIR-V") {
        // ALD R4..R7, [a[0x80]] (Generic0X..W), FADD R4, R4, R4, AST [a[0x70]] (PositionX..W), EXIT
        const std::vector<Instruction> code{
            Sm86Ald(4U, 0x80U, 3U),
            MakeSm86(0x221U | (7U << 12) | (4U << 16) | (4U << 24), 4U, 0U), // FADD R4, R4, R4
            Sm86Ast(4U, 0x70U, 3U),
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::VertexB, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());
        CHECK(VideoCommon::LowerToMaxwellInvocationCount() == 0U);

        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpEntryPoint));
    }

    SECTION("Fragment shader IPA -> predicated KILL -> FragColor0 translates directly to SPIR-V") {
        const std::vector<Instruction> code{
            Sm86Ipa(0U, 0x20U), // Generic0X -> R0
            Sm86MovImm(3U, 0U),
            Sm86IsetpReg(0U, 0U, 3U, 2U), // P0 = (R0 == 0)
            Sm86Kill(0U),                  // @P0 KILL
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::Fragment, code};
        env.MutableSph().ps.omap.target = 0x1U;
        env.MutableSph().ps.imap_generic_vector[0].x.Assign(Shader::PixelImap::Perspective);
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());
        CHECK(VideoCommon::LowerToMaxwellInvocationCount() == 0U);

        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpDemoteToHelperInvocation));
    }

    SECTION("Compute shader with UR/ULDC/UIADD3, LDG/STG, STS, ATOMS.CAS, and BAR.SYNC") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            Sm86Uiadd3Imm(6U, 4U, 0U),
            Sm86Uiadd3Imm(7U, 5U, 0U),
            Sm86MovImm(2U, 0U),
            Sm86LdgUr(8U, 2U, 6U, 0U),
            Sm86StsB32(8U, 2U, 0U),
            Sm86BarSync(),
            Sm86MovImm(9U, 1U),
            Sm86AtomsCas(10U, 2U, 8U, 9U, 0U),
            Sm86StgUr(10U, 2U, 6U, 4U),
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::Compute, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());
        CHECK(VideoCommon::LowerToMaxwellInvocationCount() == 0U);
        CHECK_FALSE(res.program->info.storage_buffers_descriptors.empty());

        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicCompareExchange));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpControlBarrier));
    }

    SECTION("Structured If and natural Loop via BRA/ISETP") {
        // R2 = 0; R3 = 4; Loop: R2 += 1; ISETP P0, R2 < R3; @P0 BRA -3; EXIT
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0U),
            Sm86MovImm(3U, 4U),
            MakeSm86(0x810U | (7U << 12) | (2U << 16) | (2U << 24), 1U, 255U | (7U << 17) | (7U << 20)),
            Sm86IsetpReg(0U, 2U, 3U, 1U, false),
            Sm86Bra(0U, -3),
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::Compute, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());

        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpLoopMerge));
    }

    SECTION("Unsupported SM86 opcode cleanly reports fallback reason") {
        const std::vector<Instruction> code{
            MakeSm86(0xdeadU & 0xfffU | (7U << 12), 0U, 0U),
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::Compute, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        CHECK_FALSE(res.program.has_value());
        CHECK(res.fallback_offset == 0U);
        CHECK(res.fallback_opcode == (0xdeadU & 0xfffU));
        CHECK_FALSE(res.fallback_reason.empty());
    }

    SECTION("Default-on switches for Direct SM86 and Native Ampere IR") {
        Vulkan::SetDirectSm86EnabledOverride(std::nullopt);
        Shader::Ampere::SetNativeAmpereIrEnabledOverride(std::nullopt);
        if (std::getenv("EDEN_NX2_NATIVE_IR") == nullptr) {
            CHECK(Shader::Ampere::IsNativeAmpereIrEnabled());
        }
#ifdef EGLANTINE_ENABLE_RUST_AMP_SPIRV
        if (std::getenv("EDEN_NX2_DIRECT_SM86") == nullptr) {
            CHECK(Vulkan::IsDirectSm86Enabled());
        }
#endif
    }

    SECTION("SMAA fullscreen-triangle VS pattern (IMAD.MOV 0x424, FFMA 0x423, FADD 0x621)") {
        // Exact instruction words from MKW Pass 118 VS (d6afea00578a9864)
        const std::vector<Instruction> code{
            MakeSm86(0xff007321U, 0x0002fcffU, 0x00000000U, 0x000e2200U),
            MakeSm86(0xff057424U, 0x40000000U, 0x078e00ffU, 0x000fe400U),
            MakeSm86(0xff067424U, 0x3f800000U, 0x078e00ffU, 0x000fe200U),
            MakeSm86(0x0000780cU, 0x00000002U, 0x03f05070U, 0x041fe400U),
            MakeSm86(0x0000780cU, 0x00000001U, 0x03f25070U, 0x000fe400U),
            MakeSm86(0xff007808U, 0x40000000U, 0x00000000U, 0x000fe400U),
            MakeSm86(0xff017808U, 0x40000000U, 0x00800000U, 0x000fc400U),
            MakeSm86(0x000a7202U, 0x00000000U, 0x00000f00U, 0x000fe200U),
            MakeSm86(0x00047423U, 0xbf800000U, 0x00010005U, 0x040fe200U),
            MakeSm86(0x00087621U, 0x06000000U, 0x00010000U, 0x000fe200U),
            MakeSm86(0x010b7621U, 0x06000100U, 0x00010000U, 0x040fe200U),
            MakeSm86(0x00097202U, 0x00000001U, 0x00000f00U, 0x000fe200U),
            MakeSm86(0x01057423U, 0x3f800000U, 0x00010805U, 0x000fe200U),
            MakeSm86(0xff007322U, 0x00008000U, 0x000004ffU, 0x000fe800U),
            MakeSm86(0xff007322U, 0x00009008U, 0x00000cffU, 0x000fe800U),
            MakeSm86(0xff007322U, 0x00007004U, 0x000008ffU, 0x000fe200U),
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::VertexB, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());
        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
    }

    SECTION("Negative float/int immediates and MUFU/IPA/SHF fixes") {
        // Negative float imm (-1.0f = 0xbf800000) in FADD 0x821, FMUL 0x820, FSEL 0x808, FSETP 0x80b
        // Negative int imm (-1 = 0xffffffff) in IADD3 0x810 and LEA 0x811
        // MUFU.COS (0x308 op=0) and MUFU.SQRT (0x308 op=8) reading bits(32, 8)
        // SHF.R.U32.HI (0x819) with bit 80 set
        const std::vector<Instruction> code{
            Sm86Ald(2U, 0x80U, 0U),
            MakeSm86(0x821U | (7U << 12) | (3U << 16) | (2U << 24), 0xbf800000U, 0U),
            MakeSm86(0x820U | (7U << 12) | (4U << 16) | (3U << 24), 0xbf800000U, 4U << 20),
            MakeSm86(0x808U | (7U << 12) | (5U << 16) | (4U << 24), 0xbf800000U, 7U << 23),
            MakeSm86(0x80bU | (7U << 12) | (5U << 24), 0xbf800000U,
                     (2U << 12) | (0U << 17) | (7U << 20) | (7U << 23)),
            MakeSm86(0x810U | (7U << 12) | (6U << 16) | (255U << 24), 0xffffffffU,
                     255U | (7U << 17) | (7U << 20)),
            MakeSm86(0x811U | (7U << 12) | (7U << 16) | (6U << 24), 0xffffffffU, 7U << 17),
            MakeSm86(0x308U | (7U << 12) | (8U << 16), 5U, 0U),
            MakeSm86(0x308U | (7U << 12) | (9U << 16), 8U, 8U << 10),
            MakeSm86(0x819U | (7U << 12) | (10U << 16) | (6U << 24), 4U,
                     7U | (3U << 9) | (1U << 12) | (1U << 16)),
            Sm86Ast(8U, 0x70U, 0U),
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::VertexB, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());
        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpExtInst));
    }

    SECTION("IPA 0x326 multiplies perspective generic attribute by PositionW") {
        const std::vector<Instruction> code{
            Sm86Ipa(0U, 0x20U), // Generic0X
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::Fragment, code};
        env.MutableSph().ps.omap.target = 0x1U;
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());
        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpFMul));
    }

    SECTION("LDG 0x981 reads uniform register from Bits(32, 6)") {
        const std::vector<Instruction> code{
            Sm86UldcU64(4U, 0U, 0x160U),
            MakeSm86(0xff017981U, 0x00002c04U, 0x0c1ee900U, 0x000ea800U),
            Sm86StsB32(1U, 255U, 0U),
            Sm86Exit(),
        };
        NativeTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x160U}] = 0x10000000U;
        env.cbufs[{0U, 0x164U}] = 0x00000001U;
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());
        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
    }

    SECTION("Nested if inside loop targeting its own merge does not break enclosing loop") {
        // Loop [5..14): outer if @P1 BRA 11 contains inner @P2 BRA 11 (same merge PC, NOT loop_end 14).
        const auto add1 = [](u32 reg) {
            return MakeSm86(0x810U | (7U << 12) | ((reg & 0xffU) << 16) | ((reg & 0xffU) << 24),
                            1U, 255U | (7U << 17) | (7U << 20));
        };
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0U),               // 0: R2 = 0
            Sm86MovImm(3U, 4U),               // 1: R3 = 4
            Sm86MovImm(4U, 0U),               // 2: R4 = 0
            Sm86MovImm(5U, 2U),               // 3: R5 = 2
            Sm86MovImm(6U, 3U),               // 4: R6 = 3
            add1(2U),                         // 5: loop header: R2 += 1
            Sm86IsetpReg(1U, 2U, 5U, 1U),     // 6: P1 = (R2 < 2)
            Sm86Bra(1U, 3),                   // 7: @P1 BRA 11 (outer if merge)
            Sm86IsetpReg(2U, 2U, 6U, 1U),     // 8: P2 = (R2 < 3)
            Sm86Bra(2U, 1),                   // 9: @P2 BRA 11 (inner if targeting outer if's merge)
            add1(4U),                         // 10: R4 += 1
            add1(4U),                         // 11: after outer if (still inside loop)
            Sm86IsetpReg(0U, 2U, 3U, 1U),     // 12: P0 = (R2 < 4)
            Sm86Bra(0U, -9),                  // 13: @P0 BRA 5 (loop tail, loop_end = 14)
            Sm86StsB32(4U, 255U, 0U),         // 14: store R4
            Sm86Exit(),                       // 15: EXIT
        };
        NativeTestEnv env{Shader::Stage::Compute, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());

        size_t num_loops = 0;
        size_t num_breaks = 0;
        size_t num_ifs = 0;
        for (const auto& node : res.program->syntax_list) {
            if (node.type == Shader::IR::AbstractSyntaxNode::Type::Loop) {
                ++num_loops;
            } else if (node.type == Shader::IR::AbstractSyntaxNode::Type::Break) {
                ++num_breaks;
            } else if (node.type == Shader::IR::AbstractSyntaxNode::Type::If) {
                ++num_ifs;
            }
        }
        CHECK(num_loops == 1U);
        // Only the loop tail at idx 13 emits a Break; idx 9 must emit a nested If instead.
        CHECK(num_breaks == 1U);
        CHECK(num_ifs == 2U);

        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpLoopMerge));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpSelectionMerge));
    }

    SECTION("Mid-body conditional continue lowers to structured skip-if rather than inverted break") {
        // Loop [4..10): @P1 BRA 4 at idx 6 is a mid-body conditional continue; @P0 BRA 4 at idx 9 is tail.
        const auto add1 = [](u32 reg) {
            return MakeSm86(0x810U | (7U << 12) | ((reg & 0xffU) << 16) | ((reg & 0xffU) << 24),
                            1U, 255U | (7U << 17) | (7U << 20));
        };
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0U),           // 0: R2 = 0
            Sm86MovImm(3U, 4U),           // 1: R3 = 4
            Sm86MovImm(4U, 0U),           // 2: R4 = 0
            Sm86MovImm(5U, 2U),           // 3: R5 = 2
            add1(2U),                     // 4: loop header: R2 += 1
            Sm86IsetpReg(1U, 2U, 5U, 1U), // 5: P1 = (R2 < 2)
            Sm86Bra(1U, -3),              // 6: @P1 BRA 4 (mid-body conditional continue)
            add1(4U),                     // 7: R4 += 1 (skipped on continue)
            Sm86IsetpReg(0U, 2U, 3U, 1U), // 8: P0 = (R2 < 4)
            Sm86Bra(0U, -6),              // 9: @P0 BRA 4 (loop tail, loop_end = 10)
            Sm86StsB32(4U, 255U, 0U),     // 10: store R4
            Sm86Exit(),                   // 11: EXIT
        };
        NativeTestEnv env{Shader::Stage::Compute, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        INFO(res.fallback_reason);
        REQUIRE(res.program.has_value());

        size_t num_loops = 0;
        size_t num_breaks = 0;
        size_t num_ifs = 0;
        for (const auto& node : res.program->syntax_list) {
            if (node.type == Shader::IR::AbstractSyntaxNode::Type::Loop) {
                ++num_loops;
            } else if (node.type == Shader::IR::AbstractSyntaxNode::Type::Break) {
                ++num_breaks;
            } else if (node.type == Shader::IR::AbstractSyntaxNode::Type::If) {
                ++num_ifs;
            }
        }
        CHECK(num_loops == 1U);
        CHECK(num_ifs == 1U);
        CHECK(num_breaks == 1U);

        Shader::RuntimeInfo rt;
        Shader::Backend::Bindings bindings;
        const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
        REQUIRE(spirv.size() > 5U);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpLoopMerge));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpSelectionMerge));
    }

    SECTION("Mid-body unconditional continue and nested continue fall back cleanly") {
        const auto add1 = [](u32 reg) {
            return MakeSm86(0x810U | (7U << 12) | ((reg & 0xffU) << 16) | ((reg & 0xffU) << 24),
                            1U, 255U | (7U << 17) | (7U << 20));
        };
        // 1. Mid-body unconditional continue before trailing instructions.
        const std::vector<Instruction> uncond_code{
            Sm86MovImm(2U, 0U),           // 0
            Sm86MovImm(3U, 4U),           // 1
            add1(2U),                     // 2: loop header
            Sm86Bra(7U, -2),              // 3: unconditional mid-body BRA 2
            Sm86IsetpReg(0U, 2U, 3U, 1U), // 4: trailing instruction must not be silently dropped
            Sm86Bra(0U, -4),              // 5: loop tail BRA 2
            Sm86Exit(),                   // 6
        };
        {
            NativeTestEnv env{Shader::Stage::Compute, uncond_code};
            Shader::ObjectPool<Shader::IR::Inst> inst_pool;
            Shader::ObjectPool<Shader::IR::Block> block_pool;
            auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, uncond_code,
                                                           host_info);
            CHECK_FALSE(res.program.has_value());
            CHECK(res.fallback_offset == 3U * 16U);
            CHECK(res.fallback_opcode == 0x947U);
            CHECK_FALSE(res.fallback_reason.empty());
        }

        // 2. Conditional continue nested inside an inner if before remaining loop body.
        const std::vector<Instruction> nested_cont_code{
            Sm86MovImm(2U, 0U),           // 0
            Sm86MovImm(3U, 4U),           // 1
            Sm86MovImm(5U, 2U),           // 2
            add1(2U),                     // 3: loop header
            Sm86IsetpReg(1U, 2U, 5U, 1U), // 4
            Sm86Bra(1U, 2),               // 5: inner if [6, 8)
            Sm86IsetpReg(2U, 2U, 3U, 1U), // 6
            Sm86Bra(2U, -5),              // 7: @P2 BRA 3 (nested continue)
            Sm86IsetpReg(0U, 2U, 3U, 1U), // 8: post-if loop body
            Sm86Bra(0U, -7),              // 9: loop tail BRA 3
            Sm86Exit(),                   // 10
        };
        {
            NativeTestEnv env{Shader::Stage::Compute, nested_cont_code};
            Shader::ObjectPool<Shader::IR::Inst> inst_pool;
            Shader::ObjectPool<Shader::IR::Block> block_pool;
            auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env,
                                                           nested_cont_code, host_info);
            CHECK_FALSE(res.program.has_value());
            CHECK(res.fallback_offset == 7U * 16U);
            CHECK(res.fallback_opcode == 0x947U);
            CHECK_FALSE(res.fallback_reason.empty());
        }
    }

    SECTION("Deeply nested forward branches trigger recursion depth cap fallback") {
        constexpr u32 kNestCount = 140U;
        std::vector<Instruction> code;
        code.reserve(3U + kNestCount + 2U);
        code.push_back(Sm86MovImm(2U, 0U));           // 0
        code.push_back(Sm86MovImm(3U, 1U));           // 1
        code.push_back(Sm86IsetpReg(0U, 2U, 3U, 1U)); // 2
        const u32 exit_idx = 3U + kNestCount + 1U;
        for (u32 i = 0; i < kNestCount; ++i) {
            const u32 cur_idx = 3U + i;
            const s32 rel = static_cast<s32>(exit_idx - cur_idx - 1U);
            code.push_back(Sm86Bra(0U, rel));
        }
        code.push_back(Sm86MovImm(4U, 42U)); // 3 + kNestCount
        code.push_back(Sm86Exit());          // exit_idx

        NativeTestEnv env{Shader::Stage::Compute, code};
        Shader::ObjectPool<Shader::IR::Inst> inst_pool;
        Shader::ObjectPool<Shader::IR::Block> block_pool;
        auto res = Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, code, host_info);
        CHECK_FALSE(res.program.has_value());
        CHECK_FALSE(res.fallback_reason.empty());
    }
}
