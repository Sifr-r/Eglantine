// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "emulation/ds/types.h"

namespace Emulation::Ds {

[[nodiscard]] std::uint32_t Isqrt64(std::uint64_t value) noexcept;

// Hardware 4-channel timer unit (one instance per CPU, both clocked at ARM7 33.513982 MHz).
class TimerUnit {
public:
    TimerUnit() = default;

    void Reset();

    [[nodiscard]] std::uint16_t ReadCounter(std::size_t ch) const;
    [[nodiscard]] std::uint16_t ReadControl(std::size_t ch) const;
    void WriteReload(std::size_t ch, std::uint16_t value);
    void WriteControl(std::size_t ch, std::uint16_t value);

    // Advances timers by `arm7_cycles` and returns bitmask of triggered timer IRQs (IrqTimer0..3).
    [[nodiscard]] std::uint32_t Tick(std::uint32_t arm7_cycles);

private:
    struct Channel {
        std::uint16_t reload = 0;
        std::uint16_t counter = 0;
        std::uint16_t control = 0;
        std::uint32_t prescaler_accum = 0;
    };

    std::array<Channel, 4> channels_{};
};

// Hardware 4-channel DMA controller (one instance per CPU).
class DmaController {
public:
    using Read16Fn = std::function<std::uint16_t(std::uint32_t)>;
    using Read32Fn = std::function<std::uint32_t(std::uint32_t)>;
    using Write16Fn = std::function<void(std::uint32_t, std::uint16_t)>;
    using Write32Fn = std::function<void(std::uint32_t, std::uint32_t)>;

    enum class TimingMode : std::uint8_t {
        Immediate = 0,
        VBlank = 1,
        HBlank = 2,
    };

    struct BusCallbacks {
        Read16Fn read16;
        Read32Fn read32;
        Write16Fn write16;
        Write32Fn write32;
    };

    DmaController() = default;

    void Reset();

    [[nodiscard]] std::uint32_t ReadSource(std::size_t ch) const;
    [[nodiscard]] std::uint32_t ReadDest(std::size_t ch) const;
    [[nodiscard]] std::uint32_t ReadControl(std::size_t ch) const;
    [[nodiscard]] std::uint32_t ReadFill(std::size_t ch) const;

    void WriteSource(std::size_t ch, std::uint32_t value);
    void WriteDest(std::size_t ch, std::uint32_t value);
    void WriteFill(std::size_t ch, std::uint32_t value);
    // Returns DMA IRQ bitmask if an immediate transfer completed with IRQ enabled.
    [[nodiscard]] std::uint32_t WriteControl(std::size_t ch, std::uint32_t value, bool is_arm9,
                                             const BusCallbacks& bus);

    // Triggers scheduled VBlank / HBlank DMA channels and returns triggered DMA IRQ bitmask.
    [[nodiscard]] std::uint32_t Trigger(TimingMode mode, bool is_arm9, const BusCallbacks& bus);

private:
    struct Channel {
        std::uint32_t sad = 0;
        std::uint32_t dad = 0;
        std::uint32_t cnt = 0;
        std::uint32_t fill = 0;
        std::uint32_t internal_src = 0;
        std::uint32_t internal_dst = 0;
        bool active = false;
    };

    std::uint32_t ExecuteChannel(std::size_t ch, bool is_arm9, const BusCallbacks& bus);

    std::array<Channel, 4> channels_{};
};

// ARM9 Hardware Divider (0x04000280) and Square Root (0x040002B0) accelerator.
class MathUnit {
public:
    MathUnit() = default;

    void Reset();

    [[nodiscard]] std::uint16_t ReadDivCnt() const {
        return div_cnt_;
    }
    void WriteDivCnt(std::uint16_t value);

    [[nodiscard]] std::uint64_t ReadDivNumer() const {
        return div_numer_;
    }
    void WriteDivNumerLow(std::uint32_t value);
    void WriteDivNumerHigh(std::uint32_t value);

    [[nodiscard]] std::uint64_t ReadDivDenom() const {
        return div_denom_;
    }
    void WriteDivDenomLow(std::uint32_t value);
    void WriteDivDenomHigh(std::uint32_t value);

    [[nodiscard]] std::uint64_t ReadDivResult() const {
        return div_result_;
    }
    [[nodiscard]] std::uint64_t ReadDivRem() const {
        return div_rem_;
    }

    [[nodiscard]] std::uint16_t ReadSqrtCnt() const {
        return sqrt_cnt_;
    }
    void WriteSqrtCnt(std::uint16_t value);

    [[nodiscard]] std::uint64_t ReadSqrtParam() const {
        return sqrt_param_;
    }
    void WriteSqrtParamLow(std::uint32_t value);
    void WriteSqrtParamHigh(std::uint32_t value);

    [[nodiscard]] std::uint32_t ReadSqrtResult() const {
        return sqrt_result_;
    }

private:
    void RecomputeDiv();
    void RecomputeSqrt();

    std::uint16_t div_cnt_ = 0;
    std::uint64_t div_numer_ = 0;
    std::uint64_t div_denom_ = 0;
    std::uint64_t div_result_ = 0;
    std::uint64_t div_rem_ = 0;

    std::uint16_t sqrt_cnt_ = 0;
    std::uint64_t sqrt_param_ = 0;
    std::uint32_t sqrt_result_ = 0;
};

} // namespace Emulation::Ds
