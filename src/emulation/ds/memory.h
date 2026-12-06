// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "emulation/ds/cartridge.h"
#include "emulation/ds/dma_timers.h"
#include "emulation/ds/error.h"
#include "emulation/ds/ipc.h"
#include "emulation/ds/ppu.h"
#include "emulation/ds/types.h"

namespace Emulation::Ds {

// Dual-bus Nintendo DS memory map, interrupt controllers, I/O registers, and HLE BIOS SWIs.
class MemoryBus {
public:
    MemoryBus();

    void Reset();

    // Loads ARM9 & ARM7 direct-boot payloads and mirrors the NDS header at 0x027FFE00.
    void LoadDirectBoot(const Cartridge& cart);

    // CP15 TCM configuration (called by ARM9 CP15 coprocessor).
    void SetItcmConfig(bool enabled, std::uint32_t size);
    void SetDtcmConfig(bool enabled, std::uint32_t base, std::uint32_t size);
    [[nodiscard]] bool IsItcmEnabled() const {
        return itcm_enabled_;
    }
    [[nodiscard]] bool IsDtcmEnabled() const {
        return dtcm_enabled_;
    }
    [[nodiscard]] std::uint32_t DtcmBase() const {
        return dtcm_base_;
    }

    // Strict-mode vs bus-mode memory access.
    [[nodiscard]] std::uint8_t Read8(CpuId cpu, std::uint32_t addr, MemoryError* err = nullptr) const;
    [[nodiscard]] std::uint16_t Read16(CpuId cpu, std::uint32_t addr, MemoryError* err = nullptr) const;
    [[nodiscard]] std::uint32_t Read32(CpuId cpu, std::uint32_t addr, MemoryError* err = nullptr) const;
    [[nodiscard]] std::optional<std::uint32_t> ReadCode(CpuId cpu, std::uint32_t addr,
                                                        MemoryError* err = nullptr) const;

    void Write8(CpuId cpu, std::uint32_t addr, std::uint8_t value, MemoryError* err = nullptr);
    void Write16(CpuId cpu, std::uint32_t addr, std::uint16_t value, MemoryError* err = nullptr);
    void Write32(CpuId cpu, std::uint32_t addr, std::uint32_t value, MemoryError* err = nullptr);

    // Checks whether `addr` is backed by a mapped region on `cpu` (for strict word inspection).
    [[nodiscard]] bool IsAddressMapped(CpuId cpu, std::uint32_t addr) const;

    // Interrupt management.
    void RequestIrq(CpuId cpu, std::uint32_t irq_mask);
    [[nodiscard]] bool HasPendingIrq(CpuId cpu) const;
    [[nodiscard]] bool IsHalted(CpuId cpu) const {
        return cpu_halted_[static_cast<std::size_t>(cpu)];
    }
    void SetHalted(CpuId cpu, bool halted) {
        cpu_halted_[static_cast<std::size_t>(cpu)] = halted;
    }

    // Updates keypad & touchscreen state from frontend InputState.
    void SetInput(const InputState& input);

    // Advances scanline display status (VCOUNT/DISPSTAT) and triggers VBlank/HBlank IRQs & DMAs.
    void OnScanlineStart(std::uint16_t vcount);
    void OnHBlankStart(std::uint16_t vcount);
    void TickTimers(std::uint32_t arm7_cycles);

    // HLE BIOS Software Interrupt dispatcher (SWI #imm).
    void HandleSwi(CpuId cpu, std::uint8_t swi, std::array<std::uint32_t, 16>& regs);

