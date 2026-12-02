// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shader_recompiler/frontend/ampere/lower_context.h"

namespace Shader::Ampere::detail {

inline u32 LookupTextureSwizzle(u32 mask, bool split) {
    constexpr std::array<u32, 8> rg_masks{1, 2, 4, 8, 3, 9, 10, 12};
    constexpr std::array<u32, 5> rgba_masks{7, 11, 13, 14, 15};
    if (split) {
        for (u32 i = 0; i < rgba_masks.size(); ++i) {
            if (rgba_masks[i] == mask) return i;
        }
    } else {
        for (u32 i = 0; i < rg_masks.size(); ++i) {
            if (rg_masks[i] == mask) return i;
        }
    }
    return ~0U;
}

inline StepOutcome LowerSuld(LoweringState& s) {
    const u32 binding = s.insn.Bits(54, 5);
    const u32 offset = s.insn.Bits(40, 14);
    const u32 coordinate = s.insn.Bits(24, 8);
    const u32 channels = s.insn.Bits(72, 4);
    const u32 dimension = s.insn.Bits(61, 3);
    const u32 coordinates = dimension <= 1 ? 1U : dimension <= 3 ? 2U : 3U;
    if ((s.insn.words[2] & ~0xf00U) != 0x001e0000 || channels == 0 || dimension > 5 ||
        binding >= 18 || offset > 0x1fff || s.insn.Bits(59, 2) || s.dest == 255 ||
        (coordinate == 255 ? coordinates > 1 : coordinate + coordinates > 255)) {
        return s.Fail("native formatted surface load mode");
    }
    if (!s.BindTextureBuffer(binding)) return s.Fail("native surface descriptor buffer conflict");
    s.Emit(s.Base(0xeb00000000000000ULL) | (u64{coordinate} << 8) | (u64{channels} << 20) |
           (u64{dimension} << 33) | (u64{offset} << 36) | (u64{1} << 51));
    return StepOutcome::Continue;
}

inline StepOutcome LowerSust(LoweringState& s) {
    const u32 binding = s.insn.Bits(54, 5);
    const u32 offset = s.insn.Bits(40, 14);
    const u32 data = s.insn.Bits(32, 8);
    const u32 coordinate = s.insn.Bits(24, 8);
    const u32 dimension = s.insn.Bits(61, 3);
    const u32 channels = s.insn.Bits(72, 4);
    const u32 coordinates = dimension <= 1 ? 1U : dimension <= 3 ? 2U : 3U;
    const u32 mode = s.insn.words[2] & ~0xf00U;
    const bool strong = mode == 0x0010a000;
    if ((mode != 0x00100000 && !strong) || channels == 0 || dimension > 5 || binding >= 18 ||
        offset > 0x1fff || s.insn.Bits(59, 2) || data > 252 ||
        (coordinate == 255 ? coordinates > 1 : coordinate + coordinates > 255)) {
        return s.Fail("native formatted surface store mode");
    }
    const bool bindless = !s.BindTextureBuffer(binding);
    if (bindless) {
        s.Emit(0x4c98000000070000ULL | 250 | (u64{15} << 39) | (u64{offset} << 20) |
               (u64{binding} << 34));
    }
    if (strong) s.Emit(0xef98000000000000ULL | s.predicate | (u64{1} << 8));
    s.Emit(0xeb20000000000000ULL | s.predicate | data | (u64{coordinate} << 8) |
           (u64{channels} << 20) | (u64{dimension} << 33) |
           (bindless ? u64{250} << 39 : (u64{offset} << 36) | (u64{1} << 51)));
    if (strong) s.Emit(0xef98000000000000ULL | s.predicate | (u64{1} << 8));
    return StepOutcome::Continue;
}

inline StepOutcome LowerSuatom(LoweringState& s) {
    const u32 binding = s.insn.Bits(54, 5);
    const u32 offset = s.insn.Bits(40, 14);
    const u32 data = s.insn.Bits(32, 8);
    const u32 coordinate = s.insn.Bits(24, 8);
    const u32 dimension = s.insn.Bits(61, 3);
    const u32 operation = s.insn.Bits(87, 3);
    const u32 coordinates = dimension <= 1 ? 1U : dimension <= 3 ? 2U : 3U;
    if ((s.insn.words[2] & ~0x03800000U) != 0x001ee000U || (operation != 0 && operation != 6) ||
        dimension > 5 || binding >= 18 || offset > 0x1fff || s.insn.Bits(59, 2) ||
        (coordinate == 255 ? coordinates > 1 : coordinate + coordinates > 255)) {
        return s.Fail("native surface reduction mode");
    }
    if (!s.BindTextureBuffer(binding)) return s.Fail("native surface descriptor buffer conflict");
    s.Emit(s.Base(0xea00000000000000ULL) | (u64{coordinate} << 8) | (u64{data} << 20) |
           (u64{operation} << 29) | (u64{dimension} << 33) | (u64{offset} << 36));
    return StepOutcome::Continue;
}

inline StepOutcome LowerSured(LoweringState& s) {
    const u32 coordinate = s.insn.Bits(24, 8);
    const u32 data = s.insn.Bits(32, 8);
    const u32 offset = s.insn.Bits(40, 14);
    const u32 binding = s.insn.Bits(54, 5);
    const u32 dimension = s.insn.Bits(61, 3);
    const u32 type = s.insn.Bits(73, 3);
    const u32 operation = s.insn.Bits(87, 4);
    const u32 coordinates = dimension <= 1 ? 1U : dimension <= 3 ? 2U : 3U;
    if ((s.insn.words[2] & ~((7U << 9) | (15U << 23))) != 0x0010e000 || s.insn.Bits(59, 2) ||
        dimension > 5 || type > 1 || operation > 7 || operation == 3 || operation == 4 ||
        binding >= 18 || offset > 0x1fff ||
        (coordinate == 255 ? coordinates > 1 : coordinate + coordinates > 255) ||
        (data >= 253 && data != 255)) {
        return s.Fail("native surface reduction mode");
    }
    if (!s.BindTextureBuffer(binding)) return s.Fail("native surface descriptor buffer conflict");
    s.Emit(0xea00000000000000ULL | s.predicate | 255 | (u64{coordinate} << 8) | (u64{data} << 20) |
           (u64{operation} << 29) | (u64{dimension} << 33) | (u64{offset} << 36) |
           (u64{type} << 51));
    return StepOutcome::Continue;
}

inline StepOutcome LowerTxd(LoweringState& s) {
    const bool bindless = s.opcode == 0xf6c;
    const u32 handle = bindless ? s.UniformRegister(s.insn.Bits(40, 6)) : 255;
    const u32 binding = s.insn.Bits(54, 5);
    const u32 offset = s.insn.Bits(40, 14);
    const u32 coordinates = s.insn.Bits(24, 8);
    const u32 derivatives = s.insn.Bits(32, 8);
    const u32 dimension = s.insn.Bits(61, 3);
    const u32 high = s.insn.Bits(64, 8);
    const u32 mask = s.insn.Bits(72, 4);
    const u32 channels = static_cast<u32>(std::popcount(mask));
    if ((s.insn.words[2] & ~(0xfffU | (1U << 26))) != (bindless ? 0x081e0000U : 0x001e0000U) ||
        mask == 0 || s.insn.Bits(59, 2) || (dimension != 1 && dimension != 5) ||
        (bindless ? (handle >= 248 || s.insn.Bits(46, 13) || derivatives > 244 || coordinates > 245)
                  : (binding >= 18 || offset > 0x1fff)) ||
        (channels > 1 && (s.dest & 1)) || s.dest >= 248 || (channels <= 2 && high != 255) ||
        (high != 255 && ((channels > 3 && (high & 1)) || high >= 248)) || coordinates >= 248 ||
        derivatives >= 247) {
        return s.Fail("native gradient texture mode");
    }
    if (!bindless && !s.BindTextureBuffer(binding)) {
        return s.Fail("native texture descriptor buffer conflict");
    }
    const bool consecutive = !bindless && (channels <= 2 || high == s.dest + 2);
    const u64 target = consecutive ? s.dest : 248;
    if (bindless) {
        s.MovPred(248, handle);
        for (u32 i = 0; i < (dimension == 5 ? 3U : 2U); ++i) {
            s.MovPred(249 + i, coordinates + i);
        }
    }
    s.Emit((bindless ? 0xde40000000000000ULL : 0xde00000000000000ULL) | s.predicate | target |
           (u64{bindless ? 248U : coordinates} << 8) | (u64{derivatives} << 20) |
           (u64{dimension == 5 ? 3U : 2U} << 28) | (u64{mask} << 31) |
           (bindless ? 0ULL : u64{offset} << 36) | (u64{s.insn.Bits(90, 1)} << 49) |
           (u64{7} << 51));
    if (!consecutive) {
        s.EmitCopyTextureResults(248, channels, high, true);
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerTxq(LoweringState& s) {
    const bool bindless = s.opcode == 0x370;
    const u32 binding = s.insn.Bits(54, 5);
    const u32 mask = s.insn.Bits(72, 4);
    const u32 components = static_cast<u32>(std::popcount(mask));
    const u32 second_dest = s.insn.Bits(64, 8);
    const bool direct = second_dest == 255;
    if (s.insn.Bits(59, 5) != (bindless ? 1U : 0U) || mask == 0 || (direct && components > 2) ||
        s.insn.Bits(76, 14) || s.insn.Bits(91, 1) || (!bindless && binding >= 18) ||
        (bindless && (s.insn.Bits(32, 27) || s.insn.Bits(24, 8) >= 245)) ||
        (!direct && (second_dest >= 245 || s.dest >= 245)) || s.insn.Bits(40, 14) > 0x1fff ||
        (direct && components == 2 && (s.dest & 1)) || s.dest >= 254) {
        return s.Fail("native texture dimension query mode");
    }
    if (!bindless && !s.BindTextureBuffer(binding)) {
        return s.Fail("native texture descriptor buffer conflict");
    }
    s.Emit((bindless ? 0xdf50000000000000ULL : 0xdf48000000000000ULL) | s.predicate |
           (direct ? s.dest : 250) | (u64{s.insn.Bits(24, 8)} << 8) | (u64{1} << 22) |
           (u64{mask} << 31) | (u64{bindless ? 0U : s.insn.Bits(40, 14)} << 36) |
           (u64{s.insn.Bits(90, 1)} << 49));
    if (!direct) {
        s.EmitCopyTextureResults(250, components, second_dest);
    }
    return StepOutcome::Continue;
}

inline void EmitTld250(LoweringState& s, u32 handle_reg, u32 source_a, u32 source_b, u32 dimension,
                       u32 mask, u32 second_dest) {
    const bool array = dimension == 5;
    const bool volume = dimension == 2;
    s.MovPred(250, source_a);
    if (array || volume) s.MovPred(251, source_a + 1);
    if (dimension != 0) s.MovPred(array || volume ? 252 : 251, source_b);
    s.Emit(0xdd00000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{handle_reg} << 20) |
           (u64{array ? 3U : volume ? 4U : dimension == 0 ? 0U : 2U} << 28) | (u64{mask} << 31) |
           (u64{s.insn.Bits(90, 1)} << 49) | (u64{7} << 51));
    s.EmitCopyTextureResults(250, static_cast<u32>(std::popcount(mask)), second_dest);
}

inline StepOutcome EmitTldScrSecondBuffer(LoweringState& s, u32 binding, u32 source_a, u32 source_b,
                                          u32 dimension, u32 mask, u32 second_dest, bool level,
                                          bool offsets) {
    if (level || offsets) return s.Fail("native texture descriptor buffer conflict");
    const bool array = dimension == 5;
    const bool volume = dimension == 2;
    s.MovPred(250, source_a);
    if (array || volume) s.MovPred(251, source_a + 1);
    if (dimension != 0) s.MovPred(array || volume ? 252 : 251, source_b);
    s.Emit(0x4c98000000070000ULL | 253 | (u64{15} << 39) | (u64{s.insn.Bits(40, 14)} << 20) |
           (u64{binding} << 34));
    s.Emit(0xdd00000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{253} << 20) |
           (u64{array ? 3U : volume ? 4U : dimension == 0 ? 0U : 2U} << 28) | (u64{mask} << 31) |
           (u64{s.insn.Bits(90, 1)} << 49) | (u64{7} << 51));
    s.EmitCopyTextureResults(250, static_cast<u32>(std::popcount(mask)), second_dest);
    return StepOutcome::Continue;
}

inline StepOutcome EmitTldScrArrayLevel(LoweringState& s, u32 source_a, u32 source_b, u32 mask,
                                        u32 second_dest) {
    for (u32 i = 0; i < 2; ++i) {
        s.MovPred(250 + i, source_a + i);
        s.MovPred(252 + i, source_b + i);
    }
    s.Emit(0xdc00000000000000ULL | s.predicate | 246 | (u64{250} << 8) | (u64{253} << 20) |
           (u64{3} << 28) | (u64{mask} << 31) | (u64{s.insn.Bits(40, 14)} << 36) |
           (u64{s.insn.Bits(90, 1)} << 49) | (u64{7} << 51) | (u64{1} << 55));
    s.EmitCopyTextureResults(246, static_cast<u32>(std::popcount(mask)), second_dest, true);
    return StepOutcome::Continue;
}

inline StepOutcome LowerTldScr(LoweringState& s) {
    u32 mask = s.insn.Bits(72, 4);
    const bool level = s.insn.Bits(87, 3) == 3;
    const bool offsets = s.insn.Bits(76, 1) != 0;
    const u32 dimension = s.insn.Bits(61, 3);
    const bool array = dimension == 5;
    const bool volume = dimension == 2;
    const u32 source_a = s.insn.Bits(24, 8);
    u32 source_b = s.insn.Bits(32, 8);
    u32 second_dest = s.insn.Bits(64, 8);
    if (second_dest == 255 && (mask == 5 || mask == 6)) {
        mask |= 8;
        second_dest = 246;
    }
    const bool split = second_dest != 255;
    const u32 swizzle = LookupTextureSwizzle(mask, split);
    if (!s.insn.Bits(60, 1) || (dimension != 0 && dimension != 1 && !array && !volume) ||
        swizzle == ~0U || (s.insn.Bits(76, 5) & ~1U) ||
        (offsets && (dimension != 1 || (source_a & 1) || source_a >= 254 || source_b == 255 ||
                     (level && ((source_b & 1) || source_b >= 254)))) ||
        s.insn.Bits(81, 3) != 7 || (s.insn.Bits(87, 3) != 1 && !level) || (level && volume) ||
        (level && dimension == 1 && ((source_a & 1) || source_a >= 254)) ||
        (level && array && ((source_b & 1) || source_b >= 254)) || s.insn.Bits(59, 1) ||
        s.insn.Bits(40, 14) > 0x1fff || s.insn.Bits(54, 5) >= 18 || s.dest == 255 ||
        (mask & (mask - 1) && ((s.dest & 1) || s.dest >= 254)) ||
        (split && mask == 15 && ((second_dest & 1) || second_dest >= 254)) ||
        (array && ((source_a & 1) || source_a >= 249)) ||
        (volume && ((source_a & 1) || source_a >= 254))) {
        return s.Fail("native texel fetch mode or descriptor binding");
    }
    const u32 binding = s.insn.Bits(54, 5);
    if (!s.BindTextureBuffer(binding)) {
        return EmitTldScrSecondBuffer(s, binding, source_a, source_b, dimension, mask, second_dest,
                                      level, offsets);
    }
    if (array && level) {
        return EmitTldScrArrayLevel(s, source_a, source_b, mask, second_dest);
    }
    if (array) {
        s.MovPred(250, source_a + 1);
        s.MovPred(251, source_b);
        source_b = 250;
    }
    s.Emit(0xda00000000000000ULL | s.predicate | s.dest | (u64{source_a} << 8) |
           (u64{source_b} << 20) | (u64{second_dest} << 28) |
           (u64{s.insn.Bits(40, 14)} << 36) | (u64{s.insn.Bits(90, 1)} << 49) |
           (u64{swizzle} << 50) |
           (u64{offsets ? (level ? 12U : 4U)
                : array ? 8U
                : volume ? 7U
                : dimension == 0 ? (level ? 1U : 0U)
                                 : (level ? 5U : 2U)}
            << 53));
    return StepOutcome::Continue;
}

inline StepOutcome LowerTldBindless(LoweringState& s) {
    constexpr std::array<u32, 8> coordinate_count{1, 2, 3, 0, 0, 3, 0, 0};
    constexpr std::array<u32, 8> maxwell_type{0, 2, 4, 0, 0, 3, 0, 0};
    const u32 mask = s.insn.Bits(72, 4);
    const u32 second_dest = s.insn.Bits(64, 8);
    const u32 source_a = s.insn.Bits(24, 8);
    const u32 source_b = s.insn.Bits(32, 8);
    const u32 dimension = s.insn.Bits(61, 3);
    const u32 coordinates = coordinate_count[dimension];
    const u32 count = coordinates + 1;
    const u32 in_a = (count + 1) / 2;
    if (coordinates == 0 || !s.insn.Bits(59, 1) || !s.insn.Bits(60, 1) || s.insn.Bits(40, 19) ||
        s.insn.Bits(76, 5) || s.insn.Bits(81, 3) != 7 || s.insn.Bits(87, 3) != 1 ||
        s.insn.Bits(91, 1) || mask == 0 || source_a == 255 || source_a + in_a > 246 ||
        source_b == 255 || source_b + (count - in_a) > 246) {
        return s.Fail("native bindless texel fetch mode");
    }
    const auto value = [&](u32 i) { return i < in_a ? source_a + i : source_b + (i - in_a); };
    for (u32 i = 0; i < coordinates; ++i) s.MovPred(250 + i, value(i));
    s.MovPred(246, value(coordinates));
    s.Emit(0xdd00000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{246} << 20) |
           (u64{maxwell_type[dimension]} << 28) | (u64{mask} << 31) |
           (u64{s.insn.Bits(90, 1)} << 49) | (u64{7} << 51));
    s.EmitCopyTextureResults(250, static_cast<u32>(std::popcount(mask)), second_dest);
    return StepOutcome::Continue;
}

