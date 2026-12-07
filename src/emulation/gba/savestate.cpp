// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/gba/savestate.h"
#include "emulation/gba/bus.h"
#include "emulation/gba/cpu.h"
#include "emulation/gba/types.h"
#include "emulation/handheld_common/endian.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <type_traits>

namespace Emulation::Gba {
namespace {

constexpr std::array<std::uint8_t, 8> Magic = {'E', 'G', 'L', 'G', 'B', 'A', '0', '1'};
constexpr std::uint32_t Version = 2;
constexpr std::size_t MaxStateBytes = 4 * 1024 * 1024;

std::uint32_t Crc32(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint8_t b : bytes) {
        crc ^= b;
        for (int i = 0; i < 8; ++i) {
            const std::uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

class SaveArchive {
public:
    static constexpr bool IsSaving = true;
    std::vector<std::uint8_t> buf;

    SaveArchive() {
        buf.reserve(512 * 1024);
    }

    template <typename T>
    bool Scalar(T v) {
        if constexpr (std::is_same_v<T, bool>) {
            buf.push_back(v ? 1u : 0u);
        } else {
            using U = std::make_unsigned_t<T>;
            const std::size_t old_size = buf.size();
            buf.resize(old_size + sizeof(U));
            Emulation::Handheld::WriteLe<U>(buf.data() + old_size, static_cast<U>(v));
        }
        return true;
    }

    bool FixedBytes(std::span<const std::uint8_t> b) {
        Scalar(static_cast<std::uint32_t>(b.size()));
        buf.insert(buf.end(), b.begin(), b.end());
        return true;
    }

    bool VariableBytes(std::span<const std::uint8_t> b) {
        return FixedBytes(b);
    }
};

class LoadArchive {
public:
    static constexpr bool IsSaving = false;
    std::string& error;

    LoadArchive(std::span<const std::uint8_t> data, std::string& error_out)
        : error(error_out), data_(data) {}

    void SetError(const char* msg) {
        error = msg;
    }

    bool Take(std::size_t n, std::span<const std::uint8_t>& out) {
        if (n > data_.size() - pos_) {
            error = "Invalid GBA save state: Unexpected end of save state";
            return false;
        }
        out = data_.subspan(pos_, n);
        pos_ += n;
        return true;
    }

    template <typename T>
    bool Scalar(T& out) {
        if constexpr (std::is_same_v<T, bool>) {
            std::uint8_t v = 0;
            if (!Scalar(v)) {
                return false;
            }
            out = (v != 0);
            return true;
        } else {
            using U = std::make_unsigned_t<T>;
            std::span<const std::uint8_t> s;
            if (!Take(sizeof(U), s)) {
                return false;
            }
            out = static_cast<T>(Emulation::Handheld::ReadLe<U>(s));
            return true;
        }
    }

    bool VariableBytes(std::span<const std::uint8_t>& out) {
        std::uint32_t len = 0;
        if (!Scalar(len)) {
            return false;
        }
        if (len > MaxStateBytes) {
            error = "Invalid GBA save state: Oversized save state chunk";
            return false;
        }
        return Take(len, out);
    }

    bool FixedBytes(std::span<std::uint8_t> dst) {
        std::span<const std::uint8_t> src;
        if (!VariableBytes(src)) {
            return false;
        }
        if (src.size() != dst.size()) {
            error = "Invalid GBA save state: Mismatched memory region size";
            return false;
        }
        std::copy(src.begin(), src.end(), dst.begin());
        return true;
    }

private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
};

template <typename Archive, typename FifoT>
bool VisitFifo(Archive& ar, FifoT& fifo) {
    if constexpr (Archive::IsSaving) {
        const auto latched = static_cast<std::uint8_t>(fifo.latched);
        const auto len = static_cast<std::uint8_t>((std::min<std::size_t>)(fifo.queue.size(), 32u));
        if (!ar.Scalar(latched) || !ar.Scalar(len)) {
            return false;
        }
        for (std::size_t i = 0; i < len; ++i) {
            if (!ar.Scalar(static_cast<std::uint8_t>(fifo.queue[i]))) {
                return false;
            }
        }
        return true;
    } else {
        std::uint8_t latched_u = 0;
        std::uint8_t len_u = 0;
        if (!ar.Scalar(latched_u) || !ar.Scalar(len_u)) {
            return false;
        }
        if (len_u > 32u) {
            ar.SetError("Invalid GBA save state: Corrupted APU FIFO length");
            return false;
        }
        fifo.queue.clear();
        fifo.latched = static_cast<std::int8_t>(latched_u);
        for (std::size_t i = 0; i < len_u; ++i) {
            std::uint8_t b = 0;
            if (!ar.Scalar(b)) {
                return false;
            }
            fifo.queue.push_back(static_cast<std::int8_t>(b));
        }
        return true;
    }
}

template <typename Archive, typename CpuT, typename BusT>
bool VisitState(Archive& ar, CpuT& cpu, BusT& bus) {
    for (auto& reg : cpu.regs.r) {
        if (!ar.Scalar(reg)) {
            return false;
        }
    }
    if (!ar.Scalar(cpu.regs.cpsr)) {
        return false;
    }
    for (auto& reg : cpu.regs.r_fiq) {
        if (!ar.Scalar(reg)) {
            return false;
        }
    }
    for (auto& reg : cpu.regs.r_usr_hi) {
        if (!ar.Scalar(reg)) {
            return false;
        }
    }
    if (!ar.Scalar(cpu.regs.sp_usr) || !ar.Scalar(cpu.regs.lr_usr) ||
        !ar.Scalar(cpu.regs.sp_irq) || !ar.Scalar(cpu.regs.lr_irq) ||
        !ar.Scalar(cpu.regs.sp_svc) || !ar.Scalar(cpu.regs.lr_svc) ||
        !ar.Scalar(cpu.regs.sp_abt) || !ar.Scalar(cpu.regs.lr_abt) ||
        !ar.Scalar(cpu.regs.sp_und) || !ar.Scalar(cpu.regs.lr_und) ||
        !ar.Scalar(cpu.regs.spsr_fiq) || !ar.Scalar(cpu.regs.spsr_irq) ||
        !ar.Scalar(cpu.regs.spsr_svc) || !ar.Scalar(cpu.regs.spsr_abt) ||
        !ar.Scalar(cpu.regs.spsr_und) || !ar.Scalar(cpu.regs.halted)) {
        return false;
    }

    if (!ar.Scalar(bus.ie) || !ar.Scalar(bus.if_flags) || !ar.Scalar(bus.ime) ||
        !ar.Scalar(bus.waitcnt) || !ar.Scalar(bus.postflg) || !ar.Scalar(bus.keyinput) ||
        !ar.Scalar(bus.keycnt) || !ar.Scalar(bus.halt_requested) ||
        !ar.Scalar(bus.stop_requested) || !ar.Scalar(bus.open_bus_latch) ||
        !ar.Scalar(bus.bios.latch) || !ar.Scalar(bus.bios.intr_wait_active) ||
        !ar.Scalar(bus.bios.intr_wait_mask)) {
        return false;
    }

    if constexpr (!Archive::IsSaving) {
        bus.ewram.resize(EwramSize);
        bus.iwram.resize(IwramSize);
    }
    if (!ar.FixedBytes(bus.ewram) || !ar.FixedBytes(bus.iwram)) {
        return false;
    }

    if (!ar.FixedBytes(bus.ppu.palette_ram) || !ar.FixedBytes(bus.ppu.vram) ||
        !ar.FixedBytes(bus.ppu.oam) || !ar.Scalar(bus.ppu.dispcnt) ||
        !ar.Scalar(bus.ppu.dispstat) || !ar.Scalar(bus.ppu.vcount)) {
        return false;
    }
    for (auto& v : bus.ppu.bgcnt) {
        if (!ar.Scalar(v)) {
            return false;
        }
    }
    for (auto& v : bus.ppu.bghofs) {
        if (!ar.Scalar(v)) {
            return false;
        }
    }
    for (auto& v : bus.ppu.bgvofs) {
        if (!ar.Scalar(v)) {
            return false;
        }
    }
    for (auto& aff : bus.ppu.bg_affine) {
        if (!ar.Scalar(aff.pa) || !ar.Scalar(aff.pb) || !ar.Scalar(aff.pc) ||
            !ar.Scalar(aff.pd) || !ar.Scalar(aff.ref_x) || !ar.Scalar(aff.ref_y) ||
            !ar.Scalar(aff.internal_x) || !ar.Scalar(aff.internal_y)) {
            return false;
        }
    }
    if (!ar.Scalar(bus.ppu.winh[0]) || !ar.Scalar(bus.ppu.winh[1]) ||
        !ar.Scalar(bus.ppu.winv[0]) || !ar.Scalar(bus.ppu.winv[1]) ||
        !ar.Scalar(bus.ppu.winin) || !ar.Scalar(bus.ppu.winout) ||
        !ar.Scalar(bus.ppu.mosaic) || !ar.Scalar(bus.ppu.bldcnt) ||
        !ar.Scalar(bus.ppu.bldalpha) || !ar.Scalar(bus.ppu.bldy) ||
        !ar.Scalar(bus.ppu.cycle_in_line) || !ar.Scalar(bus.ppu.in_hblank)) {
        return false;
    }
    if constexpr (!Archive::IsSaving) {
        if (bus.ppu.cycle_in_line >= HdrawCycles + HblankCycles) {
            ar.error = "Invalid GBA save state: cycle_in_line out of range";
            return false;
        }
    }
    if constexpr (!Archive::IsSaving) {
        bus.ppu.raw_frame.resize(ScreenWidth * ScreenHeight);
    }
    for (auto& px : bus.ppu.raw_frame) {
        if (!ar.Scalar(px)) {
            return false;
        }
    }
    if constexpr (!Archive::IsSaving) {
        bus.ppu.prev_raw_frame.resize(ScreenWidth * ScreenHeight);
    }
    for (auto& px : bus.ppu.prev_raw_frame) {
        if (!ar.Scalar(px)) {
            return false;
        }
    }
    if constexpr (!Archive::IsSaving) {
        bus.ppu.RefreshOutputFrame();
    }

    if (!ar.Scalar(bus.apu.soundcnt_l) || !ar.Scalar(bus.apu.soundcnt_h) ||
        !ar.Scalar(bus.apu.soundcnt_x) || !ar.Scalar(bus.apu.soundbias) ||
        !ar.Scalar(bus.apu.ch1_sweep) || !ar.Scalar(bus.apu.ch1_cnt_l) ||
        !ar.Scalar(bus.apu.ch1_cnt_h) || !ar.Scalar(bus.apu.ch2_cnt_l) ||
        !ar.Scalar(bus.apu.ch2_cnt_h) || !ar.Scalar(bus.apu.ch3_cnt_l) ||
        !ar.Scalar(bus.apu.ch3_cnt_h) || !ar.Scalar(bus.apu.ch3_cnt_x) ||
        !ar.Scalar(bus.apu.ch4_cnt_l) || !ar.Scalar(bus.apu.ch4_cnt_h) ||
        !ar.FixedBytes(bus.apu.wave_ram) || !VisitFifo(ar, bus.apu.fifo_a) ||
        !VisitFifo(ar, bus.apu.fifo_b)) {
        return false;
    }

    auto psg = [&]() {
        if constexpr (Archive::IsSaving) {
            return bus.apu.CapturePsg();
        } else {
            return Apu::PsgSnapshot{};
        }
    }();
    if (!ar.Scalar(psg.ch1_phase) || !ar.Scalar(psg.ch1_timer) ||
        !ar.Scalar(psg.ch1_enabled) || !ar.Scalar(psg.ch1_vol) ||
        !ar.Scalar(psg.ch2_phase) || !ar.Scalar(psg.ch2_timer) ||
        !ar.Scalar(psg.ch2_enabled) || !ar.Scalar(psg.ch2_vol) ||
        !ar.Scalar(psg.ch3_phase) || !ar.Scalar(psg.ch3_timer) ||
        !ar.Scalar(psg.ch3_enabled) || !ar.Scalar(psg.ch4_lfsr) ||
        !ar.Scalar(psg.ch4_timer) || !ar.Scalar(psg.ch4_enabled) ||
        !ar.Scalar(psg.ch4_vol) || !ar.Scalar(psg.sample_acc)) {
        return false;
    }
    if constexpr (!Archive::IsSaving) {
        if (psg.ch1_phase >= 8u || psg.ch2_phase >= 8u || psg.ch3_phase >= 32u ||
            psg.sample_acc >= CpuClockHz) {
            ar.error = "Invalid GBA save state: APU PSG state out of range";
            return false;
        }
        bus.apu.RestorePsg(psg);
    }

    for (auto& ch : bus.dma.channels) {
        if (!ar.Scalar(ch.sad) || !ar.Scalar(ch.dad) || !ar.Scalar(ch.count) ||
            !ar.Scalar(ch.control) || !ar.Scalar(ch.internal_sad) ||
            !ar.Scalar(ch.internal_dad) || !ar.Scalar(ch.internal_count)) {
            return false;
        }
        if constexpr (!Archive::IsSaving) {
            if (ch.internal_count > 0x10000u) {
                ar.error = "Invalid GBA save state: DMA internal_count out of range";
                return false;
            }
        }
    }

    for (auto& ch : bus.timers.channels) {
        if (!ar.Scalar(ch.counter) || !ar.Scalar(ch.reload) || !ar.Scalar(ch.control) ||
            !ar.Scalar(ch.subcycles)) {
            return false;
        }
    }

    if constexpr (Archive::IsSaving) {
        const auto cart = bus.cartridge.StateSnapshot();
        return ar.VariableBytes(cart);
    } else {
        std::span<const std::uint8_t> cart_bytes;
        return ar.VariableBytes(cart_bytes) && bus.cartridge.RestoreSnapshot(cart_bytes, ar.error);
    }
}

} // namespace

bool SaveState(const Cpu& cpu, const Bus& bus, std::vector<std::uint8_t>& out,
               std::string& error) {
    SaveArchive w;
    if (!VisitState(w, cpu, bus)) {
        return false;
    }

    const std::uint32_t crc = Crc32(w.buf);
    const auto payload_len = static_cast<std::uint32_t>(w.buf.size());

    out.clear();
    out.resize(20u);
    std::copy(Magic.begin(), Magic.end(), out.begin());
    Emulation::Handheld::WriteLe32(out.data() + 8u, Version);
    Emulation::Handheld::WriteLe32(out.data() + 12u, payload_len);
    Emulation::Handheld::WriteLe32(out.data() + 16u, crc);
    out.insert(out.end(), w.buf.begin(), w.buf.end());
    error.clear();
    return true;
}

bool LoadState(std::span<const std::uint8_t> data, Cpu& cpu, Bus& bus, std::string& error) {
    if (data.size() < 20u || data.size() > MaxStateBytes) {
        error = "Invalid GBA save state: Invalid save state size";
        return false;
    }
    if (!std::equal(Magic.begin(), Magic.end(), data.begin())) {
        error = "Invalid GBA save state: Unrecognized save state header";
        return false;
    }
    const std::uint32_t version = Emulation::Handheld::ReadLe32(data, 8u);
    if (version != Version) {
        error = "Invalid GBA save state: Unsupported version " + std::to_string(version);
        return false;
    }
    const std::size_t payload_len = Emulation::Handheld::ReadLe32(data, 12u);
    const std::uint32_t expected_crc = Emulation::Handheld::ReadLe32(data, 16u);
    if (data.size() != 20u + payload_len) {
        error = "Invalid GBA save state: Save state length mismatch";
        return false;
    }
    const auto payload = data.subspan(20);
    if (Crc32(payload) != expected_crc) {
        error = "Invalid GBA save state: Save state checksum mismatch";
        return false;
    }

    LoadArchive r(payload, error);
    Cpu next_cpu = cpu;
    Bus next_bus = bus;
    if (!VisitState(r, next_cpu, next_bus)) {
        return false;
    }

    cpu = std::move(next_cpu);
    bus = std::move(next_bus);
    error.clear();
    return true;
}

} // namespace Emulation::Gba
