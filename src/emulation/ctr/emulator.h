// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "emulation/ctr/arm11_cpu.h"
#include "emulation/ctr/core_timing.h"
#include "emulation/ctr/error.h"
#include "emulation/ctr/kernel.h"
#include "emulation/ctr/loader.h"
#include "emulation/ctr/memory.h"
#include "emulation/ctr/services.h"
#include "emulation/ctr/types.h"
#include "emulation/ctr/video.h"

namespace Emulation::Ctr {

// First-party native C++20 Nintendo 3DS core (Citra-guided architecture).
class CtrEmulator {
public:
    [[nodiscard]] static std::unique_ptr<CtrEmulator> Create(std::span<const std::uint8_t> image,
                                                             LoadError& error);

    ~CtrEmulator() = default;

    CtrEmulator(const CtrEmulator&) = delete;
    CtrEmulator& operator=(const CtrEmulator&) = delete;

    void Reset();

    // Runs one 3DS display frame (~59.83 Hz), updating HID, ticking ARM11, and presenting video.
    [[nodiscard]] bool RunFrame(const InputState& input, ExecutionError& error);

    // Executes one ARM11 instruction. Faults are latched and returned on subsequent calls.
    [[nodiscard]] bool Step(ExecutionError& error);

    // Executes instructions until predicate returns true, max_steps elapses, process exits, or a fault occurs.
    [[nodiscard]] bool RunUntil(std::size_t max_steps,
                                const std::function<bool(const CtrEmulator&)>& stop_predicate,
                                RunOutcome& outcome, ExecutionError& error);

    [[nodiscard]] std::uint32_t Pc() const {
        return cpu_->Pc();
    }
    [[nodiscard]] std::uint32_t Register(std::uint8_t index) const {
        return cpu_->Register(index);
    }
    [[nodiscard]] std::uint32_t Cpsr() const {
        return cpu_->Cpsr();
    }
    [[nodiscard]] std::optional<std::uint32_t> ReadWord(std::uint32_t vaddr,
                                                        MemoryError* err = nullptr) const {
        return memory_.Read32(vaddr, err);
    }

    [[nodiscard]] std::span<const std::uint32_t> TopScreen() const {
        return video_.TopScreen();
    }
    [[nodiscard]] std::span<const std::uint32_t> BottomScreen() const {
        return video_.BottomScreen();
    }
    [[nodiscard]] std::span<const std::uint32_t> CombinedVideo() const {
        return video_.CombinedVideo();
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
    [[nodiscard]] const LoadedProgram& ProgramInfo() const {
        return program_;
    }
    [[nodiscard]] const std::vector<std::string>& DebugOutput() const {
        return kernel_.DebugOutput();
    }
    [[nodiscard]] bool HasProcessExited() const {
        return kernel_.HasProcessExited();
    }

    [[nodiscard]] MemorySystem& GetMemory() {
        return memory_;
    }
    [[nodiscard]] const MemorySystem& GetMemory() const {
        return memory_;
    }
    [[nodiscard]] KernelSystem& GetKernel() {
        return kernel_;
    }
    [[nodiscard]] VideoCore& GetVideo() {
        return video_;
    }
    [[nodiscard]] CoreTiming& GetTiming() {
        return timing_;
    }

private:
    explicit CtrEmulator(LoadedProgram program);
    void LoadProgramIntoMemory();

    LoadedProgram program_;
    CoreTiming timing_;
    MemorySystem memory_;
    VideoCore video_;
    KernelSystem kernel_;
    ServiceManager services_;
    std::unique_ptr<Arm11Cpu> cpu_;
    std::optional<ExecutionError> latched_fault_;
};

} // namespace Emulation::Ctr
