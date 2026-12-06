// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ds/emulator.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace Emulation::Ds {
namespace {

constexpr std::uint32_t Arm9InitialSp = DefaultDtcmBase + DtcmSize - 0x80u;
constexpr std::uint32_t Arm7InitialSp = Arm7WramBase + Arm7WramSize - 0x100u;

constexpr std::uint64_t HdrawArm7Ticks = static_cast<std::uint64_t>(HdrawCyclesArm7);
constexpr std::uint64_t HdrawArm9Ticks = HdrawArm7Ticks * 2ULL;
constexpr std::uint64_t HblankArm7Ticks = static_cast<std::uint64_t>(HblankCyclesArm7);
constexpr std::uint64_t HblankArm9Ticks = HblankArm7Ticks * 2ULL;

} // namespace

std::unique_ptr<DsEmulator> DsEmulator::Create(std::span<const std::uint8_t> rom, LoadError& error,
                                               std::span<const std::uint8_t> save) {
    error = LoadError{};
    std::unique_ptr<DsEmulator> emu(new DsEmulator());
    if (!emu->bus_.GetCartridge().Load(rom, save, error)) {
        return nullptr;
    }
    emu->Reset();
    return emu;
}

DsEmulator::DsEmulator()
    : timing_{},
      bus_{},
      arm9_(std::make_unique<ArmCpu>(CpuId::Arm9, bus_)),
      arm7_(std::make_unique<ArmCpu>(CpuId::Arm7, bus_)),
      latched_fault_{} {}

void DsEmulator::Reset() {
    latched_fault_.reset();
    timing_.Reset();
    bus_.Reset();
    bus_.LoadDirectBoot(bus_.GetCartridge());

    const RomHeader& header = bus_.GetCartridge().Header();
    arm9_->Reset(header.arm9.entry_address, Arm9InitialSp);
    arm7_->Reset(header.arm7.entry_address, Arm7InitialSp);
}

bool DsEmulator::RunFrame(const InputState& input, ExecutionError& error) {
    if (latched_fault_.has_value()) {
        error = *latched_fault_;
        return false;
    }

    error = ExecutionError{};
    bus_.SetInput(input);

    for (std::uint16_t vcount = 0; vcount < ScanlinesPerFrame; ++vcount) {
        bus_.OnScanlineStart(vcount);
        arm9_->CheckInterrupt();
        arm7_->CheckInterrupt();

        if (!arm9_->Run(HdrawArm9Ticks, error)) {
            latched_fault_ = error;
            return false;
        }
        if (!arm7_->Run(HdrawArm7Ticks, error)) {
            latched_fault_ = error;
            return false;
        }
        arm9_->CheckInterrupt();
        arm7_->CheckInterrupt();
        bus_.TickTimers(HdrawCyclesArm7);
        timing_.AdvanceArm7Ticks(HdrawArm7Ticks);

        if (vcount < VisibleScanlines) {
            bus_.GetPpu().RenderScanline(vcount);
        }

        bus_.OnHBlankStart(vcount);
        arm9_->CheckInterrupt();
        arm7_->CheckInterrupt();

        if (!arm9_->Run(HblankArm9Ticks, error)) {
            latched_fault_ = error;
            return false;
        }
        if (!arm7_->Run(HblankArm7Ticks, error)) {
            latched_fault_ = error;
            return false;
        }
        arm9_->CheckInterrupt();
        arm7_->CheckInterrupt();
        bus_.TickTimers(HblankCyclesArm7);
        timing_.AdvanceArm7Ticks(HblankArm7Ticks);
    }

    bus_.GetPpu().FinalizeFrame();
    return true;
}

bool DsEmulator::Step(ExecutionError& error) {
    if (latched_fault_.has_value()) {
        error = *latched_fault_;
        return false;
    }

    error = ExecutionError{};
    if (!arm9_->Step(error)) {
        latched_fault_ = error;
        return false;
    }
    if (!arm7_->Step(error)) {
        latched_fault_ = error;
        return false;
    }

    timing_.AdvanceArm7Ticks(1);
    return true;
}

bool DsEmulator::RunUntil(std::size_t max_steps,
                          const std::function<bool(const DsEmulator&)>& stop_predicate,
                          RunOutcome& outcome, ExecutionError& error) {
    outcome = RunOutcome{
        .steps = 0,
        .reason = StopReason::BudgetExhausted,
    };

    if (latched_fault_.has_value()) {
        error = *latched_fault_;
        return false;
    }

    error = ExecutionError{};
    if (stop_predicate && stop_predicate(*this)) {
        outcome = RunOutcome{
            .steps = 0,
            .reason = StopReason::ConditionMet,
        };
        return true;
    }

    for (std::size_t step = 1; step <= max_steps; ++step) {
        if (!Step(error)) {
            outcome = RunOutcome{
                .steps = step - 1,
                .reason = StopReason::BudgetExhausted,
            };
            return false;
        }
        if (stop_predicate && stop_predicate(*this)) {
            outcome = RunOutcome{
                .steps = step,
                .reason = StopReason::ConditionMet,
            };
            return true;
        }
    }

    outcome = RunOutcome{
        .steps = max_steps,
        .reason = StopReason::BudgetExhausted,
    };
    return true;
}

std::uint32_t DsEmulator::Pc(CpuId cpu) const {
    switch (cpu) {
    case CpuId::Arm9:
        return arm9_->Pc();
    case CpuId::Arm7:
        return arm7_->Pc();
    }
    return arm9_->Pc();
}

std::uint32_t DsEmulator::Register(CpuId cpu, std::uint8_t index) const {
    switch (cpu) {
    case CpuId::Arm9:
        return arm9_->Register(index);
    case CpuId::Arm7:
        return arm7_->Register(index);
    }
    return arm9_->Register(index);
}

std::uint32_t DsEmulator::Cpsr(CpuId cpu) const {
    switch (cpu) {
    case CpuId::Arm9:
        return arm9_->Cpsr();
    case CpuId::Arm7:
        return arm7_->Cpsr();
    }
    return arm9_->Cpsr();
}

std::optional<std::uint32_t> DsEmulator::ReadWord(CpuId cpu, std::uint32_t addr,
                                                  MemoryError* err) const {
    if (err != nullptr) {
        *err = MemoryError{};
    }

    if ((addr & 3u) != 0u) {
        if (err != nullptr) {
            *err = MemoryError{
                .kind = MemoryErrorKind::Misaligned,
                .cpu = cpu,
                .access = AccessKind::Read,
                .address = addr,
                .size = 4,
            };
        }
        return std::nullopt;
    }

    if (!bus_.IsAddressMapped(cpu, addr)) {
        if (err != nullptr) {
            *err = MemoryError{
                .kind = MemoryErrorKind::Unmapped,
                .cpu = cpu,
                .access = AccessKind::Read,
                .address = addr,
                .size = 4,
            };
        }
        return std::nullopt;
    }

    MemoryError read_err{};
    const std::uint32_t value = bus_.Read32(cpu, addr, &read_err);
    if (!read_err.Ok()) {
        if (err != nullptr) {
            *err = read_err;
        }
        return std::nullopt;
    }
    return value;
}

} // namespace Emulation::Ds
