// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "emulation/ctr/memory.h"
#include "emulation/ctr/types.h"

namespace Emulation::Ctr {

// Citra-guided PICA200/LCD framebuffer formats (GPU::Regs::PixelFormat).
enum class PixelFormat : std::uint32_t {
    RGBA8 = 0,
    RGB8 = 1,
    RGB565 = 2,
    RGB5A1 = 3,
    RGBA4 = 4,
};

[[nodiscard]] constexpr PixelFormat SanitizePixelFormat(std::uint32_t raw) noexcept {
    switch (raw & 0x7u) {
    case 0u:
        return PixelFormat::RGBA8;
    case 1u:
        return PixelFormat::RGB8;
    case 2u:
        return PixelFormat::RGB565;
    case 3u:
        return PixelFormat::RGB5A1;
    case 4u:
        return PixelFormat::RGBA4;
    default:
        return PixelFormat::RGB8;
    }
}

struct FramebufferConfig {
    std::uint32_t active_fb = 0;
    std::uint32_t address_left1 = 0;
    std::uint32_t address_left2 = 0;
    std::uint32_t address_right1 = 0;
    std::uint32_t address_right2 = 0;
    std::uint32_t stride = 0;
    PixelFormat format = PixelFormat::RGB8;
    bool shown = true;
};

// Citra-guided GSP GPU command IDs (Service::GSP::CommandId).
enum class GspCommandId : std::uint32_t {
    RequestDma = 0x00,
    SubmitCmdList = 0x01,
    MemoryFill = 0x02,
    DisplayTransfer = 0x03,
    TextureCopy = 0x04,
    CacheFlush = 0x05,
};

// Citra-guided GSP Interrupt IDs (Service::GSP::InterruptId).
enum class GspInterruptId : std::uint8_t {
    PSC0 = 0,
    PSC1 = 1,
    PDC0 = 2, // Top screen VBlank
    PDC1 = 3, // Bottom screen VBlank
    PPF = 4,  // DisplayTransfer complete
    P3D = 5,  // PICA200 command list complete
    DMA = 6,  // GSP DMA complete
};

// Citra-guided PICA200 register state, GSP command processor, and dual-screen RGBA8888 renderer.
class VideoCore {
public:
    VideoCore();

    void Reset();

    // Hardware register access (GSP WriteHWRegs / ReadHWRegs; offset relative to 0x1EB00000).
    void WriteHwReg(std::uint32_t offset, std::uint32_t value, std::uint32_t mask = 0xFFFF'FFFFu);
    [[nodiscard]] std::uint32_t ReadHwReg(std::uint32_t offset) const;

    // Updates Top (screen_id=0) or Bottom (screen_id=1) framebuffer config via gsp::Gpu SetBufferSwap.
    void SetBufferSwap(std::uint32_t screen_id, const FramebufferConfig& config);
    void SetLcdForceBlack(bool force_black) {
        force_black_ = force_black;
    }

    // Executes a single 32-byte GSP GPU command packet (8 x uint32_t) against guest memory.
    // Returns the interrupt ID that should be signaled upon completion (if any).
    std::uint8_t ProcessGspCommand(MemorySystem& memory, std::span<const std::uint32_t, 8> cmd);

    // Presents Top (400x240), Bottom (320x240), and Combined (400x480) RGBA8888 (0xFFBBGGRR) frames.
    void RenderFrame(const MemorySystem& memory);

    [[nodiscard]] std::span<const std::uint32_t> TopScreen() const {
        return top_screen_;
    }
    [[nodiscard]] std::span<const std::uint32_t> BottomScreen() const {
        return bottom_screen_;
    }
    [[nodiscard]] std::span<const std::uint32_t> CombinedVideo() const {
        return combined_video_;
    }
    [[nodiscard]] const FramebufferConfig& GetFramebufferConfig(std::uint32_t screen_id) const {
        return fb_configs_[screen_id & 1u];
    }
    [[nodiscard]] std::uint32_t ReadPicaReg(std::uint32_t reg_id) const {
        return reg_id < pica_regs_.size() ? pica_regs_[reg_id] : 0u;
    }

private:
    void ExecutePicaCommandList(const MemorySystem& memory, std::uint32_t paddr, std::uint32_t size);
    void ExecuteMemoryFill(MemorySystem& memory, std::uint32_t start_paddr, std::uint32_t end_paddr,
                           std::uint32_t value, std::uint32_t control);
    void ExecuteDisplayTransfer(MemorySystem& memory, std::uint32_t in_paddr,
                                std::uint32_t out_paddr, std::uint32_t in_dim,
                                std::uint32_t out_dim, std::uint32_t flags);
    void RenderScreen(const MemorySystem& memory, const FramebufferConfig& cfg,
                      std::size_t width, std::size_t height, std::vector<std::uint32_t>& out);

    std::array<FramebufferConfig, 2> fb_configs_{};
    std::array<std::uint32_t, 0x400> pica_regs_{};
    bool force_black_ = false;

    std::vector<std::uint32_t> top_screen_;
    std::vector<std::uint32_t> bottom_screen_;
    std::vector<std::uint32_t> combined_video_;
};

} // namespace Emulation::Ctr
