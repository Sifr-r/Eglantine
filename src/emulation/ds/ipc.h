// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>

#include "emulation/ds/types.h"

namespace Emulation::Ds {

struct IpcIrqEvents {
    bool arm9_sync_irq = false;
    bool arm7_sync_irq = false;
    bool arm9_send_empty_irq = false;
    bool arm7_send_empty_irq = false;
    bool arm9_recv_not_empty_irq = false;
    bool arm7_recv_not_empty_irq = false;
};

// Hardware ARM9 <-> ARM7 IPCSYNC and bidirectional 16-word IPCFIFO registers.
class IpcSubsystem {
public:
    IpcSubsystem() = default;

    void Reset();

    [[nodiscard]] std::uint16_t ReadSync(CpuId cpu) const;
    IpcIrqEvents WriteSync(CpuId cpu, std::uint16_t value);

    [[nodiscard]] std::uint16_t ReadFifoCnt(CpuId cpu) const;
    IpcIrqEvents WriteFifoCnt(CpuId cpu, std::uint16_t value);

    IpcIrqEvents WriteFifoSend(CpuId cpu, std::uint32_t value);
    std::uint32_t ReadFifoRecv(CpuId cpu, IpcIrqEvents& irq_out);

private:
    static constexpr std::size_t FifoCapacity = 16;

    struct Fifo {
        std::array<std::uint32_t, FifoCapacity> data{};
        std::size_t head = 0;
        std::size_t count = 0;
        std::uint32_t last_read = 0;

        [[nodiscard]] bool Empty() const {
            return count == 0;
        }
        [[nodiscard]] bool Full() const {
            return count >= FifoCapacity;
        }
        void Clear() {
            head = 0;
            count = 0;
        }
        bool Push(std::uint32_t value);
        bool Pop(std::uint32_t& out);
    };

    struct CpuIpcState {
        std::uint8_t send_bits = 0;
        bool sync_irq_enable = false;
        bool fifo_enable = false;
        bool send_empty_irq_enable = false;
        bool recv_not_empty_irq_enable = false;
        bool fifo_error = false;
    };

    std::array<CpuIpcState, 2> state_{};
    // fifo_[0]: ARM9 -> ARM7; fifo_[1]: ARM7 -> ARM9.
    std::array<Fifo, 2> fifo_{};
};

} // namespace Emulation::Ds
