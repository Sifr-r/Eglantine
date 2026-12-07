// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ds/dma_timers.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>

namespace Emulation::Ds {

namespace {

constexpr std::array<std::uint32_t, 4> TimerPrescalers = {1u, 64u, 256u, 1024u};
constexpr std::uint32_t MaxDmaWords = 0x0020'0000u;

[[nodiscard]] constexpr bool MatchesTimingMode(std::uint32_t cnt, bool is_arm9,
                                               DmaController::TimingMode mode) noexcept {
    const std::uint32_t raw_timing = is_arm9 ? ((cnt >> 27u) & 0x7u) : ((cnt >> 28u) & 0x3u);
    switch (mode) {
    case DmaController::TimingMode::Immediate:
        return raw_timing == 0u;
    case DmaController::TimingMode::VBlank:
        return raw_timing == 1u;
    case DmaController::TimingMode::HBlank:
        return is_arm9 && (raw_timing == 2u);
    }
    return false;
}

[[nodiscard]] constexpr std::uint32_t DecodeWordCount(std::uint32_t cnt, std::size_t ch,
                                                      bool is_arm9) noexcept {
    std::uint32_t count = 0u;
    if (is_arm9) {
        count = cnt & 0x001F'FFFFu;
        if (count == 0u) {
            count = 0x0020'0000u;
        }
    } else if (ch < 3u) {
        count = cnt & 0x0000'3FFFu;
        if (count == 0u) {
            count = 0x0000'4000u;
        }
    } else {
        count = cnt & 0x0000'FFFFu;
        if (count == 0u) {
            count = 0x0001'0000u;
        }
    }
    return std::min<std::uint32_t>(count, MaxDmaWords);
}

[[nodiscard]] constexpr std::uint32_t StepAddress(std::uint32_t addr, std::uint32_t ctrl,
                                                  std::uint32_t step) noexcept {
    switch (ctrl & 0x3u) {
    case 0u:
    case 3u:
        return addr + step;
    case 1u:
        return addr - step;
    case 2u:
    default:
        return addr;
    }
}

[[nodiscard]] constexpr std::uint32_t StepSourceAddress(std::uint32_t addr, std::uint32_t ctrl,
                                                        std::uint32_t step) noexcept {
    switch (ctrl & 0x3u) {
    case 0u:
        return addr + step;
    case 1u:
        return addr - step;
    case 2u:
    case 3u:
    default:
        return addr;
    }
}

} // namespace

std::uint32_t Isqrt64(std::uint64_t value) noexcept {
    std::uint64_t rem = value;
    std::uint64_t root = 0ULL;
    std::uint64_t bit = 1ULL << 62u;

    while (bit > rem) {
        bit >>= 2u;
    }

    while (bit != 0ULL) {
        if (rem >= root + bit) {
            rem -= root + bit;
            root = (root >> 1u) + bit;
        } else {
            root >>= 1u;
        }
        bit >>= 2u;
    }
    return static_cast<std::uint32_t>(root);
}

// ============================================================================
// TimerUnit
// ============================================================================

void TimerUnit::Reset() {
    channels_ = {};
}

std::uint16_t TimerUnit::ReadCounter(std::size_t ch) const {
    if (ch >= channels_.size()) {
        return 0u;
    }
    return channels_[ch].counter;
}

std::uint16_t TimerUnit::ReadControl(std::size_t ch) const {
    if (ch >= channels_.size()) {
        return 0u;
    }
    return channels_[ch].control;
}

void TimerUnit::WriteReload(std::size_t ch, std::uint16_t value) {
    if (ch >= channels_.size()) {
        return;
    }
    channels_[ch].reload = value;
}

void TimerUnit::WriteControl(std::size_t ch, std::uint16_t value) {
    if (ch >= channels_.size()) {
        return;
    }

    Channel& chan = channels_[ch];
    const bool was_enabled = (chan.control & 0x0080u) != 0u;
    const bool now_enabled = (value & 0x0080u) != 0u;
    chan.control = static_cast<std::uint16_t>(value & 0x00C7u);

    if (!was_enabled && now_enabled) {
        chan.counter = chan.reload;
        chan.prescaler_accum = 0u;
    }
}

std::uint32_t TimerUnit::Tick(std::uint32_t arm7_cycles) {
    if (arm7_cycles == 0u) {
        return 0u;
    }

    std::uint32_t irq_mask = 0u;
    std::uint32_t prev_overflows = 0u;

    for (std::size_t ch = 0u; ch < channels_.size(); ++ch) {
        Channel& chan = channels_[ch];
        if ((chan.control & 0x0080u) == 0u) {
            prev_overflows = 0u;
            continue;
        }

        const bool is_cascade = (ch > 0u) && ((chan.control & 0x0004u) != 0u);
        std::uint32_t ticks = 0u;
        if (is_cascade) {
            ticks = prev_overflows;
        } else {
            const std::uint32_t prescaler = TimerPrescalers[chan.control & 0x0003u];
            const std::uint64_t total_cycles =
                static_cast<std::uint64_t>(chan.prescaler_accum) +
                static_cast<std::uint64_t>(arm7_cycles);
            ticks = static_cast<std::uint32_t>(total_cycles / prescaler);
            chan.prescaler_accum = static_cast<std::uint32_t>(total_cycles % prescaler);
        }

        std::uint32_t overflows = 0u;
        if (ticks > 0u) {
            const std::uint32_t until_first_overflow =
                0x10000u - static_cast<std::uint32_t>(chan.counter);
            if (ticks < until_first_overflow) {
                chan.counter =
                    static_cast<std::uint16_t>(static_cast<std::uint32_t>(chan.counter) + ticks);
            } else {
                const std::uint32_t remaining = ticks - until_first_overflow;
                const std::uint32_t period = 0x10000u - static_cast<std::uint32_t>(chan.reload);
                overflows = 1u + (remaining / period);
                chan.counter = static_cast<std::uint16_t>(
                    static_cast<std::uint32_t>(chan.reload) + (remaining % period));
            }
        }

        if (overflows > 0u && (chan.control & 0x0040u) != 0u) {
            irq_mask |= (IrqTimer0 << ch);
        }

        prev_overflows = overflows;
    }

    return irq_mask;
}

// ============================================================================
// DmaController
// ============================================================================

void DmaController::Reset() {
    channels_ = {};
}

std::uint32_t DmaController::ReadSource(std::size_t ch) const {
    if (ch >= channels_.size()) {
        return 0u;
    }
    return channels_[ch].sad;
}

std::uint32_t DmaController::ReadDest(std::size_t ch) const {
    if (ch >= channels_.size()) {
        return 0u;
    }
    return channels_[ch].dad;
}

std::uint32_t DmaController::ReadControl(std::size_t ch) const {
    if (ch >= channels_.size()) {
        return 0u;
    }
    return channels_[ch].cnt;
}

std::uint32_t DmaController::ReadFill(std::size_t ch) const {
    if (ch >= channels_.size()) {
        return 0u;
    }
    return channels_[ch].fill;
}

void DmaController::WriteSource(std::size_t ch, std::uint32_t value) {
    if (ch >= channels_.size()) {
        return;
    }
    channels_[ch].sad = value;
}

void DmaController::WriteDest(std::size_t ch, std::uint32_t value) {
    if (ch >= channels_.size()) {
        return;
    }
    channels_[ch].dad = value;
}

void DmaController::WriteFill(std::size_t ch, std::uint32_t value) {
    if (ch >= channels_.size()) {
        return;
    }
    channels_[ch].fill = value;
}

std::uint32_t DmaController::WriteControl(std::size_t ch, std::uint32_t value, bool is_arm9,
                                          const BusCallbacks& bus) {
    if (ch >= channels_.size()) {
        return 0u;
    }

    Channel& chan = channels_[ch];
    const bool was_enabled = (chan.cnt & (1u << 31u)) != 0u;
    const bool now_enabled = (value & (1u << 31u)) != 0u;
    chan.cnt = value;

    if (!was_enabled && now_enabled) {
        chan.internal_src = chan.sad;
        chan.internal_dst = chan.dad;
        if (MatchesTimingMode(chan.cnt, is_arm9, TimingMode::Immediate)) {
            return ExecuteChannel(ch, is_arm9, bus);
        }
    }

    return 0u;
}

std::uint32_t DmaController::Trigger(TimingMode mode, bool is_arm9, const BusCallbacks& bus) {
    std::uint32_t irq_mask = 0u;
    for (std::size_t ch = 0u; ch < channels_.size(); ++ch) {
        const std::uint32_t cnt = channels_[ch].cnt;
        if ((cnt & (1u << 31u)) != 0u && MatchesTimingMode(cnt, is_arm9, mode)) {
            irq_mask |= ExecuteChannel(ch, is_arm9, bus);
        }
    }
    return irq_mask;
}

std::uint32_t DmaController::ExecuteChannel(std::size_t ch, bool is_arm9, const BusCallbacks& bus) {
    if (ch >= channels_.size()) {
        return 0u;
    }

    Channel& chan = channels_[ch];
    if (chan.active) {
        return 0u;
    }
    struct ActiveGuard {
        bool& flag;
        explicit ActiveGuard(bool& f) : flag(f) {
            flag = true;
        }
        ~ActiveGuard() {
            flag = false;
        }
    } active_guard(chan.active);

    const std::uint32_t cnt = chan.cnt;
    const std::uint32_t word_count = DecodeWordCount(cnt, ch, is_arm9);
    const std::uint32_t dst_ctrl = (cnt >> 21u) & 0x3u;
    const std::uint32_t src_ctrl = (cnt >> 23u) & 0x3u;
    const bool repeat = (cnt & (1u << 25u)) != 0u;
    const bool is_32bit = (cnt & (1u << 26u)) != 0u;
    const bool irq_enable = (cnt & (1u << 30u)) != 0u;
    const bool is_immediate = MatchesTimingMode(cnt, is_arm9, TimingMode::Immediate);

    if (is_32bit) {
        if (bus.read32 && bus.write32) {
            for (std::uint32_t i = 0u; i < word_count; ++i) {
                const std::uint32_t src_addr = chan.internal_src & ~3u;
                const std::uint32_t dst_addr = chan.internal_dst & ~3u;
                const std::uint32_t data = bus.read32(src_addr);
                bus.write32(dst_addr, data);
                chan.internal_src = StepSourceAddress(chan.internal_src, src_ctrl, 4u);
                chan.internal_dst = StepAddress(chan.internal_dst, dst_ctrl, 4u);
            }
        }
    } else {
        if (bus.read16 && bus.write16) {
            for (std::uint32_t i = 0u; i < word_count; ++i) {
                const std::uint32_t src_addr = chan.internal_src & ~1u;
                const std::uint32_t dst_addr = chan.internal_dst & ~1u;
                const std::uint16_t data = bus.read16(src_addr);
                bus.write16(dst_addr, data);
                chan.internal_src = StepSourceAddress(chan.internal_src, src_ctrl, 2u);
                chan.internal_dst = StepAddress(chan.internal_dst, dst_ctrl, 2u);
            }
        }
    }

    if (dst_ctrl == 3u) {
        chan.internal_dst = chan.dad;
    }

    if (!repeat || is_immediate) {
        chan.cnt &= ~(1u << 31u);
    }

    return irq_enable ? (IrqDma0 << ch) : 0u;
}

// ============================================================================
// MathUnit
// ============================================================================

void MathUnit::Reset() {
    div_cnt_ = 0u;
    div_numer_ = 0ULL;
    div_denom_ = 0ULL;
    div_result_ = 0ULL;
    div_rem_ = 0ULL;
    sqrt_cnt_ = 0u;
    sqrt_param_ = 0ULL;
    sqrt_result_ = 0u;
}

void MathUnit::WriteDivCnt(std::uint16_t value) {
    div_cnt_ = static_cast<std::uint16_t>(value & 0x0003u);
    RecomputeDiv();
}

void MathUnit::WriteDivNumerLow(std::uint32_t value) {
    div_numer_ = (div_numer_ & 0xFFFF'FFFF'0000'0000ULL) | static_cast<std::uint64_t>(value);
    RecomputeDiv();
}

void MathUnit::WriteDivNumerHigh(std::uint32_t value) {
    div_numer_ =
        (div_numer_ & 0x0000'0000'FFFF'FFFFULL) | (static_cast<std::uint64_t>(value) << 32u);
    RecomputeDiv();
}

void MathUnit::WriteDivDenomLow(std::uint32_t value) {
    div_denom_ = (div_denom_ & 0xFFFF'FFFF'0000'0000ULL) | static_cast<std::uint64_t>(value);
    RecomputeDiv();
}

void MathUnit::WriteDivDenomHigh(std::uint32_t value) {
    div_denom_ =
        (div_denom_ & 0x0000'0000'FFFF'FFFFULL) | (static_cast<std::uint64_t>(value) << 32u);
    RecomputeDiv();
}

void MathUnit::WriteSqrtCnt(std::uint16_t value) {
    sqrt_cnt_ = static_cast<std::uint16_t>(value & 0x0001u);
    RecomputeSqrt();
}

void MathUnit::WriteSqrtParamLow(std::uint32_t value) {
    sqrt_param_ = (sqrt_param_ & 0xFFFF'FFFF'0000'0000ULL) | static_cast<std::uint64_t>(value);
    RecomputeSqrt();
}

void MathUnit::WriteSqrtParamHigh(std::uint32_t value) {
    sqrt_param_ =
        (sqrt_param_ & 0x0000'0000'FFFF'FFFFULL) | (static_cast<std::uint64_t>(value) << 32u);
    RecomputeSqrt();
}

void MathUnit::RecomputeDiv() {
    const std::uint16_t mode = static_cast<std::uint16_t>(div_cnt_ & 0x0003u);
    div_cnt_ = mode;

    switch (mode) {
    case 0u: {
        const std::int32_t numer32 =
            static_cast<std::int32_t>(static_cast<std::uint32_t>(div_numer_ & 0xFFFF'FFFFULL));
        const std::int32_t denom32 =
            static_cast<std::int32_t>(static_cast<std::uint32_t>(div_denom_ & 0xFFFF'FFFFULL));
        const std::int64_t numer = static_cast<std::int64_t>(numer32);
        const std::int64_t denom = static_cast<std::int64_t>(denom32);

        if (denom == 0) {
            div_cnt_ |= static_cast<std::uint16_t>(1u << 14u);
            div_result_ = static_cast<std::uint64_t>((numer < 0) ? 1LL : -1LL);
            div_rem_ = static_cast<std::uint64_t>(numer);
        } else {
            // Safe for INT32_MIN / -1 because both operands are widened to int64_t.
            div_result_ = static_cast<std::uint64_t>(numer / denom);
            div_rem_ = static_cast<std::uint64_t>(numer % denom);
        }
        break;
    }
    case 1u: {
        const std::int64_t numer = static_cast<std::int64_t>(div_numer_);
        const std::int32_t denom32 =
            static_cast<std::int32_t>(static_cast<std::uint32_t>(div_denom_ & 0xFFFF'FFFFULL));
        const std::int64_t denom = static_cast<std::int64_t>(denom32);

        if (denom == 0) {
            div_cnt_ |= static_cast<std::uint16_t>(1u << 14u);
            div_result_ = static_cast<std::uint64_t>((numer < 0) ? 1LL : -1LL);
            div_rem_ = static_cast<std::uint64_t>(numer);
        } else if (numer == std::numeric_limits<std::int64_t>::min() && denom == -1) {
            div_result_ = static_cast<std::uint64_t>(numer);
            div_rem_ = 0ULL;
        } else {
            div_result_ = static_cast<std::uint64_t>(numer / denom);
            div_rem_ = static_cast<std::uint64_t>(numer % denom);
        }
        break;
    }
    case 2u:
    case 3u:
    default: {
        const std::int64_t numer = static_cast<std::int64_t>(div_numer_);
        const std::int64_t denom = static_cast<std::int64_t>(div_denom_);

        if (denom == 0) {
            div_cnt_ |= static_cast<std::uint16_t>(1u << 14u);
            div_result_ = static_cast<std::uint64_t>((numer < 0) ? 1LL : -1LL);
            div_rem_ = static_cast<std::uint64_t>(numer);
        } else if (numer == std::numeric_limits<std::int64_t>::min() && denom == -1) {
            div_result_ = static_cast<std::uint64_t>(numer);
            div_rem_ = 0ULL;
        } else {
            div_result_ = static_cast<std::uint64_t>(numer / denom);
            div_rem_ = static_cast<std::uint64_t>(numer % denom);
        }
        break;
    }
    }
}

void MathUnit::RecomputeSqrt() {
    const std::uint64_t input =
        ((sqrt_cnt_ & 0x0001u) != 0u) ? sqrt_param_ : (sqrt_param_ & 0xFFFF'FFFFULL);
    sqrt_result_ = Isqrt64(input);
}

} // namespace Emulation::Ds
