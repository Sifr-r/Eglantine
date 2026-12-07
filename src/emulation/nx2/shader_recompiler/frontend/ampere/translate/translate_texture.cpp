// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <optional>
#include <utility>

#include "shader_recompiler/frontend/ampere/translate/translator.h"
#include "shader_recompiler/frontend/ir/modifiers.h"

namespace Shader::Ampere::Translate {
namespace {

constexpr u32 INVALID_REG = 255U;

struct TexLayout {
    u32 coordinates;
    u32 count;
    u32 in_a;
    bool has_lod;
    bool offsets;
    bool depth_compare;
    u32 handle_slot;
};

TexLayout DecodeTexLayout(const Instruction& insn, u32 opcode) {
    constexpr std::array<u32, 8> coordinate_count{1, 2, 3, 3, 2, 3, 0, 4};
    const u32 dimension = insn.Bits(61, 3);
    const u32 coordinates = coordinate_count[dimension];
    const u32 lod = insn.Bits(87, 3);
    const bool has_lod = lod == 2 || lod == 3 || lod == 6 || lod == 7;
    const bool offsets = insn.Bits(76, 1) != 0;
    const bool depth_compare = insn.Bits(78, 1) != 0;
    const u32 handle_slot = opcode == 0x361 ? 1U : 0U;
    const u32 count =
        coordinates + handle_slot + (has_lod ? 1U : 0U) + (offsets ? 1U : 0U) +
        (depth_compare ? 1U : 0U);
    const u32 in_a = opcode == 0x361 && !insn.Bits(60, 1) ? coordinates
                   : count <= 4                             ? (count + 1) / 2
                   : opcode == 0x361                        ? coordinates
                                                            : 4U;
    return {coordinates, count, in_a, has_lod, offsets, depth_compare, handle_slot};
}

struct Tld4Layout {
    u32 dimension;
    u32 offset_mode;
    bool array;
    bool depth;
    u32 coordinates;
    u32 meta;
    u32 in_a;
    u32 in_b;
};

Tld4Layout DecodeTld4Layout(const Instruction& insn) {
    const u32 dimension = insn.Bits(61, 3);
    const u32 offset_mode = insn.Bits(76, 2);
    const bool array = dimension == 5;
    const bool depth = insn.Bits(78, 1) != 0;
    const u32 coordinates = array ? 3U : 2U;
    const u32 meta = (offset_mode == 1 ? 1U : offset_mode == 2 ? 2U : 0U) + (depth ? 1U : 0U);
    const u32 in_a = meta ? coordinates : (coordinates + 1) / 2;
    const u32 in_b = meta ? meta : coordinates - in_a;
    return {dimension, offset_mode, array, depth, coordinates, meta, in_a, in_b};
}

std::optional<Shader::TextureType> MapTexType(u32 dimension) noexcept {
    switch (dimension) {
    case 0:
        return Shader::TextureType::Color1D;
    case 1:
        return Shader::TextureType::Color2D;
    case 2:
        return Shader::TextureType::Color3D;
    case 3:
        return Shader::TextureType::ColorCube;
    case 4:
        return Shader::TextureType::ColorArray1D;
    case 5:
        return Shader::TextureType::ColorArray2D;
    case 7:
        return Shader::TextureType::ColorArrayCube;
    default:
        return std::nullopt;
    }
}

std::optional<Shader::TextureType> MapSurfaceType(u32 dimension) noexcept {
    switch (dimension) {
    case 0:
        return Shader::TextureType::Color1D;
    case 1:
        return Shader::TextureType::Buffer;
    case 2:
        return Shader::TextureType::ColorArray1D;
    case 3:
        return Shader::TextureType::Color2D;
    case 4:
        return Shader::TextureType::ColorArray2D;
    case 5:
        return Shader::TextureType::Color3D;
    default:
        return std::nullopt;
    }
}

IR::Value MakeFloatTexCoords(IR::IREmitter& ir, const std::array<IR::U32, 4>& regs,
                             u32 dimension) {
    const auto f = [&](u32 idx) { return ir.BitCast<IR::F32>(regs[idx]); };
    const auto array_f = [&](u32 idx) {
        return ir.ConvertUToF(32, 16, ir.BitFieldExtract(regs[idx], ir.Imm32(0), ir.Imm32(16)));
    };
    switch (dimension) {
    case 0: // 1D
        return f(0);
    case 1: // 2D
        return ir.CompositeConstruct(f(0), f(1));
    case 2: // 3D
    case 3: // Cube
        return ir.CompositeConstruct(f(0), f(1), f(2));
    case 4: // Array1D: SM86 packs [array, u]
        return ir.CompositeConstruct(f(1), array_f(0));
    case 5: // Array2D: SM86 packs [array, u, v]
        return ir.CompositeConstruct(f(1), f(2), array_f(0));
    case 7: // ArrayCube: SM86 packs [array, x, y, z]
        return ir.CompositeConstruct(f(1), f(2), f(3), array_f(0));
    default:
        return f(0);
    }
}

IR::Value MakeIntTexCoords(IR::IREmitter& ir, const std::array<IR::U32, 4>& regs, u32 dimension) {
    const auto array_u = [&](u32 idx) {
        return ir.BitFieldExtract(regs[idx], ir.Imm32(0), ir.Imm32(16));
    };
    switch (dimension) {
    case 0: // 1D
        return regs[0];
    case 1: // 2D
        return ir.CompositeConstruct(regs[0], regs[1]);
    case 2: // 3D
        return ir.CompositeConstruct(regs[0], regs[1], regs[2]);
    case 4: // Array1D: [array, x]
        return ir.CompositeConstruct(regs[1], array_u(0));
    case 5: // Array2D: [array, x, y]
        return ir.CompositeConstruct(regs[1], regs[2], array_u(0));
    default:
        return regs[0];
    }
}

IR::Value MakeSurfaceCoords(IR::IREmitter& ir, u32 coord_reg, u32 dimension,
                            const auto& read_reg) {
    const auto array_u = [&](u32 reg) {
        return ir.BitFieldExtract(read_reg(reg), ir.Imm32(0), ir.Imm32(16));
    };
    switch (dimension) {
    case 0: // 1D
    case 1: // Buffer1D
        return read_reg(coord_reg);
    case 2: // Array1D
        return ir.CompositeConstruct(read_reg(coord_reg), array_u(coord_reg + 1));
    case 3: // 2D
        return ir.CompositeConstruct(read_reg(coord_reg), read_reg(coord_reg + 1));
    case 4: // Array2D
        return ir.CompositeConstruct(read_reg(coord_reg), read_reg(coord_reg + 1),
                                     array_u(coord_reg + 2));
    case 5: // 3D
        return ir.CompositeConstruct(read_reg(coord_reg), read_reg(coord_reg + 1),
                                     read_reg(coord_reg + 2));
    default:
        return read_reg(coord_reg);
    }
}

IR::Value MakePackedOffset(IR::IREmitter& ir, const IR::U32& raw, u32 dimension, u32 bit_width,
                           u32 stride) {
    const IR::U32 width = ir.Imm32(bit_width);
    const auto ext = [&](u32 index) {
        return ir.BitFieldExtract(raw, ir.Imm32(index * stride), width, true);
    };
    switch (dimension) {
    case 0: // 1D
    case 4: // Array1D
        return ext(0);
    case 1: // 2D
    case 5: // Array2D
        return ir.CompositeConstruct(ext(0), ext(1));
    case 2: // 3D
        return ir.CompositeConstruct(ext(0), ext(1), ext(2));
    default:
        return {};
    }
}

std::pair<IR::Value, IR::Value> MakeGatherOffsetPtp(IR::IREmitter& ir, const IR::U32& v0,
                                                    const IR::U32& v1) {
    const IR::U32 width = ir.Imm32(6U);
    const auto make_vec = [&](const IR::U32& v) {
        return ir.CompositeConstruct(ir.BitFieldExtract(v, ir.Imm32(0), width, true),
                                     ir.BitFieldExtract(v, ir.Imm32(8), width, true),
                                     ir.BitFieldExtract(v, ir.Imm32(16), width, true),
                                     ir.BitFieldExtract(v, ir.Imm32(24), width, true));
    };
    return {make_vec(v0), make_vec(v1)};
}

IR::Value ApplyImageAtomic(IR::IREmitter& ir, const IR::U32& handle, const IR::Value& coords,
                           const IR::Value& op_b, IR::TextureInstInfo info, u32 op,
                           bool is_signed) {
    switch (op) {
    case 0:
        return ir.ImageAtomicIAdd(handle, coords, op_b, info);
    case 1:
        return ir.ImageAtomicIMin(handle, coords, op_b, is_signed, info);
    case 2:
        return ir.ImageAtomicIMax(handle, coords, op_b, is_signed, info);
    case 3:
        return ir.ImageAtomicInc(handle, coords, op_b, info);
    case 4:
        return ir.ImageAtomicDec(handle, coords, op_b, info);
    case 5:
        return ir.ImageAtomicAnd(handle, coords, op_b, info);
    case 6:
        return ir.ImageAtomicOr(handle, coords, op_b, info);
    case 7:
        return ir.ImageAtomicXor(handle, coords, op_b, info);
    case 8:
        return ir.ImageAtomicExchange(handle, coords, op_b, info);
    default:
        return {};
    }
}

IR::Value MakeBoundHandle(IR::IREmitter& ir, const Environment& env, const Instruction& insn,
                          u32 bank) {
    const u32 byte_offset = insn.Bits(40, 14) * 4U;
    return bank == env.TextureBoundBuffer()
               ? IR::Value{ir.Imm32(byte_offset)}
               : IR::Value{ir.GetCbuf(ir.Imm32(bank), ir.Imm32(byte_offset))};
}

void WriteSplitResults(u32 dest, u32 second_dest, const std::array<IR::U32, 4>& values, u32 count,
                       const auto& write_reg) {
    const bool split = second_dest != INVALID_REG;
    for (u32 i = 0; i < count; ++i) {
        const u32 target =
            (!split || i < 2) ? (dest == INVALID_REG ? INVALID_REG : dest + i)
                              : second_dest + (i - 2);
        write_reg(target, values[i]);
    }
}

void WriteFloatTexResults(IR::IREmitter& ir, u32 dest, u32 second_dest,
                          const std::array<IR::F32, 4>& values, u32 count, bool packed_f16,
                          const auto& write_reg) {
    if (packed_f16) {
        const bool split = second_dest != INVALID_REG;
        if (dest != INVALID_REG) {
            const IR::F32 hi = count > 1 ? values[1] : ir.Imm32(0.0f);
            write_reg(dest, ir.PackHalf2x16(ir.CompositeConstruct(values[0], hi)));
        }
        if (count > 2) {
            const u32 target = split ? second_dest : (dest == INVALID_REG ? INVALID_REG : dest + 1);
            if (target != INVALID_REG) {
                const IR::F32 hi = count > 3 ? values[3] : ir.Imm32(0.0f);
                write_reg(target, ir.PackHalf2x16(ir.CompositeConstruct(values[2], hi)));
            }
        }
        return;
    }
    std::array<IR::U32, 4> u_vals{};
    for (u32 i = 0; i < count; ++i) {
        u_vals[i] = ir.BitCast<IR::U32>(values[i]);
    }
    WriteSplitResults(dest, second_dest, u_vals, count, write_reg);
}

} // namespace

TranslateOutcome AmpereTranslator::TranslateTex(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const u32 dimension = insn.Bits(61, 3);
    const auto tex_type = MapTexType(dimension);
    if (!tex_type) {
        return Fail("TEX: invalid texture dimension");
    }
    const u32 mask = insn.Bits(72, 4);
    const u32 lod_mode = insn.Bits(87, 3);
    if (mask == 0 || (lod_mode > 3 && lod_mode != 6 && lod_mode != 7)) {
        return Fail("TEX: unsupported mask or LOD mode");
    }
    const TexLayout layout = DecodeTexLayout(insn, opcode);
    if (layout.depth_compare && mask != 1) {
        return Fail("TEX: depth compare requires scalar mask");
    }

    const u32 source_a = insn.Bits(24, 8);
    const u32 source_b = insn.Bits(32, 8);
    const auto slot_reg = [&](u32 i) -> u32 {
        if (i < layout.in_a) {
            return source_a == INVALID_REG ? INVALID_REG : source_a + i;
        }
        return source_b == INVALID_REG ? INVALID_REG : source_b + (i - layout.in_a);
    };

    std::array<IR::U32, 4> coord_regs{};
    for (u32 i = 0; i < layout.coordinates; ++i) {
        coord_regs[i] = ReadReg(slot_reg(i));
    }
    const IR::Value coords = MakeFloatTexCoords(ir, coord_regs, dimension);

    IR::Value handle;
    if (opcode == 0xb60) {
        handle = MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)));
    } else if (opcode == 0xf60) {
        handle = ReadReg(insn.Bits(40, 6), true);
    } else {
        handle = ReadReg(slot_reg(layout.coordinates));
    }

    u32 next = layout.coordinates + layout.handle_slot;
    const IR::F32 lod =
        layout.has_lod ? ir.BitCast<IR::F32>(ReadReg(slot_reg(next++))) : ir.Imm32(0.0f);
    IR::Value offset;
    if (layout.offsets) {
        if (dimension == 3 || dimension == 7) {
            return Fail("TEX: offset not supported on Cube textures");
        }
        offset = MakePackedOffset(ir, ReadReg(slot_reg(next++)), dimension, 4U, 4U);
    }
    const IR::F32 dref =
        layout.depth_compare ? ir.BitCast<IR::F32>(ReadReg(slot_reg(next++))) : IR::F32{};

    IR::TextureInstInfo info{};
    info.type.Assign(*tex_type);
    info.is_depth.Assign(layout.depth_compare ? 1U : 0U);
    info.has_bias.Assign((lod_mode == 2 || lod_mode == 6) ? 1U : 0U);
    info.ndv_is_active.Assign(insn.Bits(77, 1) != 0 ? 1U : 0U);

    const bool explicit_lod = lod_mode == 1 || lod_mode == 3 || lod_mode == 7;
    const IR::Value sample = [&]() -> IR::Value {
        if (!layout.depth_compare) {
            return explicit_lod ? ir.ImageSampleExplicitLod(handle, coords, lod, offset, info)
                                : ir.ImageSampleImplicitLod(handle, coords, lod, offset,
                                                            IR::F32{}, info);
        }
        return explicit_lod
                   ? ir.ImageSampleDrefExplicitLod(handle, coords, dref, lod, offset, info)
                   : ir.ImageSampleDrefImplicitLod(handle, coords, dref, lod, offset, IR::F32{},
                                                   info);
    }();

    std::array<IR::F32, 4> f_results{};
    u32 count = 0;
    for (u32 elem = 0; elem < 4; ++elem) {
        if (((mask >> elem) & 1U) == 0) {
            continue;
        }
        f_results[count++] =
            layout.depth_compare ? (elem < 3 ? IR::F32{sample} : ir.Imm32(1.0f))
                                 : IR::F32{ir.CompositeExtract(sample, elem)};
    }

    WriteFloatTexResults(ir, insn.Bits(16, 8), insn.Bits(64, 8), f_results, count,
                         insn.Bits(79, 1) != 0,
                         [&](u32 reg, const IR::U32& val) { WriteReg(reg, val, guard); });
    return {};
}

