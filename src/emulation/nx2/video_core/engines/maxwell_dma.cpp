// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include "common/algorithm.h"
#include "common/assert.h"
#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/engines/maxwell_dma.h"
#include "video_core/guest_memory.h"
#include "video_core/memory_manager.h"
#include "video_core/renderer_base.h"
#include "video_core/textures/decoders.h"

namespace Tegra::Engines {

using namespace Texture;

MaxwellDMA::MaxwellDMA(MemoryManager& memory_manager_)
    : memory_manager{memory_manager_}
{
    execution_mask.reset();
    execution_mask[offsetof(Regs, launch_dma) / sizeof(u32)] = true;
}

MaxwellDMA::~MaxwellDMA() = default;

void MaxwellDMA::BindRasterizer(VideoCore::RasterizerInterface* rasterizer_) {
    rasterizer = rasterizer_;
}

void MaxwellDMA::ConsumeSinkImpl(Core::System& system) {
    for (auto [method, value] : method_sink) {
        if (method >= NUM_REGS) {
            LOG_DEBUG(HW_GPU, "Ignoring MaxwellDMA method {:#x} past the register file", method);
            continue;
        }
        regs.reg_array[method] = value;
    }
    method_sink.clear();
}

void MaxwellDMA::CallMethod(Core::System& system, u32 method, u32 method_argument, bool is_last_call) {
    if (method >= NUM_REGS) {
        // Ampere copy (Switch 2) can use methods past this register file; don't write past it.
        LOG_DEBUG(HW_GPU, "Ignoring MaxwellDMA method {:#x} past the register file", method);
        return;
    }

    regs.reg_array[method] = method_argument;

    if (method == offsetof(Regs, launch_dma) / sizeof(u32)) {
        Launch();
    }
}

void MaxwellDMA::CallMultiMethod(Core::System& system, u32 method, const u32* base_start, u32 amount, u32 methods_pending) {
    for (u32 i = 0; i < amount; ++i) {
        CallMethod(system, method, base_start[i], methods_pending - i <= 1);
    }
}

void MaxwellDMA::Launch() {
    LOG_TRACE(Render_OpenGL, "DMA copy {:#x} -> {:#x}", static_cast<GPUVAddr>(regs.offset_in), GPUVAddr(regs.offset_out));
    // EDEN_NX2_TRACE_DST=<hex>: also log copies writing within 32 MiB above that GPU address.
    static const u64 trace_destination = [] {
        const char* value = std::getenv("EDEN_NX2_TRACE_DST");
        return value != nullptr ? std::strtoull(value, nullptr, 16) : 0ULL;
    }();
    if (trace_destination != 0 && GPUVAddr(regs.offset_out) >= trace_destination &&
        GPUVAddr(regs.offset_out) < trace_destination + (32ULL << 20)) {
        static u32 traced_destination{};
        if (traced_destination++ < 40) {
            LOG_INFO(HW_GPU,
                     "nx2 DMA to traced dst: {:#x} -> {:#x} lines={} length={} pitch in={:#x} "
                     "out={:#x} launch={:#x} src_layout={} dst_layout={}",
                     static_cast<GPUVAddr>(regs.offset_in), GPUVAddr(regs.offset_out),
                     regs.line_count, regs.line_length_in, regs.pitch_in, regs.pitch_out,
                     regs.reg_array[0xc0], regs.launch_dma.src_memory_layout.Value() == LaunchDMA::MemoryLayout::PITCH ? "pitch" : "block",
                     regs.launch_dma.dst_memory_layout.Value() == LaunchDMA::MemoryLayout::PITCH ? "pitch" : "block");
        }
    }
    if (static const bool trace = std::getenv("EDEN_NX2_RT_TRACE") != nullptr; trace) {
        static u32 traced{};
        if (traced++ < 64) {
            LOG_INFO(HW_GPU, "nx2 DMA {:#x} -> {:#x} lines={} length={} launch={:#x}",
                     static_cast<GPUVAddr>(regs.offset_in), GPUVAddr(regs.offset_out),
                     regs.line_count, regs.line_length_in, regs.reg_array[0xc0]);
        }
    }

    // TODO(Subv): Perform more research and implement all features of this engine.
    const LaunchDMA& launch = regs.launch_dma;
    ASSERT(launch.interrupt_type == LaunchDMA::InterruptType::NONE);

    if (launch.multi_line_enable) {
        const bool is_src_pitch = launch.src_memory_layout == LaunchDMA::MemoryLayout::PITCH;
        const bool is_dst_pitch = launch.dst_memory_layout == LaunchDMA::MemoryLayout::PITCH;
        memory_manager.FlushCaching();
        if (!is_src_pitch && !is_dst_pitch) {
            // If both the source and the destination are in block layout, assert.
            CopyBlockLinearToBlockLinear();
            ReleaseSemaphore();
            return;
        }

        if (is_src_pitch && is_dst_pitch) {
            if (regs.line_count == 1 ||
                (regs.pitch_in >= 0 && regs.pitch_out >= 0 &&
                 static_cast<u32>(regs.pitch_in) == regs.line_length_in &&
                 static_cast<u32>(regs.pitch_out) == regs.line_length_in)) {
                memory_manager.CopyBlock(
                    regs.offset_out, regs.offset_in,
                    static_cast<size_t>(regs.line_count) * regs.line_length_in);
            } else {
                for (u32 line = 0; line < regs.line_count; ++line) {
                    const GPUVAddr source_line =
                        regs.offset_in + static_cast<size_t>(line) * regs.pitch_in;
                    const GPUVAddr dest_line =
                        regs.offset_out + static_cast<size_t>(line) * regs.pitch_out;
                    memory_manager.CopyBlock(dest_line, source_line, regs.line_length_in);
                }
            }
        } else {
            if (!is_src_pitch && is_dst_pitch) {
                CopyBlockLinearToPitch();
            } else {
                CopyPitchToBlockLinear();
            }
        }
    } else {
        // TODO: allow multisized components.
        auto& accelerate = rasterizer->AccessAccelerateDMA();
        const bool is_const_a_dst = regs.remap_const.dst_x == RemapConst::Swizzle::CONST_A;
        if (regs.launch_dma.remap_enable != 0 && is_const_a_dst) {
            const u32 component_size = regs.remap_const.component_size_minus_one + 1;
            ASSERT(component_size == 1 || component_size == 2 || component_size == 4);
            if (component_size == 4) {
                accelerate.BufferClear(regs.offset_out, regs.line_length_in, regs.remap_const.remap_consta_value);
            }
            read_buffer.resize_destructive(regs.line_length_in * sizeof(u32));
            std::ranges::fill(std::span<u32>(reinterpret_cast<u32*>(read_buffer.data()), regs.line_length_in), regs.remap_const.remap_consta_value);
            memory_manager.WriteBlockUnsafe(regs.offset_out, reinterpret_cast<u8*>(read_buffer.data()), static_cast<size_t>(regs.line_length_in) * component_size);
        } else {
            memory_manager.FlushCaching();
            const auto convert_linear_2_blocklinear_addr = [](u64 address) {
                return (address & ~0x1f0ULL) | ((address & 0x40) >> 2) | ((address & 0x10) << 1) |
                       ((address & 0x180) >> 1) | ((address & 0x20) << 3);
            };
            const auto src_kind = memory_manager.GetPageKind(regs.offset_in);
            const auto dst_kind = memory_manager.GetPageKind(regs.offset_out);
            const bool is_src_pitch = IsPitchKind(src_kind);
            const bool is_dst_pitch = IsPitchKind(dst_kind);
            if (!is_src_pitch && is_dst_pitch) {
                UNIMPLEMENTED_IF(regs.line_length_in % 16 != 0);
                UNIMPLEMENTED_IF(regs.offset_in % 16 != 0);
                UNIMPLEMENTED_IF(regs.offset_out % 16 != 0);
                read_buffer.resize_destructive(16);
                for (u32 offset = 0; offset < regs.line_length_in; offset += 16) {
                    Tegra::Memory::GpuGuestMemoryScoped<
                        u8, Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
                        tmp_write_buffer(memory_manager,
                                         convert_linear_2_blocklinear_addr(regs.offset_in + offset),
                                         16, &read_buffer);
                    tmp_write_buffer.SetAddressAndSize(regs.offset_out + offset, 16);
                }
            } else if (is_src_pitch && !is_dst_pitch) {
                UNIMPLEMENTED_IF(regs.line_length_in % 16 != 0);
                UNIMPLEMENTED_IF(regs.offset_in % 16 != 0);
                UNIMPLEMENTED_IF(regs.offset_out % 16 != 0);
                read_buffer.resize_destructive(16);
                for (u32 offset = 0; offset < regs.line_length_in; offset += 16) {
                    Tegra::Memory::GpuGuestMemoryScoped<
                        u8, Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
                        tmp_write_buffer(memory_manager, regs.offset_in + offset, 16, &read_buffer);
                    tmp_write_buffer.SetAddressAndSize(
                        convert_linear_2_blocklinear_addr(regs.offset_out + offset), 16);
                }
            } else {
                if (!accelerate.BufferCopy(regs.offset_in, regs.offset_out, regs.line_length_in)) {
                    Tegra::Memory::GpuGuestMemoryScoped<
                        u8, Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
                        tmp_write_buffer(memory_manager, regs.offset_in, regs.line_length_in,
                                         &read_buffer);
                    tmp_write_buffer.SetAddressAndSize(regs.offset_out, regs.line_length_in);
                }
            }
        }
    }

    ReleaseSemaphore();
}

void MaxwellDMA::CopyBlockLinearToPitch() {
   

    u32 bytes_per_pixel = 1;
    DMA::ImageOperand src_operand;
    src_operand.bytes_per_pixel = bytes_per_pixel;
    src_operand.params = regs.src_params;
    src_operand.address = regs.offset_in;

    DMA::BufferOperand dst_operand;
    dst_operand.pitch = static_cast<u32>(std::abs(regs.pitch_out));
    dst_operand.width = regs.line_length_in;
    dst_operand.height = regs.line_count;
    dst_operand.address = regs.offset_out;
    DMA::ImageCopy copy_info{};
    copy_info.length_x = regs.line_length_in;
    copy_info.length_y = regs.line_count;
    auto& accelerate = rasterizer->AccessAccelerateDMA();
    if (accelerate.ImageToBuffer(copy_info, src_operand, dst_operand)) {
        return;
    }

    UNIMPLEMENTED_IF(regs.src_params.block_size.width != 0);
    UNIMPLEMENTED_IF(regs.src_params.block_size.depth != 0);
    UNIMPLEMENTED_IF(regs.src_params.block_size.depth == 0 && regs.src_params.depth != 1);

    // Deswizzle the input and copy it over.
    const DMA::Parameters& src_params = regs.src_params;

    const bool is_remapping = regs.launch_dma.remap_enable != 0;

    const u32 num_remap_components = regs.remap_const.num_dst_components_minus_one + 1;
    const u32 remap_components_size = regs.remap_const.component_size_minus_one + 1;

    const u32 base_bpp = !is_remapping ? 1U : num_remap_components * remap_components_size;

    u32 width = src_params.width;
    u32 x_elements = regs.line_length_in;
    u32 x_offset = src_params.origin.x;
    u32 bpp_shift = 0U;
    if (!is_remapping) {
        bpp_shift = Common::FoldRight(
            4U, [](u32 x, u32 y) { return (std::min)(x, static_cast<u32>(std::countr_zero(y))); },
            width, x_elements, x_offset, static_cast<u32>(regs.offset_in));
        width >>= bpp_shift;
        x_elements >>= bpp_shift;
        x_offset >>= bpp_shift;
    }

    bytes_per_pixel = base_bpp << bpp_shift;
    const u32 height = src_params.height;
    const u32 depth = src_params.depth;
    const u32 block_height = src_params.block_size.height;
    const u32 block_depth = src_params.block_size.depth;
    const size_t src_size =
        CalculateSize(true, bytes_per_pixel, width, height, depth, block_height, block_depth);

    const u64 dst_size_u64 = static_cast<u64>(dst_operand.pitch) * regs.line_count;
    if (regs.pitch_out <= 0 || regs.line_count == 0 || src_size == 0 || dst_size_u64 == 0 ||
        dst_size_u64 > (std::numeric_limits<size_t>::max)()) {
        return;
    }
    const size_t dst_size = static_cast<size_t>(dst_size_u64);

    Tegra::Memory::GpuGuestMemory<u8, Tegra::Memory::GuestMemoryFlags::SafeRead> tmp_read_buffer(
        memory_manager, src_operand.address, src_size, &read_buffer);
    Tegra::Memory::GpuGuestMemoryScoped<u8, Tegra::Memory::GuestMemoryFlags::UnsafeReadCachedWrite>
        tmp_write_buffer(memory_manager, dst_operand.address, dst_size, &write_buffer);

    UnswizzleSubrect(tmp_write_buffer, tmp_read_buffer, bytes_per_pixel, width, height, depth,
                     x_offset, src_params.origin.y, x_elements, regs.line_count, block_height,
                     block_depth, dst_operand.pitch, memory_manager.UsesNativeTiling());
}

void MaxwellDMA::CopyPitchToBlockLinear() {
    UNIMPLEMENTED_IF_MSG(regs.dst_params.block_size.width != 0, "Block width is not one");
    UNIMPLEMENTED_IF(regs.dst_params.layer != 0);
    if (regs.pitch_in <= 0 || regs.line_count == 0) {
        return;
    }

    const bool is_remapping = regs.launch_dma.remap_enable != 0;
    const u32 num_remap_components = regs.remap_const.num_dst_components_minus_one + 1;
    const u32 remap_components_size = regs.remap_const.component_size_minus_one + 1;

    u32 bytes_per_pixel = 1;
    DMA::ImageOperand dst_operand;
    dst_operand.bytes_per_pixel = bytes_per_pixel;
    dst_operand.params = regs.dst_params;
    dst_operand.address = regs.offset_out;
    DMA::BufferOperand src_operand;
    src_operand.pitch = static_cast<u32>(regs.pitch_in);
    src_operand.width = regs.line_length_in;
    src_operand.height = regs.line_count;
    src_operand.address = regs.offset_in;
    DMA::ImageCopy copy_info{};
    copy_info.length_x = regs.line_length_in;
    copy_info.length_y = regs.line_count;
    auto& accelerate = rasterizer->AccessAccelerateDMA();
    if (accelerate.BufferToImage(copy_info, src_operand, dst_operand)) {
        return;
    }

    const auto& dst_params = regs.dst_params;

    const u32 base_bpp = !is_remapping ? 1U : num_remap_components * remap_components_size;

    u32 width = dst_params.width;
    u32 x_elements = regs.line_length_in;
    u32 x_offset = dst_params.origin.x;
    u32 bpp_shift = 0U;
    if (!is_remapping) {
        bpp_shift = Common::FoldRight(
            4U, [](u32 x, u32 y) { return (std::min)(x, static_cast<u32>(std::countr_zero(y))); },
            width, x_elements, x_offset, static_cast<u32>(regs.offset_out));
        width >>= bpp_shift;
        x_elements >>= bpp_shift;
        x_offset >>= bpp_shift;
    }

    bytes_per_pixel = base_bpp << bpp_shift;
    const u32 height = dst_params.height;
    const u32 depth = dst_params.depth;
    const u32 block_height = dst_params.block_size.height;
    const u32 block_depth = dst_params.block_size.depth;
    const size_t dst_size =
        CalculateSize(true, bytes_per_pixel, width, height, depth, block_height, block_depth);
    const u64 src_size_u64 = static_cast<u64>(static_cast<u32>(regs.pitch_in)) * regs.line_count;
    if (dst_size == 0 || src_size_u64 == 0 ||
        src_size_u64 > (std::numeric_limits<size_t>::max)()) {
        return;
    }
    const size_t src_size = static_cast<size_t>(src_size_u64);

    GPUVAddr src_addr = regs.offset_in;
    GPUVAddr dst_addr = regs.offset_out;
    Tegra::Memory::GpuGuestMemory<u8, Tegra::Memory::GuestMemoryFlags::SafeRead> tmp_read_buffer(
        memory_manager, src_addr, src_size, &read_buffer);
    Tegra::Memory::GpuGuestMemoryScoped<u8, Tegra::Memory::GuestMemoryFlags::UnsafeReadCachedWrite>
        tmp_write_buffer(memory_manager, dst_addr, dst_size, &write_buffer);

    //  If the input is linear and the output is tiled, swizzle the input and copy it over.
    SwizzleSubrect(tmp_write_buffer, tmp_read_buffer, bytes_per_pixel, width, height, depth,
                   x_offset, dst_params.origin.y, x_elements, regs.line_count, block_height,
                   block_depth, static_cast<u32>(regs.pitch_in), memory_manager.UsesNativeTiling());
}

namespace {
// Cap per-DMA scratch allocations so malformed guest registers cannot trigger multi-GiB host OOM.
constexpr u64 MaxIntermediateBufferSize = 512ULL * 1024 * 1024;

struct TiledRemapSurface {
    u32 width_bytes;
    u32 x_bytes;
    u32 pitch;
    size_t size;
    size_t layer_offset;
};

std::optional<TiledRemapSurface> GetRemapSurface(const DMA::Parameters& p, u32 bytes_per_pixel,
                                                 u32 columns, u32 rows) {
    if (p.block_size.width != 0 || p.layer >= p.depth || p.origin.x >= p.width ||
        p.origin.y >= p.height || columns > p.width - p.origin.x || rows > p.height - p.origin.y ||
        bytes_per_pixel == 0 ||
        p.width > (std::numeric_limits<u32>::max)() / bytes_per_pixel) {
        return std::nullopt;
    }
    const u32 width = p.width * bytes_per_pixel;
    const size_t size = CalculateSize(true, 1, width, p.height, p.depth, p.block_size.height,
                                      p.block_size.depth);
    if (size == 0) {
        return std::nullopt;
    }
    const size_t group_size = CalculateSize(true, 1, width, p.height, 1, p.block_size.height,
                                            p.block_size.depth);
    const u32 layers_per_block = 1U << p.block_size.depth;
    const size_t layer_offset = (p.layer / layers_per_block) * group_size +
                                (size_t{p.layer % layers_per_block} << (9 + p.block_size.height));
    if (layer_offset >= size) {
        return std::nullopt;
    }
    return TiledRemapSurface{width, p.origin.x * bytes_per_pixel, columns * bytes_per_pixel, size,
                             layer_offset};
}
} // namespace

void MaxwellDMA::CopyBlockLinearToBlockLinear() {
    UNIMPLEMENTED_IF(regs.src_params.block_size.width != 0);

    const bool is_remapping = regs.launch_dma.remap_enable != 0;
    const bool native_tiling = memory_manager.UsesNativeTiling();
    const u64 max_scratch_size = (std::min)(
        MaxIntermediateBufferSize, static_cast<u64>((std::numeric_limits<size_t>::max)()));

    // Deswizzle the input and copy it over.
    const DMA::Parameters& src = regs.src_params;
    const DMA::Parameters& dst = regs.dst_params;

    if (is_remapping) {
        if (regs.line_count == 0 || regs.line_length_in == 0) {
            return;
        }
        const auto& remap = regs.remap_const;
        const u32 src_components = remap.num_src_components_minus_one + 1;
        const u32 dst_components = remap.num_dst_components_minus_one + 1;
        const u32 bytes = remap.component_size_minus_one + 1;
        const auto in =
            GetRemapSurface(src, bytes * src_components, regs.line_length_in, regs.line_count);
        const auto out =
            GetRemapSurface(dst, bytes * dst_components, regs.line_length_in, regs.line_count);
        if (!in || !out) {
            LOG_WARNING(HW_GPU, "Invalid block-linear DMA remap surface or rectangle");
            return;
        }
        std::array<RemapConst::Swizzle, 4> selectors{};
        bool preserve_dst = false;
        for (u32 c = 0; c < dst_components; ++c) {
            const auto select = selectors[c] = remap.GetComponent(c);
            if ((select <= RemapConst::Swizzle::SRC_W &&
                 static_cast<u32>(select) >= src_components) ||
                select > RemapConst::Swizzle::NO_WRITE) {
                LOG_WARNING(HW_GPU, "Invalid block-linear DMA remap source selector {}",
                            static_cast<u32>(select));
                return;
            }
            preserve_dst |= select == RemapConst::Swizzle::NO_WRITE;
        }
        const u64 src_linear_size = u64{in->pitch} * regs.line_count;
        const u64 dst_linear_size = u64{out->pitch} * regs.line_count;
        if (src_linear_size > max_scratch_size ||
            dst_linear_size > max_scratch_size - src_linear_size) {
            LOG_WARNING(HW_GPU, "Block-linear DMA remap exceeds the host scratch buffer size");
            return;
        }
        intermediate_buffer.resize_destructive(
            static_cast<size_t>(src_linear_size + dst_linear_size));
        auto scratch = std::span<u8>{intermediate_buffer};
        auto src_pixels = scratch.first(static_cast<size_t>(src_linear_size));
        auto dst_pixels = scratch.subspan(src_pixels.size());
        Tegra::Memory::GpuGuestMemory<u8, Tegra::Memory::GuestMemoryFlags::SafeRead> input(
            memory_manager, regs.offset_in, in->size, &read_buffer);
        Tegra::Memory::GpuGuestMemoryScoped<u8,
                                            Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
            output(memory_manager, regs.offset_out, out->size, &write_buffer);
        const auto tiled_src = std::span<const u8>{input}.subspan(in->layer_offset);
        const auto tiled_dst = std::span<u8>{output}.subspan(out->layer_offset);
        // Byte-wide tiling handles three-component formats and components crossing GOB boundaries.
        UnswizzleSubrect(src_pixels, tiled_src, 1, in->width_bytes, src.height, 1, in->x_bytes,
                         src.origin.y, in->pitch, regs.line_count, src.block_size.height,
                         src.block_size.depth, in->pitch, native_tiling);
        if (preserve_dst) {
            UnswizzleSubrect(dst_pixels, tiled_dst, 1, out->width_bytes, dst.height, 1,
                             out->x_bytes, dst.origin.y, out->pitch, regs.line_count,
                             dst.block_size.height, dst.block_size.depth, out->pitch,
                             native_tiling);
        }
        for (size_t s = 0, d = 0; s < src_pixels.size();
             s += bytes * src_components, d += bytes * dst_components) {
            for (u32 c = 0; c < dst_components; ++c) {
                const auto select = selectors[c];
                auto* dest = dst_pixels.data() + d + c * bytes;
                if (select <= RemapConst::Swizzle::SRC_W) {
                    std::memcpy(dest, src_pixels.data() + s + static_cast<u32>(select) * bytes,
                                bytes);
                } else if (select != RemapConst::Swizzle::NO_WRITE) {
                    const u32 value = select == RemapConst::Swizzle::CONST_A
                                          ? remap.remap_consta_value
                                          : remap.remap_constb_value;
                    for (u32 b = 0; b < bytes; ++b) {
                        dest[b] = static_cast<u8>(value >> (8 * b));
                    }
                }
            }
        }
        SwizzleSubrect(tiled_dst, dst_pixels, 1, out->width_bytes, dst.height, 1, out->x_bytes,
                       dst.origin.y, out->pitch, regs.line_count, dst.block_size.height,
                       dst.block_size.depth, out->pitch, native_tiling);
        return;
    }

    u32 src_width = src.width;
    u32 dst_width = dst.width;
    u32 x_elements = regs.line_length_in;
    u32 src_x_offset = src.origin.x;
    u32 dst_x_offset = dst.origin.x;
    const u32 bpp_shift = Common::FoldRight(
        4U, [](u32 x, u32 y) { return (std::min)(x, static_cast<u32>(std::countr_zero(y))); },
        src_width, dst_width, x_elements, src_x_offset, dst_x_offset,
        static_cast<u32>(regs.offset_in), static_cast<u32>(regs.offset_out));
    src_width >>= bpp_shift;
    dst_width >>= bpp_shift;
    x_elements >>= bpp_shift;
    src_x_offset >>= bpp_shift;
    dst_x_offset >>= bpp_shift;

    if (regs.line_count == 0 || x_elements == 0 || src_x_offset >= src_width ||
        src.origin.y >= src.height || dst_x_offset >= dst_width || dst.origin.y >= dst.height) {
        return;
    }
    const u32 bytes_per_pixel = 1U << bpp_shift;
    const size_t src_size = CalculateSize(true, bytes_per_pixel, src_width, src.height, src.depth,
                                          src.block_size.height, src.block_size.depth);
    const size_t dst_size = CalculateSize(true, bytes_per_pixel, dst_width, dst.height, dst.depth,
                                          dst.block_size.height, dst.block_size.depth);

    const u64 pitch_u64 = static_cast<u64>(x_elements) * bytes_per_pixel;
    if (src_size == 0 || dst_size == 0 || pitch_u64 == 0 ||
        pitch_u64 > (std::numeric_limits<u32>::max)()) {
        return;
    }
    const u32 pitch = static_cast<u32>(pitch_u64);
    const u64 mid_buffer_size_u64 = pitch_u64 * regs.line_count;
    if (mid_buffer_size_u64 == 0 || mid_buffer_size_u64 > max_scratch_size) {
        LOG_WARNING(HW_GPU, "Block-linear DMA copy exceeds the host scratch buffer size");
        return;
    }
    const size_t mid_buffer_size = static_cast<size_t>(mid_buffer_size_u64);

    intermediate_buffer.resize_destructive(mid_buffer_size);

    Tegra::Memory::GpuGuestMemory<u8, Tegra::Memory::GuestMemoryFlags::SafeRead> tmp_read_buffer(
        memory_manager, regs.offset_in, src_size, &read_buffer);
    Tegra::Memory::GpuGuestMemoryScoped<u8, Tegra::Memory::GuestMemoryFlags::SafeReadCachedWrite>
        tmp_write_buffer(memory_manager, regs.offset_out, dst_size, &write_buffer);

    UnswizzleSubrect(intermediate_buffer, tmp_read_buffer, bytes_per_pixel, src_width, src.height,
                     src.depth, src_x_offset, src.origin.y, x_elements, regs.line_count,
                     src.block_size.height, src.block_size.depth, pitch, native_tiling);

    SwizzleSubrect(tmp_write_buffer, intermediate_buffer, bytes_per_pixel, dst_width, dst.height,
                   dst.depth, dst_x_offset, dst.origin.y, x_elements, regs.line_count,
                   dst.block_size.height, dst.block_size.depth, pitch, native_tiling);
}

void MaxwellDMA::ReleaseSemaphore() {
    const auto type = regs.launch_dma.semaphore_type;
    const GPUVAddr address = regs.semaphore.address;
    const u32 payload = regs.semaphore.payload;
    VideoCommon::QueryPropertiesFlags flags{VideoCommon::QueryPropertiesFlags::IsAFence};
    switch (type) {
    case LaunchDMA::SemaphoreType::NONE:
        break;
    case LaunchDMA::SemaphoreType::RELEASE_ONE_WORD_SEMAPHORE: {
        rasterizer->Query(address, VideoCommon::QueryType::Payload, flags, payload, 0);
        break;
    }
    case LaunchDMA::SemaphoreType::RELEASE_FOUR_WORD_SEMAPHORE: {
        rasterizer->Query(address, VideoCommon::QueryType::Payload,
                          flags | VideoCommon::QueryPropertiesFlags::HasTimeout, payload, 0);
        break;
    }
    default:
        ASSERT_MSG(false, "Unknown semaphore type: {}", static_cast<u32>(type.Value()));
        break;
    }
}

} // namespace Tegra::Engines
