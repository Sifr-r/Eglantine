// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "emulation/ds/arm_cpu.h"
#include "emulation/ds/cartridge.h"
#include "emulation/ds/error.h"
#include "emulation/ds/memory.h"
#include "emulation/ds/ppu.h"
#include "emulation/ds/timing.h"
#include "emulation/ds/types.h"

namespace Emulation::Ds {

// First-party native C++20 Nintendo DS core (Citra-guided dual Dynarmic A32 architecture).
class DsEmulator {
public:
    [[nodiscard]] static std::unique_ptr<DsEmulator> Create(std::span<const std::uint8_t> rom,
                                                            LoadError& error,
                                                            std::span<const std::uint8_t> save = {});

    ~DsEmulator() = default;

    DsEmulator(const DsEmulator&) = delete;
    DsEmulator& operator=(const DsEmulator&) = delete;

    void Reset();

    // Runs one full NDS display frame (263 scanlines, ~59.826 Hz) on synchronized ARM9 & ARM7.
    [[nodiscard]] bool RunFrame(const InputState& input, ExecutionError& error);

    // Retires one ARM9 instruction followed by one ARM7 instruction.
    [[nodiscard]] bool Step(ExecutionError& error);

    // Executes ARM9+ARM7 rounds until predicate returns true, max_steps elapses, or a fault occurs.
    [[nodiscard]] bool RunUntil(std::size_t max_steps,
                                const std::function<bool(const DsEmulator&)>& stop_predicate,
                                RunOutcome& outcome, ExecutionError& error);

    [[nodiscard]] std::uint32_t Pc(CpuId cpu) const;
    [[nodiscard]] std::uint32_t Register(CpuId cpu, std::uint8_t index) const;
    [[nodiscard]] std::uint32_t Cpsr(CpuId cpu) const;
    [[nodiscard]] std::optional<std::uint32_t> ReadWord(CpuId cpu, std::uint32_t addr,
                                                        MemoryError* err = nullptr) const;

    [[nodiscard]] std::span<const std::uint32_t> TopScreen() const {
        return bus_.GetPpu().TopScreen();
    }
    [[nodiscard]] std::span<const std::uint32_t> BottomScreen() const {
        return bus_.GetPpu().BottomScreen();
    }
    [[nodiscard]] std::span<const std::uint32_t> CombinedVideo() const {
        return bus_.GetPpu().CombinedVideo();
    }
    [[nodiscard]] std::size_t Width() const {
        return CombinedWidth;
    }
    [[nodiscard]] std::size_t Height() const {
        return CombinedHeight;
    }
    [[nodiscard]] double FrameRate() const {
        return FrameRateHz;
    }
    [[nodiscard]] const RomHeader& Header() const {
        return bus_.GetCartridge().Header();
    }
    [[nodiscard]] std::span<const std::uint8_t> SaveData() const {
        return bus_.GetCartridge().SaveData();
    }

    [[nodiscard]] MemoryBus& GetBus() {
        return bus_;
    }
    [[nodiscard]] const MemoryBus& GetBus() const {
        return bus_;
    }
    [[nodiscard]] Timing& GetTiming() {
        return timing_;
    }

private:
    DsEmulator();

    Timing timing_;
    MemoryBus bus_;
    std::unique_ptr<ArmCpu> arm9_;
    std::unique_ptr<ArmCpu> arm7_;
    std::optional<ExecutionError> latched_fault_;
};

} // namespace Emulation::Ds