TranslateOutcome AmpereTranslator::TranslateTld(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const u32 dimension = insn.Bits(61, 3);
    const auto tex_type = MapTexType(dimension);
    if (!tex_type || dimension == 3 || dimension == 7) {
        return Fail("TLD: invalid texture dimension");
    }
    const u32 mask = insn.Bits(72, 4);
    const u32 lod_mode = insn.Bits(87, 3);
    if (mask == 0 || (lod_mode != 1 && lod_mode != 3)) {
        return Fail("TLD: unsupported mask or LOD mode");
    }

    const u32 source_a = insn.Bits(24, 8);
    const u32 source_b = insn.Bits(32, 8);
    const bool has_level = lod_mode == 3;
    const bool has_offsets = insn.Bits(76, 1) != 0;
    const bool multisample = (opcode == 0xf66 || opcode == 0xb66) && insn.Bits(78, 1) != 0;

    std::array<IR::U32, 4> coord_regs{};
    IR::Value handle;
    IR::U32 lod = ir.Imm32(0U);
    IR::Value offset;
    IR::U32 ms_sample;

    if (opcode == 0x367) {
        constexpr std::array<u32, 8> coord_counts{1, 2, 3, 0, 2, 3, 0, 0};
        const u32 ncoords = coord_counts[dimension];
        const u32 in_a = (ncoords + 2) / 2;
        const auto slot_reg = [&](u32 i) -> u32 {
            return i < in_a ? (source_a + i) : (source_b + (i - in_a));
        };
        for (u32 i = 0; i < ncoords; ++i) {
            coord_regs[i] = ReadReg(slot_reg(i));
        }
        u32 next_slot = ncoords;
        handle = ReadReg(slot_reg(next_slot++));
        if (has_level) {
            lod = ReadReg(slot_reg(next_slot++));
        }
        if (has_offsets) {
            offset = MakePackedOffset(ir, ReadReg(slot_reg(next_slot++)), dimension, 4U, 4U);
        }
    } else {
        handle = opcode == 0xf66
                     ? IR::Value{ReadReg(insn.Bits(40, 6), true)}
                     : MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)));

        if (multisample) {
            if (dimension != 1) {
                return Fail("TLD.MS: only 2D multisample is supported");
            }
            coord_regs[0] = ReadReg(source_a);
            coord_regs[1] = ReadReg(source_a + 1);
            ms_sample = ReadReg(source_b);
        } else if (dimension == 0) { // 1D
            coord_regs[0] = ReadReg(source_a);
            u32 b_idx = 0;
            if (has_level) {
                lod = ReadReg(source_b + b_idx++);
            }
            if (has_offsets) {
                offset = MakePackedOffset(ir, ReadReg(source_b + b_idx++), dimension, 4U, 4U);
            }
        } else if (dimension == 1) { // 2D
            if (has_level || has_offsets) {
                coord_regs[0] = ReadReg(source_a);
                coord_regs[1] = ReadReg(source_a + 1);
                u32 b_idx = 0;
                if (has_level) {
                    lod = ReadReg(source_b + b_idx++);
                }
                if (has_offsets) {
                    offset = MakePackedOffset(ir, ReadReg(source_b + b_idx++), dimension, 4U, 4U);
                }
            } else {
                coord_regs[0] = ReadReg(source_a);
                coord_regs[1] = ReadReg(source_b);
            }
        } else if (dimension == 2) { // 3D
            coord_regs[0] = ReadReg(source_a);
            coord_regs[1] = ReadReg(source_a + 1);
            u32 b_idx = 0;
            coord_regs[2] = ReadReg(source_b + b_idx++);
            if (has_level) {
                lod = ReadReg(source_b + b_idx++);
            }
            if (has_offsets) {
                offset = MakePackedOffset(ir, ReadReg(source_b + b_idx++), dimension, 4U, 4U);
            }
        } else if (dimension == 4 && !has_level && !has_offsets) { // Array1D without extra args
            coord_regs[0] = ReadReg(source_a);
            coord_regs[1] = ReadReg(source_b);
        } else { // Array1D (with level/offsets) or Array2D (5)
            coord_regs[0] = ReadReg(source_a);
            coord_regs[1] = ReadReg(source_a + 1);
            u32 b_idx = 0;
            if (dimension == 5) {
                coord_regs[2] = ReadReg(source_b + b_idx++);
            }
            if (has_level) {
                lod = ReadReg(source_b + b_idx++);
            }
            if (has_offsets) {
                offset = MakePackedOffset(ir, ReadReg(source_b + b_idx++), dimension, 4U, 4U);
            }
        }
    }

    const IR::Value coords = MakeIntTexCoords(ir, coord_regs, dimension);
    IR::TextureInstInfo info{};
    info.type.Assign(*tex_type);
    const IR::Value sample = ir.ImageFetch(handle, coords, offset, lod, ms_sample, info);

    std::array<IR::F32, 4> f_results{};
    u32 out_idx = 0;
    for (u32 elem = 0; elem < 4; ++elem) {
        if (((mask >> elem) & 1U) != 0) {
            f_results[out_idx++] = IR::F32{ir.CompositeExtract(sample, elem)};
        }
    }
    WriteFloatTexResults(ir, insn.Bits(16, 8), insn.Bits(64, 8), f_results, out_idx,
                         insn.Bits(79, 1) != 0,
                         [&](u32 reg, const IR::U32& val) { WriteReg(reg, val, guard); });
    return {};
}

