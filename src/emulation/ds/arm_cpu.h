// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <memory>

#include "emulation/ds/error.h"
#include "emulation/ds/memory.h"
#include "emulation/ds/types.h"

namespace Emulation::Ds {

// Citra-guided Dynarmic::A32::Jit wrapper for Nintendo DS ARM946E-S (v5TE + CP15) & ARM7TDMI (v4T).
class ArmCpu {
public:
    ArmCpu(CpuId id, MemoryBus& bus);
    ~ArmCpu();

    ArmCpu(const ArmCpu&) = delete;
    ArmCpu& operator=(const ArmCpu&) = delete;

    void Reset(std::uint32_t entry_pc, std::uint32_t sp);

    // Executes one instruction via Dynarmic::A32::Jit::Step().
    [[nodiscard]] bool Step(ExecutionError& error);

    // Executes up to `cycles` CPU ticks via Dynarmic::A32::Jit::Run().
    [[nodiscard]] bool Run(std::uint64_t cycles, ExecutionError& error);

    // Checks pending IRQ and vectors to the CPU's IRQ handler if unmasked (CPSR.I == 0).
    void CheckInterrupt();

    void ClearCache();
    void InvalidateCacheRange(std::uint32_t addr, std::size_t length);

    [[nodiscard]] CpuId Id() const;
    [[nodiscard]] std::uint32_t Pc() const;
    [[nodiscard]] std::uint32_t Register(std::uint8_t index) const;
    void SetRegister(std::uint8_t index, std::uint32_t value);
    [[nodiscard]] std::uint32_t Cpsr() const;
    void SetCpsr(std::uint32_t value);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Emulation::Ds
