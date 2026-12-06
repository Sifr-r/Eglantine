// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "emulation/ctr/core_timing.h"
#include "emulation/ctr/error.h"
#include "emulation/ctr/kernel.h"
#include "emulation/ctr/memory.h"
#include "emulation/ctr/types.h"

namespace Emulation::Ctr {

// Citra-guided ARM11 MPCore (ARMv6K) CPU backed by Dynarmic::A32::Jit + ARM11 CP15 coprocessor.
class Arm11Cpu {
public:
    Arm11Cpu(MemorySystem& memory, KernelSystem& kernel, CoreTiming& timing);
    ~Arm11Cpu();

    Arm11Cpu(const Arm11Cpu&) = delete;
    Arm11Cpu& operator=(const Arm11Cpu&) = delete;

    void Reset(std::uint32_t entry_pc, std::uint32_t sp, std::uint32_t tls_vaddr = TlsAreaVAddr);

    // Executes a single instruction via Dynarmic::A32::Jit::Step().
    [[nodiscard]] bool Step(ExecutionError& error);

    // Executes up to `cycles` ARM11 ticks via Dynarmic::A32::Jit::Run().
    [[nodiscard]] bool Run(std::uint64_t cycles, ExecutionError& error);

    void ClearCache();
    void InvalidateCacheRange(std::uint32_t addr, std::size_t length);

    [[nodiscard]] std::uint32_t Pc() const;
    [[nodiscard]] std::uint32_t Register(std::uint8_t index) const;
    void SetRegister(std::uint8_t index, std::uint32_t value);
    [[nodiscard]] std::uint32_t Cpsr() const;
    void SetCpsr(std::uint32_t value);
    [[nodiscard]] std::uint32_t TlsVAddr() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Emulation::Ctr