    [[nodiscard]] Cartridge& GetCartridge() {
        return cartridge_;
    }
    [[nodiscard]] const Cartridge& GetCartridge() const {
        return cartridge_;
    }
    [[nodiscard]] Ppu& GetPpu() {
        return ppu_;
    }
    [[nodiscard]] const Ppu& GetPpu() const {
        return ppu_;
    }
    [[nodiscard]] IpcSubsystem& GetIpc() {
        return ipc_;
    }
    [[nodiscard]] MathUnit& GetMath() {
        return math_;
    }

private:
    struct CpuIrqState {
        std::uint32_t ime = 0;
        std::uint32_t ie = 0;
        std::uint32_t irq_flags = 0;
        std::uint16_t dispstat = 0;
    };

    void ApplyIpcIrqs(const IpcIrqEvents& events);
    DmaController::BusCallbacks MakeDmaCallbacks(CpuId cpu);

    [[nodiscard]] std::uint32_t ReadIo32(CpuId cpu, std::uint32_t addr) const;
    [[nodiscard]] std::uint16_t ReadIo16(CpuId cpu, std::uint32_t addr) const;
    [[nodiscard]] std::uint8_t ReadIo8(CpuId cpu, std::uint32_t addr) const;
    void WriteIo32(CpuId cpu, std::uint32_t addr, std::uint32_t value);
    void WriteIo16(CpuId cpu, std::uint32_t addr, std::uint16_t value);
    void WriteIo8(CpuId cpu, std::uint32_t addr, std::uint8_t value);

    [[nodiscard]] std::uint8_t ReadSharedWram(CpuId cpu, std::uint32_t addr) const;
    void WriteSharedWram(CpuId cpu, std::uint32_t addr, std::uint8_t value);
    [[nodiscard]] const std::uint8_t* ResolveSharedWram(CpuId cpu, std::uint32_t addr) const;
    [[nodiscard]] std::uint8_t* ResolveSharedWram(CpuId cpu, std::uint32_t addr);

    enum class Region : std::uint8_t {
        Unmapped,
        Itcm,
        Dtcm,
        MainRam,
        SharedWram,
        Arm7Wram,
        Io,
        Palette,
        Vram,
        Oam,
    };

    [[nodiscard]] Region ClassifyRegion(CpuId cpu, std::uint32_t addr,
                                        bool allow_data_only) const;
    template <typename T>
    [[nodiscard]] T ReadImpl(CpuId cpu, std::uint32_t addr, MemoryError* err,
                             AccessKind access = AccessKind::Read) const;
    template <typename T>
    void WriteImpl(CpuId cpu, std::uint32_t addr, T value, MemoryError* err);

    std::vector<std::uint8_t> main_ram_;
    std::array<std::uint8_t, SharedWramSize> shared_wram_{};
    std::array<std::uint8_t, Arm7WramSize> arm7_wram_{};
    std::array<std::uint8_t, ItcmSize> itcm_{};
    std::array<std::uint8_t, DtcmSize> dtcm_{};

    bool itcm_enabled_ = true;
    std::uint32_t itcm_size_ = ItcmSize;
    bool dtcm_enabled_ = true;
    std::uint32_t dtcm_base_ = DefaultDtcmBase;
    std::uint32_t dtcm_size_ = DtcmSize;

    std::uint8_t wram_cnt_ = 0x03; // Default: all 32 KiB shared WRAM mapped to ARM7
    std::uint16_t exmem_cnt_ = 0;
    std::uint8_t postflg_arm9_ = 1;
    std::uint8_t postflg_arm7_ = 1;
    std::uint16_t vcount_ = 0;
    std::uint16_t key_input_ = 0x03FFu;
    std::uint16_t ext_key_in_ = 0x007Fu;
    std::uint16_t touch_x_ = 0;
    std::uint16_t touch_y_ = 0;
    bool touch_pressed_ = false;

    std::array<CpuIrqState, 2> irq_{};
    std::array<bool, 2> cpu_halted_{};
    std::array<TimerUnit, 2> timers_{};
    std::array<DmaController, 2> dmas_{};

    Cartridge cartridge_;
    Ppu ppu_;
    IpcSubsystem ipc_;
    MathUnit math_;
};

} // namespace Emulation::Ds