TranslateOutcome AmpereTranslator::TranslateTld4(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    const Tld4Layout layout = DecodeTld4Layout(insn);
    const auto tex_type = MapTexType(layout.dimension);
    if (!tex_type || (layout.dimension != 1 && !layout.array) || layout.offset_mode == 3) {
        return Fail("TLD4: unsupported dimension or offset mode");
    }
    const u32 mask = insn.Bits(72, 4);
    if (mask == 0) {
        return Fail("TLD4: empty mask");
    }

    const u32 source_a = insn.Bits(24, 8);
    const u32 source_b = insn.Bits(32, 8);
    std::array<IR::U32, 4> coord_regs{};
    for (u32 i = 0; i < layout.coordinates; ++i) {
        const u32 reg = i < layout.in_a
                            ? (source_a == INVALID_REG ? INVALID_REG : source_a + i)
                            : (source_b == INVALID_REG ? INVALID_REG : source_b + (i - layout.in_a));
        coord_regs[i] = ReadReg(reg);
    }
    const IR::Value coords = MakeFloatTexCoords(ir, coord_regs, layout.dimension);

    const IR::Value handle =
        opcode == 0xf63 ? IR::Value{ReadReg(insn.Bits(40, 6), true)}
                        : MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)));

    u32 meta_idx = 0;
    IR::Value offset;
    IR::Value offset2;
    if (layout.offset_mode == 1) {
        offset = MakePackedOffset(ir, ReadReg(source_b + meta_idx++), layout.dimension, 6U, 8U);
    } else if (layout.offset_mode == 2) {
        const IR::U32 v0 = ReadReg(source_b + meta_idx++);
        const IR::U32 v1 = ReadReg(source_b + meta_idx++);
        std::tie(offset, offset2) = MakeGatherOffsetPtp(ir, v0, v1);
    }
    const IR::F32 dref =
        layout.depth ? ir.BitCast<IR::F32>(ReadReg(source_b + meta_idx++)) : IR::F32{};

    IR::TextureInstInfo info{};
    info.type.Assign(*tex_type);
    info.is_depth.Assign(layout.depth ? 1U : 0U);
    info.gather_component.Assign(insn.Bits(87, 2));

    const IR::Value sample =
        layout.depth ? ir.ImageGatherDref(handle, coords, offset, offset2, dref, info)
                     : ir.ImageGather(handle, coords, offset, offset2, info);

    std::array<IR::F32, 4> f_results{};
    u32 count = 0;
    for (u32 elem = 0; elem < 4; ++elem) {
        if (((mask >> elem) & 1U) != 0) {
            f_results[count++] = IR::F32{ir.CompositeExtract(sample, elem)};
        }
    }
    WriteFloatTexResults(ir, insn.Bits(16, 8), insn.Bits(64, 8), f_results, count,
                         insn.Bits(79, 1) != 0,
                         [&](u32 reg, const IR::U32& val) { WriteReg(reg, val, guard); });
    return {};
}