inline StepOutcome LowerTldUniform(LoweringState& s) {
    const u32 handle = s.UniformRegister(s.insn.Bits(40, 6));
    const u32 mask = s.insn.Bits(72, 4);
    const u32 second_dest = s.insn.Bits(64, 8);
    const u32 source_a = s.insn.Bits(24, 8);
    const u32 source_b = s.insn.Bits(32, 8);
    const u32 dimension = s.insn.Bits(61, 3);
    const bool array = dimension == 5;
    const bool volume = dimension == 2;
    const bool multisample = s.insn.Bits(78, 1) != 0;
    const bool split = second_dest != 255;
    const u32 components = static_cast<u32>(std::popcount(mask));
    if (handle == ~0U || handle >= 246 || s.insn.Bits(46, 13) || !s.insn.Bits(91, 1) ||
        !s.insn.Bits(60, 1) || s.insn.Bits(59, 1) || (s.insn.Bits(76, 5) & ~4U) ||
        (multisample && (dimension != 1 || source_b >= 246)) ||
        s.insn.Bits(81, 3) != 7 || s.insn.Bits(87, 3) != 1 ||
        (dimension != 0 && dimension != 1 && !array && !volume) || mask == 0 ||
        ((array || volume || multisample) && source_a >= 245) ||
        (s.dest != 255 && s.dest + (split ? 2 : components) > 246) ||
        (split && components > 2 && second_dest + components - 2 > 246)) {
        return s.Fail("native bindless texel fetch mode");
    }
    s.MovPred(246, handle);
    if (!multisample) {
        EmitTld250(s, 246, source_a, source_b, dimension, mask, second_dest);
        return StepOutcome::Continue;
    }
    s.MovPred(250, source_a);
    s.MovPred(251, source_a + 1);
    s.MovPred(247, source_b);
    s.Emit(0xdd00000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{246} << 20) |
           (u64{2} << 28) | (u64{mask} << 31) | (u64{s.insn.Bits(90, 1)} << 49) |
           (u64{1} << 50) | (u64{7} << 51));
    s.EmitCopyTextureResults(250, components, second_dest);
    return StepOutcome::Continue;
}

