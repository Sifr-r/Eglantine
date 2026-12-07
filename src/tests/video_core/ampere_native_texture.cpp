// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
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
#include "shader_recompiler/frontend/ampere/instruction.h"
#include "shader_recompiler/frontend/ampere/native_translate.h"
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

constexpr Instruction Sm86UldcU32(u32 dst_ur, u32 bank, u32 byte_off) {
    return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16),
                    ((bank & 0x1fU) << 22) | ((byte_off & 0xffffU) << 6), 4U << 9);
}

constexpr Instruction Sm86UldcU64(u32 dst_ur, u32 bank, u32 byte_off) {
    return MakeSm86(0xab9U | (7U << 12) | ((dst_ur & 0x3fU) << 16), (bank << 22) | (byte_off << 6),
                    5U << 9);
}

constexpr Instruction Sm86StgUr(u32 src_reg, u32 base_reg, u32 ur, u32 imm_off = 0U) {
    return MakeSm86(0x986U | (7U << 12) | ((base_reg & 0xffU) << 24),
                    src_reg | ((imm_off & 0xff'ffffU) << 8), 0x0810a100U | ur | (4U << 9));
}

constexpr Instruction Sm86LdcU32(u32 dst_reg, u32 bank, u32 byte_off) {
    return MakeSm86(0xb82U | (7U << 12) | ((dst_reg & 0xffU) << 16) | (255U << 24),
                    ((bank & 0x1fU) << 22) | ((byte_off & 0xffffU) << 6), 4U << 9);
}

constexpr Instruction Sm86Out(u32 attr_reg, u32 val_reg) {
    return MakeSm86(0x324U | (7U << 12) | ((attr_reg & 0xffU) << 24), val_reg & 0xffU, 0U);
}

// Bound texture op (0xb60, 0xb63, 0xb66, 0xb69, 0xb6c, 0xb6f)
constexpr Instruction Sm86TexBound(u32 opcode, u32 dst0, u32 dst1, u32 src_a, u32 src_b, u32 bank,
                                   u32 byte_off, u32 dim, u32 mask, u32 lod_mode,
                                   bool depth_compare = false, bool packed_f16 = false,
                                   bool offsets = false) {
    const u32 word_off = (byte_off / 4U) & 0x3fffU;
    const u32 w0 = (opcode & 0xfffU) | (7U << 12) | ((dst0 & 0xffU) << 16) | ((src_a & 0xffU) << 24);
    const u32 w1 = (src_b & 0xffU) | (word_off << 8) | ((bank & 0x1fU) << 22) | (1U << 28) |
                   ((dim & 7U) << 29);
    const u32 w2 = (dst1 & 0xffU) | ((mask & 0xfU) << 8) | ((offsets ? 1U : 0U) << 12) |
                   ((depth_compare ? 1U : 0U) << 14) | ((packed_f16 ? 1U : 0U) << 15) |
                   (7U << 17) | ((lod_mode & 7U) << 23);
    return MakeSm86(w0, w1, w2);
}

// Uniform-register handle texture op (0xf60, 0xf63, 0xf66, 0xf69, 0xf6c)
constexpr Instruction Sm86TexUr(u32 opcode, u32 dst0, u32 dst1, u32 src_a, u32 src_b, u32 ur,
                                u32 dim, u32 mask, u32 lod_mode, bool depth_or_ms = false,
                                bool packed_f16 = false) {
    const u32 w0 = (opcode & 0xfffU) | (7U << 12) | ((dst0 & 0xffU) << 16) | ((src_a & 0xffU) << 24);
    const u32 w1 = (src_b & 0xffU) | ((ur & 0x3fU) << 8) | (1U << 28) | ((dim & 7U) << 29);
    const u32 w2 = (dst1 & 0xffU) | ((mask & 0xfU) << 8) | ((depth_or_ms ? 1U : 0U) << 14) |
                   ((packed_f16 ? 1U : 0U) << 15) | (7U << 17) | ((lod_mode & 7U) << 23) |
                   (1U << 27);
    return MakeSm86(w0, w1, w2);
}

// Bindless GPR handle texture op (0x361, 0x367, 0x36a, 0x370)
constexpr Instruction Sm86TexBindless(u32 opcode, u32 dst0, u32 dst1, u32 src_a, u32 src_b, u32 dim,
                                      u32 mask, u32 lod_mode, bool depth_compare = false) {
    const u32 w0 = (opcode & 0xfffU) | (7U << 12) | ((dst0 & 0xffU) << 16) | ((src_a & 0xffU) << 24);
    const u32 w1 = (src_b & 0xffU) | (1U << 27) | (1U << 28) | ((dim & 7U) << 29);
    const u32 w2 = (dst1 & 0xffU) | ((mask & 0xfU) << 8) | ((depth_compare ? 1U : 0U) << 14) |
                   (7U << 17) | ((lod_mode & 7U) << 23);
    return MakeSm86(w0, w1, w2);
}

// Surface op (0xb97 SULD, 0xb9b SUST, 0x593 SUATOM, 0x59f SURED)
constexpr Instruction Sm86Surface(u32 opcode, u32 dst, u32 coord_reg, u32 data_reg, u32 bank,
                                  u32 byte_off, u32 dim, u32 channels_or_type, u32 op = 0U) {
    const u32 word_off = (byte_off / 4U) & 0x3fffU;
    const u32 w0 = (opcode & 0xfffU) | (7U << 12) | ((dst & 0xffU) << 16) |
                   ((coord_reg & 0xffU) << 24);
    const u32 w1 = (data_reg & 0xffU) | (word_off << 8) | ((bank & 0x1fU) << 22) |
                   ((dim & 7U) << 29);
    const u32 w2 = ((channels_or_type & 0xfU) << 8) | ((op & 0xfU) << 23);
    return MakeSm86(w0, w1, w2);
}

class TextureTestEnv final : public Shader::Environment {
public:
    explicit TextureTestEnv(Shader::Stage stage_, std::vector<Instruction> code_)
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

    u64 ReadInstruction(u32) override {
        throw std::logic_error("Unexpected Maxwell instruction read");
    }

    u32 ReadCbufValue(u32 index, u32 offset) override {
        const auto it = cbufs.find({index, offset});
        return it != cbufs.end() ? it->second : 0U;
    }

    Shader::TextureType ReadTextureType(u32) override {
        return texture_type;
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
    Shader::TextureType texture_type{Shader::TextureType::Color2D};
};

Shader::Profile MakeTestProfile() {
    Shader::Profile p;
    p.supported_spirv = 0x00010600U;
    p.unified_descriptor_binding = true;
    p.support_int8 = true;
    p.support_int16 = true;
    p.support_int64 = true;
    p.support_explicit_workgroup_layout = true;
    p.support_typeless_image_loads = true;
    return p;
}

Shader::HostTranslateInfo MakeHostInfo() {
    Shader::HostTranslateInfo h;
    h.support_float16 = true;
    h.support_int64 = true;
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

std::vector<u32> CompileAndVerify(TextureTestEnv& env, const Shader::Profile& profile,
                                  const Shader::HostTranslateInfo& host_info,
                                  Shader::Info& out_info) {
    Shader::ObjectPool<Shader::IR::Inst> inst_pool;
    Shader::ObjectPool<Shader::IR::Block> block_pool;
    auto res =
        Shader::Ampere::TryTranslateProgram(inst_pool, block_pool, env, env.native_code, host_info);
    INFO(res.fallback_reason);
    REQUIRE(res.program.has_value());
    out_info = res.program->info;

    Shader::RuntimeInfo rt;
    Shader::Backend::Bindings bindings;
    const auto spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, rt, *res.program, bindings);
    REQUIRE(spirv.size() > 5U);
    return spirv;
}

} // namespace

TEST_CASE("Native SM86 IR translates texture and surface opcodes directly to SPIR-V",
          "[video_core][ampere][ampere-native-ir][ampere-native-texture]") {
    const Shader::Profile profile = MakeTestProfile();
    const Shader::HostTranslateInfo host_info = MakeHostInfo();

    SECTION("TEX bound cbuf (0xb60), UR handle with FP16 (0xf60), and bindless dref (0x361)") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0x3f000000U),
            Sm86MovImm(3U, 0x3f000000U),
            // 0xb60: bound cbuf bank 0, offset 0x20, 2D, RGBA, implicit LOD
            Sm86TexBound(0xb60U, 4U, 255U, 2U, 3U, 0U, 0x20U, 1U, 0xfU, 0U),
            // 0xf60: UR4 handle, 2D, RGBA, explicit LOD (LZ), packed FP16
            Sm86UldcU32(4U, 0U, 0x24U),
            Sm86TexUr(0xf60U, 8U, 255U, 2U, 3U, 4U, 1U, 0xfU, 1U, false, true),
            // 0x361: bindless GPR handle (R4 = handle, R2..R3 = coords, R5 = dref), 2D, depth compare
            Sm86LdcU32(4U, 0U, 0x28U),
            Sm86MovImm(5U, 0x3f000000U),
            Sm86TexBindless(0x361U, 10U, 255U, 2U, 4U, 1U, 0x1U, 1U, true),
            Sm86UldcU64(8U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86StgUr(4U, 0U, 8U, 0U),
            Sm86StgUr(8U, 0U, 8U, 4U),
            Sm86StgUr(10U, 0U, 8U, 8U),
            Sm86Exit(),
        };
        TextureTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x20U}] = 1U;
        env.cbufs[{0U, 0x24U}] = 2U;
        env.cbufs[{0U, 0x28U}] = 3U;

        Shader::Info info{};
        const auto spirv = CompileAndVerify(env, profile, host_info, info);
        CHECK_FALSE(info.texture_descriptors.empty());
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageSampleExplicitLod));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageSampleDrefExplicitLod));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpExtInst));
    }

    SECTION("TLD bound (0xb66), UR multisample (0xf66), and bindless GPR (0x367)") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 1U),
            Sm86MovImm(3U, 2U),
            Sm86MovImm(4U, 0U),
            // 0xb66: bound 2D, LZ
            Sm86TexBound(0xb66U, 6U, 255U, 2U, 3U, 0U, 0x20U, 1U, 0xfU, 1U),
            // 0xf66: UR4 handle, 2D multisample (bit 78 = 1)
            Sm86UldcU32(4U, 0U, 0x24U),
            Sm86TexUr(0xf66U, 10U, 255U, 2U, 4U, 4U, 1U, 0xfU, 1U, true),
            // 0x367: bindless GPR handle
            Sm86LdcU32(20U, 0U, 0x28U),
            Sm86TexBindless(0x367U, 14U, 255U, 2U, 20U, 1U, 0xfU, 1U),
            Sm86UldcU64(8U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86StgUr(6U, 0U, 8U, 0U),
            Sm86StgUr(10U, 0U, 8U, 4U),
            Sm86StgUr(14U, 0U, 8U, 8U),
            Sm86Exit(),
        };
        TextureTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x20U}] = 1U;
        env.cbufs[{0U, 0x24U}] = 2U;
        env.cbufs[{0U, 0x28U}] = 3U;

        Shader::Info info{};
        const auto spirv = CompileAndVerify(env, profile, host_info, info);
        CHECK_FALSE(info.texture_descriptors.empty());
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageFetch));
    }

    SECTION("TLD.F16, TLD 3D with level/offsets, Array1D simple, and 0x367 with level") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 1U),
            Sm86MovImm(3U, 2U),
            Sm86MovImm(4U, 3U),
            Sm86MovImm(5U, 0U),
            Sm86MovImm(6U, 0x00010001U),
            // 0xb66: TLD.F16 bound 2D, LZ (bit 79 = 1)
            Sm86TexBound(0xb66U, 8U, 255U, 2U, 3U, 0U, 0x20U, 1U, 0xfU, 1U, false, true),
            // 0xb66: TLD 3D with level + offsets
            Sm86TexBound(0xb66U, 10U, 255U, 2U, 4U, 0U, 0x24U, 2U, 0xfU, 3U, false, false, true),
            // 0xb66: TLD Array1D without level/offsets (dimension=4, lod_mode=1)
            Sm86TexBound(0xb66U, 14U, 255U, 2U, 3U, 0U, 0x28U, 4U, 0xfU, 1U),
            // 0x367: TLD bindless 2D with level (lod_mode=3)
            Sm86LdcU32(20U, 0U, 0x2cU),
            Sm86MovImm(21U, 0U),
            Sm86TexBindless(0x367U, 18U, 255U, 2U, 20U, 1U, 0xfU, 3U),
            Sm86UldcU64(8U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86StgUr(8U, 0U, 8U, 0U),
            Sm86StgUr(10U, 0U, 8U, 4U),
            Sm86StgUr(14U, 0U, 8U, 8U),
            Sm86StgUr(18U, 0U, 8U, 12U),
            Sm86Exit(),
        };
        TextureTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x20U}] = 1U;
        env.cbufs[{0U, 0x24U}] = 2U;
        env.cbufs[{0U, 0x28U}] = 3U;
        env.cbufs[{0U, 0x2cU}] = 4U;

        Shader::Info info{};
        const auto spirv = CompileAndVerify(env, profile, host_info, info);
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageFetch));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpExtInst));
    }

    SECTION("TLD4 bound gather with offset (0xb63) and UR depth-compare gather (0xf63)") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0x3f000000U),
            Sm86MovImm(3U, 0x3f000000U),
            Sm86MovImm(4U, 0x00010001U),
            Sm86MovImm(5U, 0x3f000000U),
            // 0xb63: bound 2D gather with AOFFI offset
            Sm86TexBound(0xb63U, 6U, 255U, 2U, 4U, 0U, 0x20U, 1U, 0xfU, 0U, false, false, true),
            // 0xf63: UR4 handle, 2D depth-compare gather
            Sm86UldcU32(4U, 0U, 0x24U),
            Sm86TexUr(0xf63U, 10U, 255U, 2U, 5U, 4U, 1U, 0xfU, 0U, true, false),
            Sm86UldcU64(8U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86StgUr(6U, 0U, 8U, 0U),
            Sm86StgUr(10U, 0U, 8U, 4U),
            Sm86Exit(),
        };
        TextureTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x20U}] = 1U;
        env.cbufs[{0U, 0x24U}] = 2U;

        Shader::Info info{};
        const auto spirv = CompileAndVerify(env, profile, host_info, info);
        CHECK_FALSE(info.texture_descriptors.empty());
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageGather));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageDrefGather));
    }

    SECTION("TXQ bound (0xb6f) and bindless (0x370)") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0U),
            Sm86TexBound(0xb6fU, 4U, 6U, 2U, 255U, 0U, 0x20U, 0U, 0xbU, 0U),
            Sm86LdcU32(20U, 0U, 0x24U),
            Sm86MovImm(21U, 0U),
            Sm86TexBindless(0x370U, 8U, 255U, 20U, 255U, 0U, 0x3U, 0U),
            Sm86UldcU64(8U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86StgUr(4U, 0U, 8U, 0U),
            Sm86StgUr(8U, 0U, 8U, 4U),
            Sm86Exit(),
        };
        TextureTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x20U}] = 1U;
        env.cbufs[{0U, 0x24U}] = 2U;

        Shader::Info info{};
        const auto spirv = CompileAndVerify(env, profile, host_info, info);
        CHECK_FALSE(info.texture_descriptors.empty());
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageQuerySizeLod));
    }

    SECTION("TXD bound (0xb6c) and UR handle (0xf6c)") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0x3f000000U),
            Sm86MovImm(3U, 0x3f000000U),
            Sm86MovImm(4U, 0x3dcccccdU),
            Sm86MovImm(5U, 0U),
            Sm86MovImm(6U, 0U),
            Sm86MovImm(7U, 0x3dcccccdU),
            Sm86TexBound(0xb6cU, 8U, 255U, 2U, 4U, 0U, 0x20U, 1U, 0xfU, 0U),
            Sm86UldcU32(4U, 0U, 0x24U),
            Sm86TexUr(0xf6cU, 12U, 255U, 2U, 4U, 4U, 1U, 0xfU, 0U),
            Sm86UldcU64(8U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86StgUr(8U, 0U, 8U, 0U),
            Sm86StgUr(12U, 0U, 8U, 4U),
            Sm86Exit(),
        };
        TextureTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x20U}] = 1U;
        env.cbufs[{0U, 0x24U}] = 2U;

        Shader::Info info{};
        const auto spirv = CompileAndVerify(env, profile, host_info, info);
        CHECK_FALSE(info.texture_descriptors.empty());
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageSampleExplicitLod));
    }

    SECTION("TMML bound (0xb69), UR (0xf69), and bindless (0x36a)") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 0x3f000000U),
            Sm86MovImm(3U, 0x3f000000U),
            Sm86TexBound(0xb69U, 4U, 255U, 2U, 3U, 0U, 0x20U, 1U, 0x3U, 0U),
            Sm86UldcU32(4U, 0U, 0x24U),
            Sm86TexUr(0xf69U, 6U, 255U, 2U, 3U, 4U, 1U, 0x3U, 0U),
            Sm86LdcU32(20U, 0U, 0x28U),
            Sm86TexBindless(0x36aU, 10U, 255U, 2U, 20U, 1U, 0x3U, 0U),
            Sm86UldcU64(8U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86StgUr(4U, 0U, 8U, 0U),
            Sm86StgUr(6U, 0U, 8U, 4U),
            Sm86StgUr(10U, 0U, 8U, 8U),
            Sm86Exit(),
        };
        TextureTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x20U}] = 1U;
        env.cbufs[{0U, 0x24U}] = 2U;
        env.cbufs[{0U, 0x28U}] = 3U;

        Shader::Info info{};
        const auto spirv = CompileAndVerify(env, profile, host_info, info);
        CHECK_FALSE(info.texture_descriptors.empty());
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageQueryLod));
    }

    SECTION("Surface SULD (0xb97), SUST (0xb9b), SUATOM (0x593), and SURED (0x59f)") {
        const std::vector<Instruction> code{
            Sm86MovImm(2U, 4U),
            Sm86MovImm(3U, 8U),
            Sm86Surface(0xb97U, 4U, 2U, 255U, 0U, 0x30U, 3U, 0xfU),
            Sm86Surface(0xb9bU, 255U, 2U, 4U, 0U, 0x34U, 3U, 0xfU),
            Sm86MovImm(8U, 1U),
            Sm86Surface(0x593U, 9U, 2U, 8U, 0U, 0x38U, 3U, 0U, 0U),
            Sm86Surface(0x59fU, 255U, 2U, 8U, 0U, 0x3cU, 3U, 0U, 6U),
            Sm86UldcU64(8U, 0U, 0x160U),
            Sm86MovImm(0U, 0U),
            Sm86StgUr(4U, 0U, 8U, 0U),
            Sm86StgUr(9U, 0U, 8U, 4U),
            Sm86Exit(),
        };
        TextureTestEnv env{Shader::Stage::Compute, code};
        env.cbufs[{0U, 0x30U}] = 10U;
        env.cbufs[{0U, 0x34U}] = 11U;
        env.cbufs[{0U, 0x38U}] = 12U;
        env.cbufs[{0U, 0x3cU}] = 13U;

        Shader::Info info{};
        const auto spirv = CompileAndVerify(env, profile, host_info, info);
        CHECK_FALSE(info.image_descriptors.empty());
        CHECK((SpirvHasOpcode(spirv, spv::Op::OpImageRead) ||
               SpirvHasOpcode(spirv, spv::Op::OpImageFetch)));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpImageWrite));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicIAdd));
        CHECK(SpirvHasOpcode(spirv, spv::Op::OpAtomicOr));
    }
}