TranslateOutcome AmpereTranslator::TranslateTxq(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const u32 mask = insn.Bits(72, 4);
    if (mask == 0) {
        return Fail("TXQ: empty mask");
    }
    const u32 source_a = insn.Bits(24, 8);
    IR::Value handle;
    IR::U32 lod;
    if (opcode == 0x370) {
        handle = ReadReg(source_a);
        lod = ReadReg(source_a + 1);
    } else {
        handle = MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)));
        lod = ReadReg(source_a);
    }

    const bool needs_num_mips = ((mask >> 3) & 1U) != 0;
    const IR::Value query = ir.ImageQueryDimension(handle, lod, ir.Imm1(!needs_num_mips));

    std::array<IR::U32, 4> results{};
    u32 out_idx = 0;
    for (u32 elem = 0; elem < 4; ++elem) {
        if (((mask >> elem) & 1U) != 0) {
            results[out_idx++] = IR::U32{ir.CompositeExtract(query, elem)};
        }
    }
    WriteSplitResults(insn.Bits(16, 8), insn.Bits(64, 8), results, out_idx,
                      [&](u32 reg, const IR::U32& val) { WriteReg(reg, val, guard); });
    return {};
}

TranslateOutcome AmpereTranslator::TranslateTxd(const Instruction& insn, u32 opcode,
                                                const GuardState& guard) {
    const u32 dimension = insn.Bits(61, 3);
    const auto tex_type = MapTexType(dimension);
    if (!tex_type || (dimension != 0 && dimension != 1 && dimension != 4 && dimension != 5)) {
        return Fail("TXD: unsupported texture dimension");
    }
    const u32 mask = insn.Bits(72, 4);
    if (mask == 0) {
        return Fail("TXD: empty mask");
    }

    const u32 source_a = insn.Bits(24, 8);
    const u32 source_b = insn.Bits(32, 8);
    const u32 num_coords = (dimension == 0) ? 1U : (dimension == 5) ? 3U : 2U;
    std::array<IR::U32, 4> coord_regs{};
    for (u32 i = 0; i < num_coords; ++i) {
        coord_regs[i] = ReadReg(source_a + i);
    }
    const IR::Value coords = MakeFloatTexCoords(ir, coord_regs, dimension);

    const u32 num_derivatives = (dimension == 0 || dimension == 4) ? 1U : 2U;
    const auto read_f = [&](u32 r) { return ir.BitCast<IR::F32>(ReadReg(r)); };
    const IR::Value derivatives =
        num_derivatives == 1
            ? ir.CompositeConstruct(read_f(source_b), read_f(source_b + 1))
            : ir.CompositeConstruct(read_f(source_b), read_f(source_b + 1), read_f(source_b + 2),
                                    read_f(source_b + 3));

    const IR::Value handle =
        opcode == 0xf6c ? IR::Value{ReadReg(insn.Bits(40, 6), true)}
                        : MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)));

    IR::TextureInstInfo info{};
    info.type.Assign(*tex_type);
    info.num_derivatives.Assign(num_derivatives);
    const IR::Value sample =
        ir.ImageGradient(handle, coords, derivatives, IR::Value{}, IR::F32{}, info);

    std::array<IR::F32, 4> f_results{};
    u32 count = 0;
    for (u32 elem = 0; elem < 4; ++elem) {
        if (((mask >> elem) & 1U) != 0) {
            f_results[count++] = IR::F32{ir.CompositeExtract(sample, elem)};
        }
    }
    WriteFloatTexResults(ir, insn.Bits(16, 8), insn.Bits(64, 8), f_results, count, false,
                         [&](u32 reg, const IR::U32& val) { WriteReg(reg, val, guard); });
    return {};
}