inline StepOutcome LowerTmml(LoweringState& s) {
    const bool bindless = s.opcode != 0xb69;
    const u32 handle = s.opcode == 0xf69 ? s.UniformRegister(s.insn.Bits(40, 6))
                     : s.opcode == 0x36a ? s.insn.Bits(32, 8)
                                         : 255;
    const u32 mask = s.insn.Bits(72, 4);
    const u32 second_dest = s.insn.Bits(64, 8);
    const u32 source_a = s.insn.Bits(24, 8);
    const u32 source_b = s.insn.Bits(32, 8);
    const u32 binding = s.insn.Bits(54, 5);
    const u32 dimension = s.insn.Bits(61, 3);
    constexpr std::array<u32, 4> coordinate_count{1, 2, 3, 3};
    const u32 coordinates = dimension < 4 ? coordinate_count[dimension] : 0;
    const u32 in_a =
        source_b == 255 || s.opcode == 0x36a ? coordinates : (coordinates + 1) / 2;
    if (coordinates == 0 || s.insn.Bits(76, 4) || s.insn.Bits(80, 10) || mask == 0 ||
        s.insn.Bits(59, 1) != (s.opcode == 0x36a ? 1U : 0U) || source_a + in_a > 246 ||
        (in_a < coordinates && source_b + (coordinates - in_a) > 246) ||
        (s.opcode == 0xf69 && (handle >= 246 || s.insn.Bits(46, 13) || !s.insn.Bits(91, 1))) ||
        (s.opcode == 0x36a && (handle >= 246 || s.insn.Bits(40, 19) || s.insn.Bits(91, 1))) ||
        (!bindless && (s.insn.Bits(40, 14) > 0x1fff || binding >= 18 ||
                       (s.result.required_texture_buffer != ~0U &&
                        s.result.required_texture_buffer != binding)))) {
        return s.Fail("native texture LOD query mode");
    }
    if (!bindless) s.result.required_texture_buffer = binding;
    for (u32 i = 0; i < coordinates; ++i) {
        s.MovPred(250 + i, i < in_a ? source_a + i : source_b + (i - in_a));
    }
    if (bindless) s.MovPred(246, handle);
    s.Emit((bindless ? 0xdf60000000000000ULL : 0xdf58000000000000ULL) | s.predicate | 250 |
           (u64{250} << 8) | (u64{bindless ? 246U : 255U} << 20) | (u64{dimension * 2} << 28) |
           (u64{mask} << 31) | (u64{bindless ? 0U : s.insn.Bits(40, 14)} << 36) |
           (u64{s.insn.Bits(90, 1)} << 49));
    s.EmitCopyTextureResults(250, static_cast<u32>(std::popcount(mask)), second_dest);
    return StepOutcome::Continue;
}

