// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ctr/emulator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

namespace Emulation::Ctr {

namespace {

constexpr std::uint32_t MaxMainStackSize = 0x0100'0000u; // 16 MiB safety cap below StackTopVAddr

} // namespace

std::unique_ptr<CtrEmulator> CtrEmulator::Create(std::span<const std::uint8_t> image,
                                                 LoadError& error) {
    LoadedProgram program{};
    if (!LoadProgram(image, program, error)) {
        return nullptr;
    }

    auto emulator = std::unique_ptr<CtrEmulator>(new CtrEmulator(std::move(program)));
    emulator->Reset();
    return emulator;
}

CtrEmulator::CtrEmulator(LoadedProgram program)
    : program_(std::move(program))
    , timing_()
    , memory_()
    , video_()
    , kernel_()
    , services_()
    , cpu_(std::make_unique<Arm11Cpu>(memory_, kernel_, timing_))
    , latched_fault_() {
    services_.BindKernel(kernel_, memory_, video_, timing_);
}

void CtrEmulator::Reset() {
    latched_fault_.reset();
    timing_.Reset();
    memory_.Reset();
    video_.Reset();
    kernel_.Reset();
    services_.Reset(kernel_, memory_);

    LoadProgramIntoMemory();

    const std::uint32_t requested_stack =
        program_.stack_size != 0u ? program_.stack_size : StackAreaSize;
    const std::uint32_t clamped_stack = std::clamp(requested_stack, PageSize, MaxMainStackSize);
    const std::uint32_t aligned_stack_size = (clamped_stack + PageMask) & ~PageMask;
    const std::uint32_t stack_base = StackTopVAddr - aligned_stack_size;
    static_cast<void>(memory_.MapOwnedMemory(stack_base, aligned_stack_size,
                                             PagePermission::ReadWrite, MemoryState::Private));

    cpu_->Reset(program_.entry_point, StackTopVAddr, TlsAreaVAddr);
}

void CtrEmulator::LoadProgramIntoMemory() {
    for (const LoadedSegment& seg : program_.segments) {
        if (seg.mapped_size == 0u) {
            continue;
        }

        if (!memory_.MapOwnedMemory(seg.base_vaddr, seg.mapped_size, seg.permission,
                                    MemoryState::Code)) {
            continue;
        }

        if (!seg.data.empty()) {
            const std::size_t write_len =
                std::min<std::size_t>(seg.data.size(), static_cast<std::size_t>(seg.mapped_size));
            static_cast<void>(memory_.WriteLoaderBytes(
                seg.base_vaddr, std::span<const std::uint8_t>(seg.data.data(), write_len)));
        }
    }
}

bool CtrEmulator::RunFrame(const InputState& input, ExecutionError& error) {
    if (latched_fault_.has_value()) {
        error = *latched_fault_;
        return false;
    }

    error = ExecutionError{};
    memory_.UpdateSharedPage(timing_.GetTicks(), input.slider_3d);
    services_.OnFrameUpdate(input, kernel_, memory_, video_, timing_);

    if (!kernel_.HasProcessExited() && !kernel_.HasGuestBreak()) {
        if (!cpu_->Run(TicksPerFrame, error)) {
            latched_fault_ = error;
            return false;
        }
    }

    video_.RenderFrame(memory_);
    return true;
}

bool CtrEmulator::Step(ExecutionError& error) {
    if (latched_fault_.has_value()) {
        error = *latched_fault_;
        return false;
    }

    error = ExecutionError{};
    if (kernel_.HasProcessExited() || kernel_.HasGuestBreak()) {
        return true;
    }

    if (!cpu_->Step(error)) {
        latched_fault_ = error;
        return false;
    }

    return true;
}

bool CtrEmulator::RunUntil(std::size_t max_steps,
                           const std::function<bool(const CtrEmulator&)>& stop_predicate,
                           RunOutcome& outcome, ExecutionError& error) {
    outcome = RunOutcome{};
    if (latched_fault_.has_value()) {
        error = *latched_fault_;
        return false;
    }

    error = ExecutionError{};
    if (stop_predicate && stop_predicate(*this)) {
        outcome = RunOutcome{0u, StopReason::ConditionMet};
        return true;
    }

    for (std::size_t step = 1u; step <= max_steps; ++step) {
        if (!Step(error)) {
            outcome = RunOutcome{step - 1u, StopReason::BudgetExhausted};
            return false;
        }
        if (kernel_.HasProcessExited()) {
            outcome = RunOutcome{step, StopReason::ProcessExited};
            return true;
        }
        if (kernel_.HasGuestBreak()) {
            outcome = RunOutcome{step, StopReason::GuestBreak};
            return true;
        }
        if (stop_predicate && stop_predicate(*this)) {
            outcome = RunOutcome{step, StopReason::ConditionMet};
            return true;
        }
    }

    outcome = RunOutcome{max_steps, StopReason::BudgetExhausted};
    return true;
}

} // namespace Emulation::Ctr