TranslateOutcome AmpereTranslator::TranslateTmml(const Instruction& insn, u32 opcode,
                                                 const GuardState& guard) {
    const u32 dimension = insn.Bits(61, 3);
    const auto tex_type = MapTexType(dimension);
    constexpr std::array<u32, 4> coord_counts{1, 2, 3, 3};
    if (!tex_type || dimension >= 4) {
        return Fail("TMML: unsupported texture dimension");
    }
    const u32 mask = insn.Bits(72, 4);
    if (mask == 0 || (mask & 0b1100U) != 0) {
        return Fail("TMML: unsupported mask");
    }

    const u32 source_a = insn.Bits(24, 8);
    const u32 source_b = insn.Bits(32, 8);
    const u32 coordinates = coord_counts[dimension];
    const u32 in_a =
        (source_b == INVALID_REG || opcode == 0x36a) ? coordinates : (coordinates + 1) / 2;

    std::array<IR::U32, 4> coord_regs{};
    for (u32 i = 0; i < coordinates; ++i) {
        const u32 reg = i < in_a ? (source_a + i) : (source_b + (i - in_a));
        coord_regs[i] = ReadReg(reg);
    }
    const IR::Value coords = MakeFloatTexCoords(ir, coord_regs, dimension);

    IR::Value handle;
    if (opcode == 0xb69) {
        handle = MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)));
    } else if (opcode == 0xf69) {
        handle = ReadReg(insn.Bits(40, 6), true);
    } else {
        handle = ReadReg(source_b);
    }

    IR::TextureInstInfo info{};
    info.type.Assign(*tex_type);
    const IR::Value sample = ir.ImageQueryLod(handle, coords, info);

    std::array<IR::U32, 4> results{};
    u32 out_idx = 0;
    for (u32 elem = 0; elem < 4; ++elem) {
        if (((mask >> elem) & 1U) == 0) {
            continue;
        }
        const IR::F32 val{ir.CompositeExtract(sample, elem)};
        results[out_idx++] =
            elem < 2 ? IR::U32{ir.ConvertFToU(32, ir.FPMul(val, ir.Imm32(256.0f)))}
                     : ir.BitCast<IR::U32>(val);
    }
    WriteSplitResults(insn.Bits(16, 8), insn.Bits(64, 8), results, out_idx,
                      [&](u32 reg, const IR::U32& val) { WriteReg(reg, val, guard); });
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSuld(const Instruction& insn, u32,
                                                 const GuardState& guard) {
    const u32 dimension = insn.Bits(61, 3);
    const auto surf_type = MapSurfaceType(dimension);
    const u32 channels = insn.Bits(72, 4);
    if (!surf_type || channels == 0) {
        return Fail("SULD: invalid surface dimension or channel mask");
    }

    const IR::Value handle = MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)));
    const IR::Value coords = MakeSurfaceCoords(
        ir, insn.Bits(24, 8), dimension, [this](u32 reg) { return ReadReg(reg); });

    IR::TextureInstInfo info{};
    info.type.Assign(*surf_type);
    info.image_format.Assign(ImageFormat::Typeless);
    const IR::Value result = ir.ImageRead(handle, coords, info);

    const u32 dest = insn.Bits(16, 8);
    u32 out_idx = 0;
    for (u32 comp = 0; comp < 4; ++comp) {
        if (((channels >> comp) & 1U) == 0) {
            continue;
        }
        WriteReg(dest == INVALID_REG ? INVALID_REG : dest + out_idx,
                 IR::U32{ir.CompositeExtract(result, comp)}, guard);
        ++out_idx;
    }
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSust(const Instruction& insn, u32,
                                                 const GuardState&) {
    const u32 dimension = insn.Bits(61, 3);
    const auto surf_type = MapSurfaceType(dimension);
    const u32 channels = insn.Bits(72, 4);
    if (!surf_type || channels == 0) {
        return Fail("SUST: invalid surface dimension or channel mask");
    }

    const IR::Value handle = MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)));
    const IR::Value coords = MakeSurfaceCoords(
        ir, insn.Bits(24, 8), dimension, [this](u32 reg) { return ReadReg(reg); });

    IR::TextureInstInfo info{};
    info.type.Assign(*surf_type);
    info.image_format.Assign(ImageFormat::Typeless);

    const u32 data_reg = insn.Bits(32, 8);
    IR::Value color;
    if (channels == 0xfU) {
        color = ir.CompositeConstruct(ReadReg(data_reg), ReadReg(data_reg + 1),
                                      ReadReg(data_reg + 2), ReadReg(data_reg + 3));
    } else {
        const IR::Value texel = ir.ImageRead(handle, coords, info);
        std::array<IR::U32, 4> comps{};
        u32 src_idx = 0;
        for (u32 comp = 0; comp < 4; ++comp) {
            comps[comp] = ((channels >> comp) & 1U) != 0
                              ? ReadReg(data_reg + src_idx++)
                              : IR::U32{ir.CompositeExtract(texel, comp)};
        }
        color = ir.CompositeConstruct(comps[0], comps[1], comps[2], comps[3]);
    }
    ir.ImageWrite(handle, coords, color, info);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSuatom(const Instruction& insn, u32,
                                                   const GuardState& guard) {
    const u32 dimension = insn.Bits(61, 3);
    const auto surf_type = MapSurfaceType(dimension);
    const u32 operation = insn.Bits(87, 4);
    if (!surf_type || operation > 8) {
        return Fail("SUATOM: invalid surface dimension or atomic op");
    }

    const IR::U32 handle = IR::U32{MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)))};
    const IR::Value coords = MakeSurfaceCoords(
        ir, insn.Bits(24, 8), dimension, [this](u32 reg) { return ReadReg(reg); });
    const IR::Value op_b = ReadReg(insn.Bits(32, 8));
    const bool is_signed = insn.Bits(73, 3) == 1;

    IR::TextureInstInfo info{};
    info.type.Assign(*surf_type);
    info.image_format.Assign(ImageFormat::R32_UINT);
    const IR::Value result =
        ApplyImageAtomic(ir, handle, coords, op_b, info, operation, is_signed);
    WriteReg(insn.Bits(16, 8), IR::U32{result}, guard);
    return {};
}

TranslateOutcome AmpereTranslator::TranslateSured(const Instruction& insn, u32,
                                                  const GuardState&) {
    const u32 dimension = insn.Bits(61, 3);
    const auto surf_type = MapSurfaceType(dimension);
    const u32 type = insn.Bits(73, 3);
    const u32 operation = insn.Bits(87, 4);
    if (!surf_type || type > 1 || operation > 7 || operation == 3 || operation == 4) {
        return Fail("SURED: invalid surface dimension, type, or reduction op");
    }

    const IR::U32 handle = IR::U32{MakeBoundHandle(ir, env, insn, RemapCbufBank(insn.Bits(54, 5)))};
    const IR::Value coords = MakeSurfaceCoords(
        ir, insn.Bits(24, 8), dimension, [this](u32 reg) { return ReadReg(reg); });
    const IR::Value op_b = ReadReg(insn.Bits(32, 8));

    IR::TextureInstInfo info{};
    info.type.Assign(*surf_type);
    info.image_format.Assign(ImageFormat::R32_UINT);
    (void)ApplyImageAtomic(ir, handle, coords, op_b, info, operation, type == 1);
    return {};
}

} // namespace Shader::Ampere::Translate