inline bool IsNonWritingOpForGatherScan(u32 op) {
    switch (op) {
    case 0x947: case 0x945: case 0x918: case 0x91a: case 0xb9b: case 0x59f: case 0x386: case 0x986:
    case 0x388: case 0x988: case 0x992: case 0xb1d: case 0x948: case 0x348: case 0x941: case 0x942:
    case 0x95b:
        return true;
    default:
        return (op & 0x1ff) == 0x00c || (op & 0x1ff) == 0x00b;
    }
}

inline u32 GatherDefRegCount(const Instruction& def, u32 op) {
    const u32 width = def.Bits(73, 3);
    switch (op) {
    case 0x225: case 0x625: case 0x825: case 0x805: case 0x23c:
        return 2U;
    case 0x305:
        return def.Bits(75, 2) == 3 ? 2U : 1U;
    case 0x381: case 0x981: case 0x983: case 0x984:
        return WidthToRegCount(width);
    case 0x321:
        return def.Bits(74, 2) + 1U;
    case 0x83b:
        return 1U << def.Bits(72, 2);
    case 0xb82:
        return width == 5 ? 2U : 1U;
    default:
        return 1U;
    }
}

inline StepOutcome FindGatherOffsetImm(LoweringState& s, u32 scan_reg, std::optional<u32>& imm) {
    for (u32 cursor = s.index; cursor > 0;) {
        if (std::ranges::any_of(s.relocations, [cursor](const Relocation& r) {
                return r.target == static_cast<s64>(cursor);
            })) {
            break;
        }
        const auto& def = s.code[--cursor];
        if (def.Bits(12, 4) == 15) continue;
        const u32 op = def.Bits(0, 12);
        const u32 target = def.Bits(16, 8);
        if (op == 0x94d || op == 0x950 || op == 0x944 || op == 0x943) break;
        if (IsNonWritingOpForGatherScan(op)) continue;
        if (op == 0xb63 || op == 0xb6c || op == 0xf6c) {
            const u32 count = static_cast<u32>(std::popcount(def.Bits(72, 4)));
            const u32 high = def.Bits(64, 8);
            const bool packed = op == 0xb63 && def.Bits(79, 1) != 0;
            const u32 first_count = op == 0xb63
                                      ? (packed ? (high == 255 ? (count + 1) / 2 : 1U)
                                                : (high == 255 ? count : (std::min)(count, 2U)))
                                      : (std::min)((std::max)(count, 1U), 2U);
            const u32 second_count =
                packed ? (count > 2 ? 1U : 0U) : (count > 2 ? count - 2 : 0U);
            if ((target != 255 && scan_reg >= target && scan_reg < target + first_count) ||
                (high != 255 && scan_reg >= high && scan_reg < high + second_count)) {
                break;
            }
            continue;
        }
        const u32 count = GatherDefRegCount(def, op);
        if (target == 255 || scan_reg < target || scan_reg >= target + count) continue;
        const bool move = op == 0x802 && !def.Bits(24, 8) && def.words[2] == 0xf00;
        const bool imad = op == 0x424 && def.Bits(24, 8) == 255 && def.words[2] == 0x078e00ff;
        if ((!move && !imad) ||
            (def.Bits(12, 4) != 7 && def.Bits(12, 4) != s.native_predicate) ||
            (def.words[3] & 0xc00001ffU)) {
            break;
        }
        for (u32 shift = 0; shift < 32; shift += 8) {
            const u32 value = (def.words[1] >> shift) & 255;
            if (value > 31 && value < 224) {
                return s.Fail("native per-tap gather offset range");
            }
        }
        imm = def.words[1];
        break;
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerTld4(LoweringState& s) {
    const bool bindless = s.opcode == 0xf63;
    const u32 handle = bindless ? s.UniformRegister(s.insn.Bits(40, 6)) : 255;
    const u32 mask = s.insn.Bits(72, 4);
    const u32 second_dest = s.insn.Bits(64, 8);
    const u32 source_a = s.insn.Bits(24, 8);
    const u32 source_b = s.insn.Bits(32, 8);
    const u32 binding = s.insn.Bits(54, 5);
    const bool array = s.insn.Bits(61, 3) == 5;
    const u32 offset_mode = s.insn.Bits(76, 2);
    const bool depth = s.insn.Bits(78, 1) != 0;
    const u32 coordinates = array ? 3U : 2U;
    const u32 meta = (offset_mode == 1 ? 1U : offset_mode == 2 ? 2U : 0U) + (depth ? 1U : 0U);
    const u32 in_a = meta ? coordinates : (coordinates + 1) / 2;
    const u32 in_b = meta ? meta : coordinates - in_a;
    if ((s.insn.Bits(61, 3) != 1 && !array) || offset_mode == 3 || s.insn.Bits(79, 1) ||
        s.insn.Bits(81, 3) != 7 || s.insn.Bits(59, 1) || (bindless && (offset_mode || depth)) ||
        (offset_mode && source_b == 255) ||
        (source_a != 255 &&
         source_a + in_a > ((array || meta) ? s.shadow_boundary : 246U)) ||
        (source_b != 255 && source_b + in_b > 246) || s.insn.Bits(89, 1) || mask == 0 ||
        (bindless ? (handle >= 246 || s.insn.Bits(46, 13) || !s.insn.Bits(91, 1))
                  : (s.insn.Bits(40, 14) > 0x1fff || binding >= 18))) {
        return s.Fail("native texture gather mode");
    }
    const bool second_buffer = !bindless && !s.BindTextureBuffer(binding);
    const auto element = [](u32 base, u32 offset) { return base == 255 ? 255U : base + offset; };
    for (u32 i = 0; i < coordinates; ++i) {
        const u32 source = i < in_a ? element(source_a, i) : element(source_b, i - in_a);
        s.MovPred(250 + i, source);
    }
    if (second_buffer) {
        s.Emit(0x4c98000000070000ULL | 246 | (u64{15} << 39) |
               (u64{s.insn.Bits(40, 14)} << 20) | (u64{binding} << 34));
    }
    for (u32 i = 0; i < meta; ++i) {
        const u32 reg = element(source_b, i);
        std::optional<u32> imm;
        if (offset_mode == 2 && i < 2) {
            const u32 scan_reg = element(s.code[s.index].Bits(32, 8), i);
            if (FindGatherOffsetImm(s, scan_reg, imm) == StepOutcome::Fail) {
                return StepOutcome::Fail;
            }
        }
        const u32 meta_reg = 246 + (second_buffer ? 1U : 0U) + i;
        if (imm) {
            s.Emit(0x010000000007f000ULL | meta_reg | (u64{*imm} << 20));
        } else {
            s.MovPred(meta_reg, reg);
        }
    }
    if (second_buffer) {
        s.Emit(0xdec0000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{246} << 20) |
               (u64{array ? 3U : 2U} << 28) | (u64{mask} << 31) | (u64{offset_mode} << 36) |
               (u64{s.insn.Bits(87, 2)} << 38) | (u64{s.insn.Bits(90, 1)} << 49) |
               (u64{depth} << 50) | (u64{7} << 51));
    } else if (bindless) {
        s.MovPred(246, handle);
        s.Emit(0xdec0000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{246} << 20) |
               (u64{array ? 3U : 2U} << 28) | (u64{mask} << 31) |
               (u64{s.insn.Bits(87, 2)} << 38) | (u64{s.insn.Bits(90, 1)} << 49) |
               (u64{7} << 51));
    } else {
        s.Emit(0xc800000000000000ULL | s.predicate | 250 | (u64{250} << 8) |
               (u64{meta ? 246U : 255U} << 20) | (u64{array ? 3U : 2U} << 28) |
               (u64{mask} << 31) | (u64{s.insn.Bits(40, 14)} << 36) |
               (u64{s.insn.Bits(90, 1)} << 49) | (u64{depth} << 50) | (u64{7} << 51) |
               (u64{offset_mode} << 54) | (u64{s.insn.Bits(87, 2)} << 56));
    }
    s.EmitCopyTextureResults(250, static_cast<u32>(std::popcount(mask)), second_dest);
    return StepOutcome::Continue;
}

