// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shader_recompiler/frontend/ampere/lower_context.h"

namespace Shader::Ampere::detail {

inline StepOutcome LowerUldc(LoweringState& s) {
    const u32 uniform_dest = s.insn.Bits(16, 8);
    const u32 index_reg = s.insn.Bits(24, 8);
    const u32 width = s.insn.Bits(73, 3);
    const u32 target = s.UniformRegister(uniform_dest);
    const u32 index_target = s.opcode == 0xabb ? s.UniformRegister(index_reg) : 255U;
    const u32 alignment = !LowerExtended() ? 4U
                        : s.opcode == 0xabb ? 1U
                        : width >= 4        ? 4U
                                            : (width >= 2 ? 2U : 1U);
    if (!LowerExtended() && width < 4) {
        return s.Fail("native uniform constant load mode");
    }
    if (target == ~0U || target == 255 || width > 5 ||
        (width == 5 &&
         ((uniform_dest & 1) || s.UniformRegister(uniform_dest + 1) != target + 1)) ||
        s.Bank() >= 18 || s.insn.Bits(38, 16) % alignment || s.insn.Bits(62, 2) ||
        (s.insn.words[2] & ~0xe00U) != (s.opcode == 0xab9 ? 0U : 0x08000000U) ||
        index_target == ~0U) {
        return s.Fail("native uniform constant load mode");
    }
    if (s.opcode == 0xab9 && width == 4) {
        s.Emit(0x4c98000000000000ULL | s.predicate | target | (u64{15} << 39) | s.Cbuf());
    } else {
        s.Emit(0xef90000000000000ULL | s.predicate | target | (u64{index_target} << 8) |
               (u64{s.insn.Bits(38, 16)} << 20) | (u64{s.Bank()} << 36) | (u64{width} << 48));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerLdc(LoweringState& s) {
    const u32 width = s.insn.Bits(73, 3);
    const u32 mode = s.insn.Bits(78, 2);
    if (width > 5 || (mode != 0 && mode != 2) || s.insn.Bits(91, 1) || s.Bank() >= 18 ||
        (width == 5 && ((s.dest & 1) || s.dest >= 254))) {
        return s.Fail(fmt::format("native indexed constant load mode: width={} mode={} bit91={} bank={}",
                                  width, mode, s.insn.Bits(91, 1), s.Bank()));
    }
    s.Emit(s.Base(0xef90000000000000ULL) | (u64{s.insn.Bits(24, 8)} << 8) |
           (u64{s.insn.Bits(38, 16)} << 20) | (u64{s.Bank()} << 36) | (u64{mode} << 44) |
           (u64{width} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerGlobalRed(LoweringState& s) {
    const u32 type = s.insn.Bits(73, 3);
    const u32 operation = s.insn.Bits(87, 3);
    const bool uniform_address = s.insn.Bits(24, 8) == 255;
    const u32 variable = 0x03800e00U | (uniform_address ? 0x3fU : 0U);
    const u32 mode = uniform_address ? 0x0c10e100U : 0x0010e100U;
    const s32 offset = static_cast<s32>(s.insn.Bits(40, 24) << 8) >> 8;
    if ((s.insn.words[2] & ~variable) != mode || (type != 0 && type != 1 && type != 3) ||
        (type == 3 && operation != 0)) {
        return s.Fail("native global reduction mode");
    }
    const u32 address =
        uniform_address ? s.UniformRegister(s.insn.Bits(64, 6)) : s.insn.Bits(24, 8);
    if (address == ~0U || (address & 1) || offset < -0x80000 || offset > 0x7ffff) {
        return s.Fail("native global reduction address");
    }
    s.Emit(0xebf8000000000000ULL | s.predicate | s.insn.Bits(32, 8) | (u64{address} << 8) |
           (u64{type} << 20) | (u64{operation} << 23) |
           (u64{static_cast<u32>(offset) & 0xfffff} << 28) | (u64{1} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerAtoms(LoweringState& s) {
    if (s.opcode == 0xf8c) {
        const u32 stride = s.insn.Bits(78, 2);
        const u32 offset = s.insn.Bits(40, 24);
        if (s.dest != 255 || (s.insn.words[1] & 0xff) || (offset & 3) ||
            (s.insn.words[2] & ~0xc000U) != 0x0d00003f) {
            return s.Fail("native shared increment mode");
        }
        u32 address = s.insn.Bits(24, 8);
        if (stride && address != 255) {
            s.Emit(0x3848000000000000ULL | s.predicate | 251 | (u64{address} << 8) |
                   (u64{stride + 1} << 20));
            address = 251;
        }
        s.MovImm(250, 1);
        s.Emit(0xec00000000000000ULL | s.predicate | 255 | (u64{address} << 8) | (u64{250} << 20) |
               (u64{offset >> 2} << 30));
        return StepOutcome::Continue;
    }
    const u32 offset = s.insn.Bits(40, 24);
    const u32 operation = s.insn.Bits(87, 4);
    if ((s.insn.words[2] & ~0x07800200U) || operation > 8 || (offset & 3)) {
        return s.Fail("native shared atomic mode");
    }
    s.Emit(0xec00000000000000ULL | s.predicate | s.dest | (u64{s.insn.Bits(24, 8)} << 8) |
           (u64{s.insn.Bits(32, 8)} << 20) | (u64{s.insn.Bits(73, 1)} << 28) |
           (u64{offset >> 2} << 30) | (u64{operation} << 52));
    return StepOutcome::Continue;
}

inline StepOutcome LowerAtomsCas(LoweringState& s) {
    const u32 stride = s.insn.Bits(78, 2);
    const u32 offset = s.insn.Bits(40, 24);
    const u32 operation = s.insn.Bits(87, 4);
    if ((s.insn.words[2] & ~0x0180c0ffU) || (operation != 0 && operation != 3) || (offset & 3)) {
        return s.Fail("native shared compare-and-swap mode");
    }
    u32 address = s.insn.Bits(24, 8);
    if (stride && address != 255) {
        s.Emit(0x3848000000000000ULL | s.predicate | 252 | (u64{address} << 8) |
               (u64{stride + 1} << 20));
        address = 252;
    }
    s.MovPred(250, s.insn.Bits(32, 8));
    s.MovPred(251, s.insn.Bits(64, 8));
    const bool spin = operation == 3;
    s.Emit(0xee40000000000000ULL | s.predicate | (spin ? 252 : s.dest) | (u64{address} << 8) |
           (u64{250} << 20) | (u64{offset >> 2} << 30));
    if (spin && s.dest != 255) {
        s.Emit(0x5c40000000000000ULL | s.predicate | 252 | (u64{252} << 8) | (u64{250} << 20) |
               (u64{2} << 41) | (u64{7} << 48));
        s.Emit(0x3820000000000000ULL | s.predicate | 252 | (u64{252} << 8) | (u64{1} << 20) |
               (u64{7} << 39));
        s.Emit(0x0400000000000000ULL | s.predicate | s.dest | (u64{252} << 8) | (u64{1} << 20) |
               (u64{2} << 53));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerAtomg(LoweringState& s) {
    const s32 offset = static_cast<s32>(s.insn.Bits(40, 24) << 8) >> 8;
    u32 address{};
    if (s.opcode == 0x3a8) {
        address = s.insn.Bits(24, 8);
        if (s.insn.words[2] != 0x001ee100 || (address & 1) || address >= 246 ||
            offset < -0x80000 || offset > 0x7ffff) {
            return s.Fail("native global atomic register mode");
        }
    } else {
        address = s.UniformRegister(s.insn.Bits(64, 6));
        if (s.insn.Bits(24, 8) != 255 || offset < -0x80000 || offset > 0x7ffff ||
            (s.insn.words[2] & ~0x3fU) != 0x081ee140 || address == ~0U || (address & 1)) {
            return s.Fail("native global atomic mode");
        }
    }
    s.Emit(0xed00000000000000ULL | s.predicate | s.dest | (u64{address} << 8) |
           (u64{s.insn.Bits(32, 8)} << 20) | (u64{static_cast<u32>(offset) & 0xfffff} << 28) |
           (u64{1} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerSharedMem(LoweringState& s) {
    const u32 width = s.insn.Bits(73, 3);
    const u32 stride = s.insn.Bits(78, 2);
    const bool uniform_base = (s.opcode == 0x984 || s.opcode == 0x988) && s.insn.Bits(91, 1) != 0;
    const u32 base_register =
        uniform_base ? s.UniformRegister(s.insn.Bits(s.opcode == 0x988 ? 64 : 32, 8)) : 255U;
    const u32 ignored = uniform_base ? (s.opcode == 0x988 ? 0x080000ffU : 0x08000000U) : 0U;
    if (width > 6 || (s.insn.words[2] & ~ignored) != ((width << 9) | (stride << 14)) ||
        (s.opcode == 0x984 && !uniform_base && s.insn.Bits(32, 8)) ||
        (s.opcode == 0x988 && !uniform_base) || base_register == ~0U) {
        return s.Fail("native shared memory addressing mode");
    }
    u32 address = s.insn.Bits(24, 8);
    if (stride && address != 255) {
        s.Emit(0x3848000000000000ULL | s.predicate | 250 | (u64{address} << 8) |
               (u64{stride + 1} << 20));
        address = 250;
    }
    if (base_register != 255) {
        s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{address} << 8) |
               (u64{base_register} << 20));
        address = 250;
    }
    const bool store = s.opcode != 0x984;
    const u32 data = store ? s.insn.Bits(32, 8) : s.DestReg();
    s.Emit((store ? 0xef58000000000000ULL : 0xef48000000000000ULL) | s.predicate | data |
           (u64{address} << 8) | (u64{s.insn.Bits(40, 24)} << 20) | (u64{width} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome ResolveGlobalUniformAddress(LoweringState& s, u32 uniform_address,
                                               bool descriptor_address, u32 max_pair_reg,
                                               u32& address, std::string_view pair_err) {
    if (descriptor_address) {
        if ((address & 1) || address >= 246) {
            return s.Fail(pair_err);
        }
        return StepOutcome::Continue;
    }
    if (address == 255) {
        address = uniform_address;
        return StepOutcome::Continue;
    }
    if (s.insn.Bits(90, 1) && ((address & 1) || address >= max_pair_reg)) {
        return s.Fail(pair_err);
    }
    s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{uniform_address} << 8) |
           (u64{address} << 20) | (u64{1} << 47));
    s.Emit(0x5c10000000000000ULL | s.predicate | 251 | (u64{uniform_address + 1} << 8) |
           (u64{s.insn.Bits(90, 1) ? address + 1 : 255} << 20) | (u64{1} << 43));
    address = 250;
    return StepOutcome::Continue;
}

inline StepOutcome LowerLdg(LoweringState& s) {
    const u32 size = s.insn.Bits(73, 3);
    u32 address = s.insn.Bits(24, 8);
    if (size > 6 || (s.opcode == 0x381 && s.insn.Bits(32, 8)) ||
        (size == 5 && (s.dest & 1)) || (size == 6 && (s.dest & 3))) {
        return s.Fail("native global load mode");
    }
    if (s.opcode == 0x381) {
        if ((s.insn.words[2] & ~0x6e00U) != 0x001e8100 || (address & 1) || address >= 246) {
            return s.Fail("native global load mode");
        }
    } else {
        const u32 uniform_address =
            s.insn.Bits(38, 2) ? ~0U : s.UniformRegister(s.insn.Bits(32, 6));
        const bool descriptor_address = (s.insn.words[2] & ~(0x3fU | 0xe00U)) == 0x0c1e1100;
        if ((!descriptor_address &&
             (s.insn.words[2] & ~(0x04000000U | 0x3fU | 0xe00U | 0x6000U)) != 0x081e8100) ||
            uniform_address == ~0U || (uniform_address & 1)) {
            return s.Fail("native global load uniform addressing mode");
        }
        if (ResolveGlobalUniformAddress(s, uniform_address, descriptor_address, 246U, address,
                                        "native global load register address pair") ==
            StepOutcome::Fail) {
            return StepOutcome::Fail;
        }
    }
    s.Emit(s.Base(0xeed0000000000000ULL) | (u64{address} << 8) |
           (u64{s.insn.Bits(40, 24)} << 20) | (u64{1} << 45) | (u64{size} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerStg(LoweringState& s) {
    u32 data = s.insn.Bits(32, 8);
    const u32 size = s.insn.Bits(73, 3);
    if (size > 6 ||
        (data != 255 && ((size == 5 && (data & 1)) || (size == 6 && (data & 3)) ||
                         data + (size < 4 ? 1U : 1U << (size - 4)) > 246))) {
        return s.Fail("native global store size");
    }
    if (data == 255 && size > 4) {
        data = size == 6 ? 248 : 250;
        for (u32 i = 0; i < (1U << (size - 4)); ++i) s.MovImm(data + i, 0);
    }
    u32 address = s.insn.Bits(24, 8);
    const bool extended = s.insn.Bits(72, 1) != 0;
    if (s.opcode == 0x986) {
        const u32 uniform_address = s.UniformRegister(s.insn.Bits(64, 6));
        const bool descriptor_address = (s.insn.words[2] & ~(0x3fU | 0xe00U)) == 0x0c101100;
        if ((!descriptor_address &&
             (s.insn.words[2] & ~(0x04000000U | 0x3fU | 0xe00U | 0x4000U)) != 0x0810a100) ||
            uniform_address == ~0U || (uniform_address & 1) || !extended) {
            return s.Fail("native global store uniform addressing mode");
        }
        if (ResolveGlobalUniformAddress(s, uniform_address, descriptor_address, 254U, address,
                                        "native global store register address pair") ==
            StepOutcome::Fail) {
            return StepOutcome::Fail;
        }
    } else if ((s.insn.words[2] & ~0x4e00U) != 0x0010a100) {
        return s.Fail("native global store register addressing mode");
    }
    s.Emit(0xeed8000000000000ULL | s.predicate | data | (u64{address} << 8) |
           (u64{s.insn.Bits(40, 24)} << 20) | (u64{extended} << 45) | (u64{size} << 48));
    return StepOutcome::Continue;
}

inline StepOutcome LowerLocalSpill(LoweringState& s) {
    const bool store = s.opcode == 0x387;
    const u32 size = s.insn.Bits(73, 3);
    const u32 data = s.insn.Bits(32, 8);
    const u32 offset = s.insn.Bits(40, 24);
    const u32 address = s.insn.Bits(24, 8);
    const u32 words = WidthToRegCount(size);
    const u32 value = store ? data : s.DestReg();
    const u32 alignment = size < 2 ? 1U : size < 4 ? 2U : 4U;
    if ((address != 255 && address >= 246) || (store && s.insn.Bits(16, 8)) ||
        (!store && data) || (value != 255 && (value + words > 248 || (value & (words - 1)))) ||
        (!store && value == 255) || (offset & (alignment - 1)) || offset + 4 * words > 0x800000 ||
        size > 6 || (s.insn.words[2] & ~(store ? 0xe00U : 0x200e00U)) != 0x00100000U) {
        return s.Fail("native local scalar spill mode");
    }
    for (u32 word = 0; word < words; ++word) {
        s.Emit((store ? 0xef50000000000000ULL : 0xef40000000000000ULL) | s.predicate |
               (value == 255 ? 255U : value + word) | (u64{address} << 8) |
               (u64{offset + 4 * word} << 20) | (u64{size < 4 ? size : 4U} << 48));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerMovm(LoweringState& s) {
    const u32 source = s.insn.Bits(24, 8);
    if (s.insn.words[1] || s.insn.words[2] || source >= 246 || s.dest >= 246) {
        return s.Fail("native matrix move mode");
    }
    s.Emit(0xf0c8000000000000ULL | s.predicate | 246);
    s.Emit(0x0400000000000000ULL | s.predicate | 249 | (u64{246} << 8) | (u64{3} << 20));
    s.Emit(0x3848000000000000ULL | s.predicate | 249 | (u64{249} << 8) | (u64{3} << 20));
    s.Emit(0x3828000000000000ULL | s.predicate | 247 | (u64{246} << 8) | (u64{3} << 20));
    s.Emit(0x5c10000000000000ULL | s.predicate | 249 | (u64{249} << 8) | (u64{247} << 20));
    s.Emit(0xef10000000000000ULL | s.predicate | 247 | (u64{source} << 8) | (u64{249} << 20) |
           (u64{1} << 29) | (u64{31} << 34) | (u64{7} << 48));
    s.Emit(0x1c00000000000000ULL | s.predicate | 249 | (u64{249} << 8) | (u64{4} << 20));
    s.Emit(0xef10000000000000ULL | s.predicate | 248 | (u64{source} << 8) | (u64{249} << 20) |
           (u64{1} << 29) | (u64{31} << 34) | (u64{7} << 48));
    s.Emit(0x3828000000000000ULL | s.predicate | 249 | (u64{246} << 8) | (u64{2} << 20));
    s.Emit(0x0400000000000000ULL | s.predicate | 249 | (u64{249} << 8) | (u64{1} << 20));
    s.Emit(0x3848000000000000ULL | s.predicate | 249 | (u64{249} << 8) | (u64{4} << 20));
    s.Emit(0x5c28000000000000ULL | s.predicate | 247 | (u64{247} << 8) | (u64{249} << 20));
    s.Emit(0x0400000000000000ULL | s.predicate | 247 | (u64{247} << 8) | (u64{0xffff} << 20));
    s.Emit(0x5c28000000000000ULL | s.predicate | 248 | (u64{248} << 8) | (u64{249} << 20));
    s.Emit(0x5c18000000000000ULL | s.predicate | s.dest | (u64{248} << 8) | (u64{247} << 20) |
           (u64{16} << 39));
    return StepOutcome::Continue;
}

inline StepOutcome LowerHmma(LoweringState& s) {
    static const char* const forced_mode = std::getenv("EDEN_NX2_TENSOR");
    const char* const mode = forced_mode          ? forced_mode
                           : !s.options.tensor    ? nullptr
                           : s.options.compact_tensor ? "compact"
                                                  : "1";
    if (!mode) {
        return s.Fail("native matrix multiply (set EDEN_NX2_TENSOR to emulate)");
    }
    const u32 a = s.insn.Bits(24, 8);
    const u32 b = s.insn.Bits(32, 8);
    const u32 c = s.insn.Bits(64, 8);
    const u32 shape = s.insn.words[2] & ~0xffU;
    const u32 depth = shape == 0 ? 8U : 16U;
    const u32 a_count = depth / 4;
    const u32 b_count = depth / 8;
    if ((shape != 0 && shape != 0x800) || (s.insn.words[1] & ~0xffU) || (s.dest & 1) ||
        s.dest + 2 > 246 || (a & (a_count - 1)) || a + a_count > 246 || (b & (b_count - 1)) ||
        b + b_count > 246 || (c != 255 && ((c & 1) || c + 2 > 246))) {
        return s.Fail("native matrix multiply mode");
    }
    if (std::string_view{mode} == "compact" && s.native_predicate == 7) {
        s.Emit(0x5d30000000000000ULL | s.predicate | s.dest | (u64{a} << 8) | (u64{b} << 20) |
               (u64{c} << 39) | (u64{1} << 48) | (u64{depth == 8} << 49));
        return StepOutcome::Continue;
    }
    if (std::string_view{mode} == "stub") {
        for (u32 row = 0; row < 2; ++row) {
            if (c == 255) {
                s.MovImm(s.DestReg() + row, 0);
            } else if (c != s.dest) {
                s.MovPred(s.DestReg() + row, c + row);
            }
        }
        return StepOutcome::Continue;
    }
    std::array<bool, 256> used{};
    const auto mark = [&](u32 reg, u32 count) {
        for (u32 k = 0; reg != 255 && k < count; ++k) used[reg + k] = true;
    };
    mark(s.DestReg(), 2);
    mark(a, a_count);
    mark(b, b_count);
    mark(c, 2);
    u32 sums = s.shadow_boundary;
    while (sums >= 4 &&
           (used[sums - 4] || used[sums - 3] || used[sums - 2] || used[sums - 1])) {
        sums -= 4;
    }
    if (sums < 4) return s.Fail("native matrix multiply registers");
    sums -= 4;
    for (u32 k = 0; k < 4; ++k) s.Emit(NativeRegisterCopy(2, sums + k, 0, sums + k));
    const auto add = [&](u32 target, u32 lhs, u32 rhs) {
        s.Emit(0x5c10000000000000ULL | s.predicate | target | (u64{lhs} << 8) | (u64{rhs} << 20));
    };
    const auto shuffle = [&](u32 target, u32 source, u32 lane) {
        s.Emit(0xef10000000000000ULL | s.predicate | target | (u64{source} << 8) |
               (u64{lane} << 20) | (u64{1} << 29) | (u64{0x1f} << 34) | (u64{7} << 48));
    };
    const auto round_half = [&](u32 reg) {
        s.Emit(0x5ca8000000000000ULL | s.predicate | reg | (u64{1} << 8) | (u64{2} << 10) |
               (u64{reg} << 20));
    };
    const auto fma = [&](u32 target, u32 lhs, u32 rhs) {
        s.Emit(0x5980000000000000ULL | s.predicate | target | (u64{lhs} << 8) |
               (u64{rhs} << 20) | (u64{target} << 39));
    };
    for (u32 row = 0; row < 2; ++row) {
        for (u32 col = 0; col < 2; ++col) {
            s.ExtractHalf({c == 255 ? 255 : c + row, 0, false, false}, col, sums + row * 2 + col);
        }
    }
    s.Emit(0xf0c8000000000000ULL | s.predicate | 250);
    s.Emit(0x0400000000000000ULL | s.predicate | 251 | (u64{250} << 8) | (u64{0x1c} << 20));
    s.Emit(0x0400000000000000ULL | s.predicate | 252 | (u64{250} << 8) | (u64{3} << 20));
    s.Emit(0x3848000000000000ULL | s.predicate | 252 | (u64{252} << 8) | (u64{3} << 20));
    for (u32 pair = 0; pair < depth / 2; ++pair) {
        s.MovImm(253, pair & 3);
        add(254, 252, 253);
        add(253, 251, 253);
        shuffle(246, a + (pair >= 4 ? 2 : 0), 253);
        shuffle(247, a + (pair >= 4 ? 3 : 1), 253);
        shuffle(248, b + pair / 4, 254);
        s.MovImm(253, 4);
        add(254, 254, 253);
        shuffle(249, b + pair / 4, 254);
        for (u32 half = 0; half < 2; ++half) {
            s.ExtractHalf({248, 0, false, false}, half, 253);
            s.ExtractHalf({249, 0, false, false}, half, 254);
            for (u32 row = 0; row < 2; ++row) {
                s.ExtractHalf({246 + row, 0, false, false}, half, 250);
                fma(sums + row * 2, 250, 253);
                fma(sums + row * 2 + 1, 250, 254);
            }
        }
        if ((pair & 3) == 3) {
            for (u32 reg = sums; reg < sums + 4; ++reg) {
                round_half(reg);
                if (pair + 1 < depth / 2) s.ExtractHalf({reg, 2, false, false}, 0, reg);
            }
        }
    }
    for (u32 row = 0; row < 2; ++row) {
        s.Emit(0x5c18000000000000ULL | s.predicate | (s.dest + row) |
               (u64{sums + row * 2 + 1} << 8) | (u64{sums + row * 2} << 20) | (u64{16} << 39));
    }
    for (u32 k = 0; k < 4; ++k) s.Emit(NativeRegisterCopy(0, sums + k, 2, sums + k));
    return StepOutcome::Continue;
}

inline StepOutcome LowerLdsm(LoweringState& s) {
    const u32 count = 1U << s.insn.Bits(72, 2);
    const bool transpose = s.insn.Bits(78, 1) != 0;
    const bool uniform_offset = s.insn.Bits(91, 1) != 0;
    if (s.insn.Bits(72, 2) == 3 || (s.insn.words[2] & ~0x08004300U) ||
        (!uniform_offset && s.insn.Bits(32, 8)) || s.dest + count > 246) {
        return s.Fail("native matrix load mode");
    }
    u32 address = s.insn.Bits(24, 8);
    const u64 offset = s.insn.Bits(40, 24);
    if (uniform_offset) {
        const u32 uniform_offset_reg = s.UniformRegister(s.insn.Bits(32, 8));
        if (uniform_offset_reg == ~0U) return s.Fail("native matrix load uniform offset");
        s.Emit(0x5c10000000000000ULL | s.predicate | 254 | (u64{address} << 8) |
               (u64{uniform_offset_reg} << 20));
        address = 254;
    } else if (address != 255 && address >= s.dest && address < s.dest + count) {
        s.Emit(0x5c10000000000000ULL | s.predicate | 254 | (u64{address} << 8) | (u64{255} << 20));
        address = 254;
    }
    if (transpose) {
        s.Emit(0xf0c8000000000000ULL | s.predicate | 246);
        s.Emit(0x0400000000000000ULL | s.predicate | 247 | (u64{246} << 8) | (u64{3} << 20));
        s.Emit(0x3848000000000000ULL | s.predicate | 247 | (u64{247} << 8) | (u64{1} << 20));
        s.Emit(0x3828000000000000ULL | s.predicate | 248 | (u64{246} << 8) | (u64{2} << 20));
        s.Emit(0x3848000000000000ULL | s.predicate | 248 | (u64{248} << 8) | (u64{1} << 20));
        for (u32 matrix = 0; matrix < count; ++matrix) {
            for (u32 half = 0; half < 2; ++half) {
                s.Emit(0x1c00000000000000ULL | s.predicate | 249 | (u64{247} << 8) |
                       (u64{matrix * 8 + half} << 20));
                s.Emit(0xef10000000000000ULL | s.predicate | 250 | (u64{address} << 8) |
                       (u64{249} << 20) | (u64{1} << 29) | (u64{31} << 34) | (u64{7} << 48));
                s.Emit(0x5c10000000000000ULL | s.predicate | 250 | (u64{250} << 8) |
                       (u64{248} << 20));
                s.Emit(0xef48000000000000ULL | s.predicate | (251 + half) | (u64{250} << 8) |
                       (offset << 20) | (u64{2} << 48));
            }
            s.Emit(0x5c18000000000000ULL | s.predicate | (s.dest + matrix) | (u64{252} << 8) |
                   (u64{251} << 20) | (u64{16} << 39));
        }
        return StepOutcome::Continue;
    }
    s.Emit(0xf0c8000000000000ULL | s.predicate | 250);
    s.Emit(0x3828000000000000ULL | s.predicate | 251 | (u64{250} << 8) | (u64{2} << 20));
    s.Emit(0x0400000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{3} << 20));
    s.Emit(0x3848000000000000ULL | s.predicate | 250 | (u64{250} << 8) | (u64{2} << 20));
    for (u32 matrix = 0; matrix < count; ++matrix) {
        u32 lane = 251;
        if (matrix) {
            s.Emit(0x1c00000000000000ULL | s.predicate | 252 | (u64{251} << 8) |
                   (u64{matrix * 8} << 20));
            lane = 252;
        }
        s.Emit(0xef10000000000000ULL | s.predicate | 253 | (u64{address} << 8) | (u64{lane} << 20) |
               (u64{1} << 29) | (u64{31} << 34) | (u64{7} << 48));
        s.Emit(0x5c10000000000000ULL | s.predicate | 253 | (u64{253} << 8) | (u64{250} << 20));
        s.Emit(0xef48000000000000ULL | s.predicate | (s.dest + matrix) | (u64{253} << 8) |
               (offset << 20) | (u64{4} << 48));
    }
    return StepOutcome::Continue;
}

inline StepOutcome LowerSpecialReg(LoweringState& s) {
    const u32 special = s.insn.Bits(72, 8);
    if (special == 132 && !s.insn.words[1] && s.insn.words[2] == (special << 8)) {
        const u32 target = s.opcode == 0x9c3 ? s.UniformRegister(s.DestReg()) : s.DestReg();
        if (target == ~0U) return s.Fail("native uniform special destination");
        s.MovImm(target, 0x00010100);
        return StepOutcome::Continue;
    }
    if (s.insn.words[1] || s.insn.words[2] != (special << 8) ||
        (special != 0 && (special < 17 || special > 19) && (special < 29 || special > 35) &&
         special != 37 && special != 38 && special != 39 &&
         (special < 56 || special > 60))) {
        return s.Fail("native special register");
    }
    const u32 target = s.opcode == 0x9c3 ? s.UniformRegister(s.DestReg()) : s.DestReg();
    if (target == ~0U) return s.Fail("native uniform special destination");
    s.Emit(0xf0c8000000000000ULL | s.predicate | target | (u64{special} << 20));
    return StepOutcome::Continue;
}

inline std::optional<StepOutcome> TryLowerMemoryOrTensorOp(LoweringState& s) {
    switch (s.opcode) {
    case 0xab9: case 0xabb:
        return LowerUldc(s);
    case 0xb82:
        return LowerLdc(s);
    case 0x98e:
        return LowerGlobalRed(s);
    case 0xf8c: case 0x38c:
        return LowerAtoms(s);
    case 0x38d:
        return LowerAtomsCas(s);
    case 0x3a8: case 0x9a8:
        return LowerAtomg(s);
    case 0x388: case 0x984: case 0x988:
        return LowerSharedMem(s);
    case 0x381: case 0x981:
        return LowerLdg(s);
    case 0x386: case 0x986:
        return LowerStg(s);
    case 0x387: case 0x983:
        return LowerLocalSpill(s);
    case 0x91a: {
        const u32 scoreboard = s.insn.words[1] & ~0xfffU;
        if (s.insn.words[0] != 0x791a || (s.insn.words[1] & ~0x7fffU) != 0x8000 ||
            s.insn.words[2]) {
            return s.Fail("native dependency barrier mode");
        }
        if (s.uses_async_copy && scoreboard == 0x8000) {
            s.Emit(0xef98000000000000ULL | s.predicate);
        }
        return StepOutcome::Continue;
    }
    case 0xfae: {
        const u32 global_address = s.insn.Bits(24, 8);
        const u32 shared_address = s.insn.Bits(16, 8);
        const u32 descriptor = s.insn.Bits(64, 6);
        if (s.native_predicate != 7 || (global_address & 1) || global_address >= 246 ||
            descriptor >= 63 || (descriptor & 1) || (s.insn.words[1] & 0xf000U) ||
            (s.insn.words[2] & ~(0x03800000U | 0x7fU)) != 0x0c101c00) {
            return s.Fail("native global-to-shared copy mode");
        }
        const u32 enable = s.insn.Bits(87, 3) | (s.insn.Bits(70, 1) << 3);
        const u32 global_immediate = s.insn.words[1] & 0xfff;
        const s32 global_offset =
            static_cast<s32>(global_immediate) - (global_immediate & 0x800 ? 0x1000 : 0);
        const s32 shared_offset = static_cast<s32>(static_cast<s16>(s.insn.words[1] >> 16)) * 16;
        for (u32 component = 0; component < 4; ++component) s.MovImm(248 + component, 0);
        if (enable != 15) {
            s.Emit(0xeed0000000000000ULL | (u64{enable} << 16) | 248 |
                   (u64{global_address} << 8) | (u64{static_cast<u32>(global_offset) & 0xffffffU} << 20) |
                   (u64{1} << 45) | (u64{6} << 48));
        }
        s.Emit(0xef58000000000000ULL | s.predicate | 248 | (u64{shared_address} << 8) |
               (u64{static_cast<u32>(shared_offset) & 0xffffffU} << 20) | (u64{6} << 48));
        return StepOutcome::Continue;
    }
    case 0x9af:
        if (s.insn.words[0] != 0x79af || s.insn.words[1] || s.insn.words[2]) {
            return s.Fail("native copy-group commit mode");
        }
        s.Emit(0xef98000000000000ULL | s.predicate);
        return StepOutcome::Continue;
    case 0x992: {
        const u32 scope = s.insn.Bits(76, 3);
        if (s.insn.words[1] || s.insn.words[2] != (scope << 12) ||
            (scope != 0 && scope != 2 && scope != 3 && scope != 5)) {
            return s.Fail("native memory barrier scope");
        }
        const u32 legacy_scope = scope == 0 ? 0 : scope == 2 ? 1 : scope == 3 ? 2 : 3;
        s.Emit(0xef98000000000000ULL | s.predicate | (u64{legacy_scope} << 8));
        return StepOutcome::Continue;
    }
    case 0x9ab:
        if (s.insn.words[1] || s.insn.words[2]) return s.Fail("native error barrier mode");
        s.Emit(0xef98000000000000ULL | s.predicate | (u64{1} << 8));
        return StepOutcome::Continue;
    case 0xb1d:
        if (s.insn.words[1] || (s.insn.words[2] & ~0x10000U) || s.native_predicate != 7) {
            return s.Fail("native workgroup barrier mode");
        }
        s.Emit(0xf0a8000000000000ULL | s.predicate | (u64{1} << 43) | (u64{1} << 44) |
               (u64{1} << 39) | (u64{7} << 39));
        return StepOutcome::Continue;
    case 0x919: case 0x9c3:
        return LowerSpecialReg(s);
    case 0x805:
        if (s.insn.Bits(72, 8) != 255 || !s.insn.Bits(80, 1) || s.dest >= 249) {
            return s.Fail("native special-register read");
        }
        s.MovImm(s.DestReg(), 0);
        s.MovImm(s.DestReg() + 1, 0);
        return StepOutcome::Continue;
    case 0x23a:
        return LowerMovm(s);
    case 0x23c:
        return LowerHmma(s);
    case 0x83b:
        return LowerLdsm(s);
    default:
        return std::nullopt;
    }
}

} // namespace Shader::Ampere::detail
