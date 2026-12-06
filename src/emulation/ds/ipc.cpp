// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ds/ipc.h"

#include <cstddef>

namespace Emulation::Ds {

namespace {

[[nodiscard]] constexpr std::size_t CpuIndex(CpuId cpu) noexcept {
    switch (cpu) {
    case CpuId::Arm9:
        return 0u;
    case CpuId::Arm7:
        return 1u;
    }
    return 0u;
}

[[nodiscard]] constexpr std::size_t PeerIndex(CpuId cpu) noexcept {
    return 1u - CpuIndex(cpu);
}

[[nodiscard]] constexpr CpuId PeerCpu(CpuId cpu) noexcept {
    switch (cpu) {
    case CpuId::Arm9:
        return CpuId::Arm7;
    case CpuId::Arm7:
        return CpuId::Arm9;
    }
    return CpuId::Arm7;
}

constexpr void SetSyncIrq(IpcIrqEvents& events, CpuId target) noexcept {
    switch (target) {
    case CpuId::Arm9:
        events.arm9_sync_irq = true;
        break;
    case CpuId::Arm7:
        events.arm7_sync_irq = true;
        break;
    }
}

constexpr void SetSendEmptyIrq(IpcIrqEvents& events, CpuId target) noexcept {
    switch (target) {
    case CpuId::Arm9:
        events.arm9_send_empty_irq = true;
        break;
    case CpuId::Arm7:
        events.arm7_send_empty_irq = true;
        break;
    }
}

constexpr void SetRecvNotEmptyIrq(IpcIrqEvents& events, CpuId target) noexcept {
    switch (target) {
    case CpuId::Arm9:
        events.arm9_recv_not_empty_irq = true;
        break;
    case CpuId::Arm7:
        events.arm7_recv_not_empty_irq = true;
        break;
    }
}

} // namespace

bool IpcSubsystem::Fifo::Push(std::uint32_t value) {
    if (Full()) {
        return false;
    }
    const std::size_t tail = (head + count) % FifoCapacity;
    data[tail] = value;
    ++count;
    return true;
}

bool IpcSubsystem::Fifo::Pop(std::uint32_t& out) {
    if (Empty()) {
        return false;
    }
    out = data[head];
    last_read = out;
    head = (head + 1u) % FifoCapacity;
    --count;
    return true;
}

void IpcSubsystem::Reset() {
    state_ = {};
    fifo_ = {};
}

std::uint16_t IpcSubsystem::ReadSync(CpuId cpu) const {
    const std::size_t self_idx = CpuIndex(cpu);
    const std::size_t peer_idx = PeerIndex(cpu);

    std::uint16_t result = static_cast<std::uint16_t>(state_[peer_idx].send_bits & 0x0Fu);
    result |= static_cast<std::uint16_t>(static_cast<std::uint16_t>(state_[self_idx].send_bits & 0x0Fu)
                                         << 8u);
    if (state_[self_idx].sync_irq_enable) {
        result |= static_cast<std::uint16_t>(1u << 14u);
    }
    return result;
}

IpcIrqEvents IpcSubsystem::WriteSync(CpuId cpu, std::uint16_t value) {
    IpcIrqEvents events{};
    const std::size_t self_idx = CpuIndex(cpu);
    const std::size_t peer_idx = PeerIndex(cpu);

    state_[self_idx].send_bits = static_cast<std::uint8_t>((value >> 8u) & 0x0Fu);
    state_[self_idx].sync_irq_enable = (value & (1u << 14u)) != 0u;

    if ((value & (1u << 13u)) != 0u && state_[peer_idx].sync_irq_enable) {
        SetSyncIrq(events, PeerCpu(cpu));
    }
    return events;
}

std::uint16_t IpcSubsystem::ReadFifoCnt(CpuId cpu) const {
    const std::size_t self_idx = CpuIndex(cpu);
    const std::size_t peer_idx = PeerIndex(cpu);
    const Fifo& send_fifo = fifo_[self_idx];
    const Fifo& recv_fifo = fifo_[peer_idx];
    const CpuIpcState& self_state = state_[self_idx];

    std::uint16_t result = 0u;
    if (send_fifo.Empty()) {
        result |= static_cast<std::uint16_t>(1u << 0u);
    }
    if (send_fifo.Full()) {
        result |= static_cast<std::uint16_t>(1u << 1u);
    }
    if (self_state.send_empty_irq_enable) {
        result |= static_cast<std::uint16_t>(1u << 2u);
    }
    if (recv_fifo.Empty()) {
        result |= static_cast<std::uint16_t>(1u << 8u);
    }
    if (recv_fifo.Full()) {
        result |= static_cast<std::uint16_t>(1u << 9u);
    }
    if (self_state.recv_not_empty_irq_enable) {
        result |= static_cast<std::uint16_t>(1u << 10u);
    }
    if (self_state.fifo_error) {
        result |= static_cast<std::uint16_t>(1u << 14u);
    }
    if (self_state.fifo_enable) {
        result |= static_cast<std::uint16_t>(1u << 15u);
    }
    return result;
}

IpcIrqEvents IpcSubsystem::WriteFifoCnt(CpuId cpu, std::uint16_t value) {
    IpcIrqEvents events{};
    const std::size_t self_idx = CpuIndex(cpu);
    const std::size_t peer_idx = PeerIndex(cpu);
    CpuIpcState& self_state = state_[self_idx];

    const bool was_send_empty = fifo_[self_idx].Empty();
    if ((value & (1u << 3u)) != 0u) {
        fifo_[self_idx].Clear();
    }

    const bool prev_send_empty_irq = self_state.send_empty_irq_enable;
    const bool prev_recv_not_empty_irq = self_state.recv_not_empty_irq_enable;

    self_state.send_empty_irq_enable = (value & (1u << 2u)) != 0u;
    self_state.recv_not_empty_irq_enable = (value & (1u << 10u)) != 0u;

    if ((value & (1u << 14u)) != 0u) {
        self_state.fifo_error = false;
    }
    self_state.fifo_enable = (value & (1u << 15u)) != 0u;

    if (self_state.send_empty_irq_enable && fifo_[self_idx].Empty() &&
        (!prev_send_empty_irq || !was_send_empty)) {
        SetSendEmptyIrq(events, cpu);
    }
    if (self_state.recv_not_empty_irq_enable && !prev_recv_not_empty_irq &&
        !fifo_[peer_idx].Empty()) {
        SetRecvNotEmptyIrq(events, cpu);
    }

    return events;
}

IpcIrqEvents IpcSubsystem::WriteFifoSend(CpuId cpu, std::uint32_t value) {
    IpcIrqEvents events{};
    const std::size_t self_idx = CpuIndex(cpu);
    const std::size_t peer_idx = PeerIndex(cpu);

    if (!state_[self_idx].fifo_enable) {
        return events;
    }

    if (fifo_[self_idx].Full()) {
        state_[self_idx].fifo_error = true;
        return events;
    }

    const bool was_empty = fifo_[self_idx].Empty();
    static_cast<void>(fifo_[self_idx].Push(value));

    if (was_empty && state_[peer_idx].recv_not_empty_irq_enable) {
        SetRecvNotEmptyIrq(events, PeerCpu(cpu));
    }

    return events;
}

std::uint32_t IpcSubsystem::ReadFifoRecv(CpuId cpu, IpcIrqEvents& irq_out) {
    irq_out = {};
    const std::size_t self_idx = CpuIndex(cpu);
    const std::size_t peer_idx = PeerIndex(cpu);

    if (!state_[self_idx].fifo_enable) {
        return fifo_[peer_idx].last_read;
    }

    if (fifo_[peer_idx].Empty()) {
        state_[self_idx].fifo_error = true;
        return fifo_[peer_idx].last_read;
    }

    std::uint32_t word = fifo_[peer_idx].last_read;
    static_cast<void>(fifo_[peer_idx].Pop(word));

    if (fifo_[peer_idx].Empty() && state_[peer_idx].send_empty_irq_enable) {
        SetSendEmptyIrq(irq_out, PeerCpu(cpu));
    }

    return word;
}

} // namespace Emulation::Ds