inline bool LowerGeneralTex(LoweringState& s, bool bindless, u32 handle, u32 mask, u32 second_dest,
                            bool depth_compare, u32 dimension, u32 lod, u32 source_a,
                            u32 source_b) {
    constexpr std::array<u32, 8> coordinate_count{1, 2, 3, 3, 2, 3, 0, 4};
    constexpr std::array<u32, 8> maxwell_type{0, 2, 4, 6, 1, 3, 0, 7};
    const bool offsets = s.insn.Bits(76, 1) != 0;
    if (dimension == 6 || s.insn.Bits(77, 1) || s.insn.Bits(81, 3) != 7 ||
        s.insn.Bits(59, 1) != (s.opcode == 0x361 ? 1U : 0U) ||
        (!bindless && (s.insn.Bits(40, 14) > 0x1fff || s.insn.Bits(54, 5) >= 18)) ||
        (lod > 3 && lod != 6 && lod != 7) || (depth_compare && mask != 1) || mask == 0) {
        return false;
    }
    const u32 coordinates = coordinate_count[dimension];
    const bool has_lod = lod == 2 || lod == 3 || lod == 6 || lod == 7;
    const u32 handle_slot = s.opcode == 0x361 ? 1U : 0U;
    const u32 count = coordinates + handle_slot + (has_lod ? 1U : 0U) + (offsets ? 1U : 0U) +
                      (depth_compare ? 1U : 0U);
    const u32 in_a = s.opcode == 0x361 && !s.insn.Bits(60, 1) ? coordinates
                   : count <= 4                                ? (count + 1) / 2
                   : s.opcode == 0x361                         ? coordinates
                                                               : 4U;
    const auto value = [&](u32 i) -> u32 {
        if (i < in_a) return source_a == 255 ? 255U : source_a + i;
        return source_b == 255 ? 255U : source_b + (i - in_a);
    };
    if ((source_a != 255 && source_a + in_a > 246) ||
        (count > in_a && source_b != 255 && source_b + (count - in_a) > 246)) {
        return false;
    }
    const u32 texture_handle = s.opcode == 0x361 ? value(coordinates) : handle;
    if (bindless && texture_handle >= 246) return false;
    const u32 binding = s.insn.Bits(54, 5);
    const bool second_buffer = !bindless && !s.BindTextureBuffer(binding);
    const bool tex_b = bindless || second_buffer;
    for (u32 i = 0; i < coordinates; ++i) s.MovPred(250 + i, value(i));
    u32 meta = 246;
    u32 next = coordinates + handle_slot;
    if (bindless) {
        s.MovPred(meta++, texture_handle);
    } else if (second_buffer) {
        s.Emit(0x4c98000000070000ULL | meta++ | (u64{15} << 39) |
               (u64{s.insn.Bits(40, 14)} << 20) | (u64{binding} << 34));
    }
    if (has_lod) s.MovPred(meta++, value(next++));
    if (offsets) s.MovPred(meta++, value(next++));
    if (depth_compare) s.MovPred(meta++, value(next++));
    if (tex_b) {
        s.Emit(0xde80000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{246} << 20) |
               (u64{maxwell_type[dimension]} << 28) | (u64{mask} << 31) | (u64{offsets} << 36) |
               (u64{lod} << 37) | (u64{s.insn.Bits(90, 1)} << 49) | (u64{depth_compare} << 50) |
               (u64{7} << 51));
    } else {
        s.Emit(0xc000000000000000ULL | s.predicate | 250 | (u64{250} << 8) |
               (u64{meta == 246 ? 255U : 246U} << 20) | (u64{maxwell_type[dimension]} << 28) |
               (u64{mask} << 31) | (u64{s.insn.Bits(40, 14)} << 36) |
               (u64{s.insn.Bits(90, 1)} << 49) | (u64{depth_compare} << 50) | (u64{7} << 51) |
               (u64{offsets} << 54) | (u64{lod} << 55));
    }
    const u32 components = static_cast<u32>(std::popcount(mask));
    const bool split = second_dest != 255;
    if (s.insn.Bits(79, 1)) {
        if (s.dest != 255) {
            s.EmitPackF16Pair(s.predicate, s.DestReg(), 246, 250, 247,
                              components > 1 ? 251U : 255U, false);
        }
        if (components > 2) {
            const u32 target =
                split ? second_dest : (s.dest == 255 ? 255U : s.DestReg() + 1);
            if (target != 255) {
                s.EmitPackF16Pair(s.predicate, target, 246, 252, 247,
                                  components > 3 ? 253U : 255U, false);
            }
        }
        return true;
    }
    s.EmitCopyTextureResults(250, components, second_dest);
    return true;
}

inline StepOutcome LowerTex(LoweringState& s) {
    const bool bindless = s.opcode != 0xb60;
    const u32 handle = s.opcode == 0xf60 ? s.UniformRegister(s.insn.Bits(40, 6)) : 255;
    if (bindless &&
        ((s.opcode == 0xf60 && (handle == ~0U || handle >= 246 || s.insn.Bits(46, 13))) ||
         (s.opcode == 0x361 && (s.insn.Bits(40, 19) || s.insn.Bits(87, 3) > 3)))) {
        return s.Fail("native bindless texture mode");
    }
    const u32 mask = s.insn.Bits(72, 4);
    const u32 second_dest = s.insn.Bits(64, 8);
    const bool split = second_dest != 255;
    const bool depth_compare = s.insn.Bits(78, 1) != 0;
    const u32 dimension = s.insn.Bits(61, 3);
    const u32 lod = s.insn.Bits(87, 3);
    const u32 source_a = s.insn.Bits(24, 8);
    const u32 source_b = s.insn.Bits(32, 8);
    if (!bindless && dimension == 5 && depth_compare && lod == 0 && !split && mask == 1) {
        if (!s.insn.Bits(60, 1) || s.insn.Bits(76, 2) || s.insn.Bits(81, 3) != 7 ||
            s.insn.Bits(59, 1) || s.insn.Bits(40, 14) > 0x1fff || s.insn.Bits(54, 5) != 2 ||
            (source_a & 1) || (source_b & 1) || source_a >= 248 || source_b >= 248 ||
            s.dest >= 248) {
            return s.Fail("native array depth comparison sample mode");
        }
        if (!s.BindTextureBuffer(2)) return s.Fail("native texture descriptor buffer conflict");
        for (u32 i = 0; i < 3; ++i) {
            s.MovPred(250 + i, i < 2 ? source_a + i : source_b);
        }
        s.Emit(0xc000000000000000ULL | s.predicate | s.dest | (u64{250} << 8) |
               (u64{source_b + 1} << 20) | (u64{3} << 28) | (u64{1} << 31) |
               (u64{s.insn.Bits(40, 14)} << 36) | (u64{s.insn.Bits(90, 1)} << 49) |
               (u64{1} << 50) | (u64{7} << 51));
        return StepOutcome::Continue;
    }
    const u32 swizzle = LookupTextureSwizzle(mask, split);
    if (bindless || !s.insn.Bits(60, 1) || (dimension != 1 && dimension != 5) ||
        swizzle == ~0U || s.insn.Bits(76, 2) || s.insn.Bits(81, 3) != 7 ||
        (lod > 1 && (lod != 3 || dimension != 1 || depth_compare)) ||
        (lod == 3 && ((source_a & 1) || source_a >= 249)) || s.insn.Bits(59, 1) ||
        s.insn.Bits(40, 14) > 0x1fff || s.insn.Bits(54, 5) != 2 || s.dest == 255 ||
        (mask & (mask - 1) && ((s.dest & 1) || s.dest >= 254)) ||
        (split && mask == 15 && ((second_dest & 1) || second_dest >= 254)) ||
        (depth_compare &&
         (dimension != 1 || split || mask != 1 || (source_a & 1) || source_a >= 249)) ||
        (dimension == 5 && ((source_a & 1) || source_a >= 249)) || !s.BindTextureBuffer(2)) {
        if (!LowerGeneralTex(s, bindless, handle, mask, second_dest, depth_compare, dimension, lod,
                             source_a, source_b)) {
            return s.Fail("native texture mode or descriptor binding");
        }
        return StepOutcome::Continue;
    }
    s.Emit((0xd800000000000000ULL & ~(u64{s.insn.Bits(79, 1)} << 59)) | s.predicate | s.dest |
           (u64{source_a} << 8) | (u64{source_b} << 20) | (u64{second_dest} << 28) |
           (u64{s.insn.Bits(40, 14)} << 36) | (u64{s.insn.Bits(90, 1)} << 49) |
           (u64{swizzle} << 50) |
           (u64{dimension == 5 ? (lod ? 8U : 7U)
                : depth_compare ? (lod ? 6U : 4U)
                : (lod == 3     ? 3U
                   : lod        ? 2U
                                : 1U)}
            << 53));
    return StepOutcome::Continue;
}

inline std::optional<StepOutcome> TryLowerTextureOrSurfaceOp(LoweringState& s) {
    switch (s.opcode) {
    case 0xb6c: case 0xf6c:
        return LowerTxd(s);
    case 0xb97:
        return LowerSuld(s);
    case 0xb9b:
        return LowerSust(s);
    case 0x593:
        return LowerSuatom(s);
    case 0x59f:
        return LowerSured(s);
    case 0xb6f: case 0x370:
        return LowerTxq(s);
    case 0xb66:
        return LowerTldScr(s);
    case 0x367:
        return LowerTldBindless(s);
    case 0xf66:
        return LowerTldUniform(s);
    case 0xb69: case 0xf69: case 0x36a:
        return LowerTmml(s);
    case 0xb63: case 0xf63:
        return LowerTld4(s);
    case 0xb60: case 0xf60: case 0x361:
        return LowerTex(s);
    default:
        return std::nullopt;
    }
}

} // namespace Shader::Ampere::detail
