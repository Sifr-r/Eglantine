// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "common/assert.h"
#include "common/cityhash.h"
#include "common/common_types.h"
#include "common/div_ceil.h"
#include "common/fs/fs.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include <ranges>
#include "shader_recompiler/environment.h"
#include "shader_recompiler/exception.h"
#include "video_core/engines/kepler_compute.h"
#include "video_core/memory_manager.h"
#include "video_core/shader_environment.h"
#include "video_core/texture_cache/format_lookup_table.h"
#include "video_core/textures/texture.h"

namespace VideoCommon {

constexpr std::array<char, 8> MAGIC_NUMBER{'y', 'u', 'z', 'u', 'c', 'a', 'c', 'h'};

constexpr size_t INST_SIZE = sizeof(u64);

using Maxwell = Tegra::Engines::Maxwell3D::Regs;

static u64 MakeCbufKey(u32 index, u32 offset) {
    return (static_cast<u64>(index) << 32) | offset;
}

// Pointer-table entries share the classification map with plain constant buffer pointers.
static u64 MakeIndirectCbufKey(u32 index, u32 offset, u32 indirect) {
    return (u64{1} << 63) | (static_cast<u64>(indirect & 0x3fffff) << 40) |
           MakeCbufKey(index, offset);
}

// Constant buffer slots that held a null pointer when the program was translated and were
// therefore not bound as storage buffers. A later non-null value makes the translation stale.
static std::vector<std::pair<u32, u32>> NullStoragePointerSlots(
    const ::Common::unordered_map<u64, u32>& cbuf_values,
    const ::Common::unordered_map<u64, u8>& storage_pointer_types) {
    std::vector<std::pair<u32, u32>> slots;
    for (const auto& [key, type] : storage_pointer_types) {
        if (type != 0 || (key >> 63) != 0) {
            continue;
        }
        const auto low = cbuf_values.find(key);
        const auto high = cbuf_values.find(key + 4);
        if (low != cbuf_values.end() && high != cbuf_values.end() && low->second == 0 &&
            high->second == 0) {
            slots.emplace_back(static_cast<u32>(key >> 32), static_cast<u32>(key));
        }
    }
    return slots;
}

static std::vector<u64> MappedStoragePointerKeys(
    const ::Common::unordered_map<u64, u8>& storage_pointer_types) {
    std::vector<u64> keys;
    for (const auto& [key, type] : storage_pointer_types) {
        if (type != 0) {
            keys.push_back(key);
        }
    }
    std::ranges::sort(keys);
    return keys;
}

static Shader::TextureType ConvertTextureType(const Tegra::Texture::TICEntry& entry) {
    switch (entry.texture_type) {
    case Tegra::Texture::TextureType::Texture1D:
        return Shader::TextureType::Color1D;
    case Tegra::Texture::TextureType::Texture2D:
    case Tegra::Texture::TextureType::Texture2DNoMipmap:
        return entry.normalized_coords ? Shader::TextureType::Color2D
                                       : Shader::TextureType::Color2DRect;
    case Tegra::Texture::TextureType::Texture3D:
        return Shader::TextureType::Color3D;
    case Tegra::Texture::TextureType::TextureCubemap:
        return Shader::TextureType::ColorCube;
    case Tegra::Texture::TextureType::Texture1DArray:
        return Shader::TextureType::ColorArray1D;
    case Tegra::Texture::TextureType::Texture2DArray:
        return Shader::TextureType::ColorArray2D;
    case Tegra::Texture::TextureType::Texture1DBuffer:
        return Shader::TextureType::Buffer;
    case Tegra::Texture::TextureType::TextureCubeArray:
        return Shader::TextureType::ColorArrayCube;
    default:
        LOG_ERROR(Shader, "Invalid texture_type={}. Falling back to texture_type={}", static_cast<int>(entry.texture_type.Value()), Shader::TextureType::Color2D);
        return Shader::TextureType::Color2D;
    }
}

static Shader::TexturePixelFormat ConvertTexturePixelFormat(const Tegra::Texture::TICEntry& entry) {
    return static_cast<Shader::TexturePixelFormat>(
        PixelFormatFromTextureInfo(entry.format, entry.r_type, entry.g_type, entry.b_type,
                                   entry.a_type, entry.srgb_conversion));
}

static std::string_view StageToPrefix(Shader::Stage stage) {
    switch (stage) {
    case Shader::Stage::VertexB:
        return "vs";
    case Shader::Stage::TessellationControl:
        return "tc";
    case Shader::Stage::TessellationEval:
        return "te";
    case Shader::Stage::Geometry:
        return "gs";
    case Shader::Stage::Fragment:
        return "fs";
    case Shader::Stage::Compute:
        return "cs";
    case Shader::Stage::VertexA:
        return "va";
    default:
        return "uk";
    }
}

static void DumpImpl(u64 /*pipeline_hash*/, u64 shader_hash, std::span<const u64> code,
                     [[maybe_unused]] u32 read_highest, [[maybe_unused]] u32 read_lowest,
                     u32 initial_offset, Shader::Stage stage) {
    const auto dump_dir{Common::FS::GetEdenPath(Common::FS::EdenPath::DumpDir)};
    if (!Common::FS::CreateDir(dump_dir)) {
        LOG_ERROR(Common_Filesystem, "Failed to create dump directory");
        return;
    }
    const auto prefix = StageToPrefix(stage);
    const auto name{dump_dir /
                    fmt::format("{:016x}_{:016x}_{}.ash",
                                Settings::GetCurrentProgramID(), shader_hash, prefix)};
    std::fstream shader_file(name, std::ios::out | std::ios::binary);
    ASSERT(initial_offset % sizeof(u64) == 0);
    const size_t jump_index = initial_offset / sizeof(u64);
    const size_t code_size = code.size_bytes() - initial_offset;
    shader_file.write(reinterpret_cast<const char*>(&code[jump_index]), code_size);

    // + 1 instruction, due to the fact that we skip the final self branch instruction in the code,
    // but we need to consider it for padding, otherwise nvdisasm rages.
    const size_t padding_needed = (32 - ((code_size + INST_SIZE) % 32)) % 32;
    for (size_t i = 0; i < INST_SIZE + padding_needed; i++) {
        shader_file.put(0);
    }
}

GenericEnvironment::GenericEnvironment(Tegra::MemoryManager& gpu_memory_, GPUVAddr program_base_,
                                       u32 start_address_)
    : gpu_memory{&gpu_memory_}, program_base{program_base_} {
    start_address = start_address_;
}

GenericEnvironment::~GenericEnvironment() = default;

u32 GenericEnvironment::TextureBoundBuffer() const {
    return texture_bound;
}

u32 GenericEnvironment::LocalMemorySize() const {
    return local_memory_size;
}

u32 GenericEnvironment::SharedMemorySize() const {
    return shared_memory_size;
}

std::array<u32, 3> GenericEnvironment::WorkgroupSize() const {
    return workgroup_size;
}

u64 GenericEnvironment::ReadInstruction(u32 address) {
    read_lowest = (std::min)(read_lowest, address);
    read_highest = (std::max)(read_highest, address);

    if (address >= cached_lowest && address < cached_highest) {
        return code[(address - cached_lowest) / INST_SIZE];
    }
    has_unbound_instructions = true;
    return gpu_memory->Read<u64>(program_base + address);
}

u32 GenericEnvironment::TranslateProgramAddress(u32 address) const {
    return address;
}

bool GenericEnvironment::IsNativeProgram() const {
    return false;
}

bool GenericEnvironment::IsCbufStorageBufferPointer(u32 index, u32 offset) {
    const u64 key = MakeCbufKey(index, offset);
    if (const auto it = storage_pointer_types.find(key); it != storage_pointer_types.end()) {
        return it->second != 0;
    }
    const u64 address = u64{ReadCbufValue(index, offset)} |
                        (u64{ReadCbufValue(index, offset + 4)} << 32);
    const bool mapped = address != 0 && gpu_memory->IsWithinGPUAddressRange(address) &&
                        gpu_memory->IsFullyMappedRange(address, 1);
    storage_pointer_types.emplace(key, static_cast<u8>(mapped));
    return mapped;
}

bool GenericEnvironment::IsCbufIndirectStorageBufferPointer(u32 index, u32 offset, u32 indirect) {
    const u64 key = MakeIndirectCbufKey(index, offset, indirect);
    if (const auto it = storage_pointer_types.find(key); it != storage_pointer_types.end()) {
        return it->second != 0;
    }
    bool mapped = false;
    if (IsCbufStorageBufferPointer(index, offset)) {
        const u64 holder =
            u64{ReadCbufValue(index, offset)} | (u64{ReadCbufValue(index, offset + 4)} << 32);
        if (gpu_memory->IsFullyMappedRange(holder + indirect, sizeof(u64))) {
            const u64 address = gpu_memory->Read<u64>(holder + indirect);
            mapped = address != 0 && gpu_memory->IsWithinGPUAddressRange(address) &&
                     gpu_memory->IsFullyMappedRange(address, 1);
        }
    }
    storage_pointer_types.emplace(key, static_cast<u8>(mapped));
    return mapped;
}

std::vector<std::pair<u32, u32>> GenericEnvironment::NullStoragePointerSlots() const {
    return VideoCommon::NullStoragePointerSlots(cbuf_values, storage_pointer_types);
}

std::vector<u64> GenericEnvironment::MappedStoragePointerKeys() const {
    return VideoCommon::MappedStoragePointerKeys(storage_pointer_types);
}

void GenericEnvironment::KeepStoragePointers(std::span<const u64> keys) {
    for (const u64 key : keys) {
        storage_pointer_types.insert_or_assign(key, u8{1});
    }
}

std::optional<u64> GenericEnvironment::Analyze() {
    const std::optional<u64> size{TryFindSize()};
    if (!size) {
        return std::nullopt;
    }
    cached_lowest = start_address;
    cached_highest = start_address + static_cast<u32>(*size);
    return Common::CityHash64(reinterpret_cast<const char*>(code.data()), *size);
}

void GenericEnvironment::SetCachedSize(size_t size_bytes) {
    cached_lowest = start_address;
    cached_highest = start_address + static_cast<u32>(size_bytes);
    code.resize(CachedSizeWords());
    gpu_memory->ReadBlock(program_base + cached_lowest, code.data(), code.size() * sizeof(u64));
}

size_t GenericEnvironment::CachedSizeWords() const noexcept {
    return CachedSizeBytes() / INST_SIZE;
}

size_t GenericEnvironment::CachedSizeBytes() const noexcept {
    return static_cast<size_t>(cached_highest) - cached_lowest + INST_SIZE;
}

size_t GenericEnvironment::ReadSizeBytes() const noexcept {
    return read_highest - read_lowest + INST_SIZE;
}

bool GenericEnvironment::CanBeSerialized() const noexcept {
    return !has_unbound_instructions;
}

u64 GenericEnvironment::CalculateHash() const {
    const size_t size{ReadSizeBytes()};
    const auto data{std::make_unique<char[]>(size)};
    gpu_memory->ReadBlock(program_base + read_lowest, data.get(), size);
    return Common::CityHash64(data.get(), size);
}

void GenericEnvironment::Dump(u64 pipeline_hash, u64 shader_hash) {
    DumpImpl(pipeline_hash, shader_hash, code, read_highest, read_lowest, initial_offset, stage);
}

void GenericEnvironment::Serialize(std::ofstream& file) const {
    const std::span<const u64> words_to_write{code};
    const u64 code_size{static_cast<u64>(CachedSizeBytes())};
    const u32 write_texture_bound{texture_bound};
    const u32 write_cached_lowest{cached_lowest};
    const u32 write_cached_highest{cached_highest};

    const u64 num_texture_types{static_cast<u64>(texture_types.size())};
    const u64 num_texture_pixel_formats{static_cast<u64>(texture_pixel_formats.size())};
    const u64 num_cbuf_values{static_cast<u64>(cbuf_values.size())};
    const u64 num_storage_pointer_types{static_cast<u64>(storage_pointer_types.size())};
    const u64 num_cbuf_replacement_values{static_cast<u64>(cbuf_replacements.size())};

    file.write(reinterpret_cast<const char*>(&code_size), sizeof(code_size))
        .write(reinterpret_cast<const char*>(&num_texture_types), sizeof(num_texture_types))
        .write(reinterpret_cast<const char*>(&num_texture_pixel_formats),
               sizeof(num_texture_pixel_formats))
        .write(reinterpret_cast<const char*>(&num_cbuf_values), sizeof(num_cbuf_values))
        .write(reinterpret_cast<const char*>(&num_storage_pointer_types),
               sizeof(num_storage_pointer_types))
        .write(reinterpret_cast<const char*>(&num_cbuf_replacement_values),
               sizeof(num_cbuf_replacement_values))
        .write(reinterpret_cast<const char*>(&local_memory_size), sizeof(local_memory_size))
        .write(reinterpret_cast<const char*>(&write_texture_bound), sizeof(write_texture_bound))
        .write(reinterpret_cast<const char*>(&start_address), sizeof(start_address))
        .write(reinterpret_cast<const char*>(&write_cached_lowest), sizeof(write_cached_lowest))
        .write(reinterpret_cast<const char*>(&write_cached_highest), sizeof(write_cached_highest))
        .write(reinterpret_cast<const char*>(&viewport_transform_state),
               sizeof(viewport_transform_state))
        .write(reinterpret_cast<const char*>(&stage), sizeof(stage))
        .write(words_to_write.empty() ? "" : reinterpret_cast<const char*>(words_to_write.data()),
               code_size);
    for (const auto& [key, type] : texture_types) {
        file.write(reinterpret_cast<const char*>(&key), sizeof(key))
            .write(reinterpret_cast<const char*>(&type), sizeof(type));
    }
    for (const auto& [key, format] : texture_pixel_formats) {
        file.write(reinterpret_cast<const char*>(&key), sizeof(key))
            .write(reinterpret_cast<const char*>(&format), sizeof(format));
    }
    for (const auto& [key, type] : cbuf_values) {
        file.write(reinterpret_cast<const char*>(&key), sizeof(key))
            .write(reinterpret_cast<const char*>(&type), sizeof(type));
    }
    for (const auto& [key, type] : storage_pointer_types) {
        file.write(reinterpret_cast<const char*>(&key), sizeof(key))
            .write(reinterpret_cast<const char*>(&type), sizeof(type));
    }
    for (const auto& [key, type] : cbuf_replacements) {
        file.write(reinterpret_cast<const char*>(&key), sizeof(key))
            .write(reinterpret_cast<const char*>(&type), sizeof(type));
    }
    if (stage == Shader::Stage::Compute) {
        file.write(reinterpret_cast<const char*>(&workgroup_size), sizeof(workgroup_size))
            .write(reinterpret_cast<const char*>(&shared_memory_size), sizeof(shared_memory_size));
    } else {
        file.write(reinterpret_cast<const char*>(&sph), sizeof(sph));
        if (stage == Shader::Stage::Geometry) {
            file.write(reinterpret_cast<const char*>(&gp_passthrough_mask),
                       sizeof(gp_passthrough_mask));
        }
    }
}

std::optional<u64> GenericEnvironment::TryFindSize() {
    static constexpr size_t BLOCK_SIZE = 0x1000;
    static constexpr size_t MAXIMUM_SIZE = 0x100000;

    static constexpr u64 SELF_BRANCH_A = 0xE2400FFFFF87000FULL;
    static constexpr u64 SELF_BRANCH_B = 0xE2400FFFFF07000FULL;

    static constexpr u64 EXIT_VALUE = 0xE30000000007000FULL;

    code.resize(MAXIMUM_SIZE / INST_SIZE);

    GPUVAddr guest_addr{program_base + start_address};
    size_t offset{0};
    size_t size{BLOCK_SIZE};
    while (size <= MAXIMUM_SIZE) {
        u64* const data = code.data() + offset / INST_SIZE;
        gpu_memory->ReadBlock(guest_addr, data, BLOCK_SIZE);
        for (size_t index = 0; index < BLOCK_SIZE; index += INST_SIZE) {
            const u64 inst = data[index / INST_SIZE];
            if (inst == SELF_BRANCH_A || inst == SELF_BRANCH_B) {
                return offset + index;
            }
            if (!is_proprietary_driver && inst == EXIT_VALUE) {
                return offset + index + INST_SIZE;
            }
        }
        guest_addr += BLOCK_SIZE;
        size += BLOCK_SIZE;
        offset += BLOCK_SIZE;
    }
    return std::nullopt;
}

Tegra::Texture::TICEntry GenericEnvironment::ReadTextureInfo(GPUVAddr tic_addr, u32 tic_limit,
                                                             bool via_header_index, u32 raw) {
    const auto handle{Tegra::Texture::TexturePair(raw, via_header_index)};
    const u32 index{Tegra::Texture::TextureHeaderIndex(handle.first, tic_limit, false)};
    if (index > tic_limit) {
        return {};
    }
    const GPUVAddr descriptor_addr{tic_addr + index * sizeof(Tegra::Texture::TICEntry)};
    Tegra::Texture::TICEntry entry{};
    gpu_memory->ReadBlock(descriptor_addr, &entry, sizeof(entry));
    return entry;
}

GraphicsEnvironment::GraphicsEnvironment(Tegra::Engines::Maxwell3D& maxwell3d_,
                                         Tegra::MemoryManager& gpu_memory_,
                                         Maxwell::ShaderType program, GPUVAddr program_base_,
                                         u32 start_address_)
    : GenericEnvironment{gpu_memory_, program_base_, start_address_}, maxwell3d{&maxwell3d_} {
    gpu_memory->ReadBlock(program_base + start_address, &sph, sizeof(sph));
    initial_offset = sizeof(sph);
    texture_bound = maxwell3d->regs.bindless_texture_const_buffer_slot;
    gp_passthrough_mask = maxwell3d->regs.post_vtg_shader_attrib_skip_mask;
    switch (program) {
    case Maxwell::ShaderType::VertexA:
        stage = Shader::Stage::VertexA;
        stage_index = 0;
        break;
    case Maxwell::ShaderType::VertexB:
        stage = Shader::Stage::VertexB;
        stage_index = 0;
        break;
    case Maxwell::ShaderType::TessellationInit:
        stage = Shader::Stage::TessellationControl;
        stage_index = 1;
        break;
    case Maxwell::ShaderType::Tessellation:
        stage = Shader::Stage::TessellationEval;
        stage_index = 2;
        break;
    case Maxwell::ShaderType::Geometry:
        stage = Shader::Stage::Geometry;
        stage_index = 3;
        break;
    case Maxwell::ShaderType::Pixel:
        stage = Shader::Stage::Fragment;
        stage_index = 4;
        break;
    default:
        ASSERT_MSG(false, "Invalid program={}", program);
        break;
    }
    const u64 local_size{sph.LocalMemorySize()};
    ASSERT(local_size <= (std::numeric_limits<u32>::max)());
    local_memory_size = static_cast<u32>(local_size) + sph.common3.shader_local_memory_crs_size;
    is_proprietary_driver = texture_bound == 2;
    has_hle_engine_state =
        maxwell3d->engine_state == Tegra::Engines::Maxwell3D::EngineHint::OnHLEMacro;
}

u32 GraphicsEnvironment::ReadCbufValue(u32 cbuf_index, u32 cbuf_offset) {
    u32 value{};
    if (snapshot) {
        const auto& cbuf{snapshot->const_buffers[cbuf_index]};
        ASSERT(cbuf.enabled);
        if (cbuf_offset < cbuf.size) {
            std::memcpy(&value, cbuf.bytes.data() + cbuf_offset, sizeof(value));
        }
    } else {
        const auto& cbuf{maxwell3d->state.shader_stages[stage_index].const_buffers[cbuf_index]};
        ASSERT(cbuf.enabled);
        if (cbuf_offset < cbuf.size) {
            value = gpu_memory->Read<u32>(cbuf.address + cbuf_offset);
        }
    }
    cbuf_values.emplace(MakeCbufKey(cbuf_index, cbuf_offset), value);
    return value;
}

std::optional<Shader::ReplaceConstant> GraphicsEnvironment::GetReplaceConstBuffer(u32 bank,
                                                                                  u32 offset) {
    if (!has_hle_engine_state) {
        return std::nullopt;
    }
    const u64 key = (static_cast<u64>(bank) << 32) | static_cast<u64>(offset);
    const auto& replace_table{snapshot ? snapshot->replace_table : maxwell3d->replace_table};
    auto it = replace_table.find(key);
    if (it == replace_table.end()) {
        return std::nullopt;
    }
    const auto converted_value = [](Tegra::Engines::Maxwell3D::HLEReplacementAttributeType name) {
        switch (name) {
        case Tegra::Engines::Maxwell3D::HLEReplacementAttributeType::BaseVertex:
            return Shader::ReplaceConstant::BaseVertex;
        case Tegra::Engines::Maxwell3D::HLEReplacementAttributeType::BaseInstance:
            return Shader::ReplaceConstant::BaseInstance;
        case Tegra::Engines::Maxwell3D::HLEReplacementAttributeType::DrawID:
            return Shader::ReplaceConstant::DrawID;
        default:
            UNREACHABLE();
        }
    }(it->second);
    cbuf_replacements.emplace(key, converted_value);
    return converted_value;
}

Shader::TextureType GraphicsEnvironment::ReadTextureType(u32 handle) {
    const auto entry{ReadTextureDescriptor(handle)};
    const Shader::TextureType result{ConvertTextureType(entry)};
    texture_types.emplace(handle, result);
    return result;
}

Shader::TexturePixelFormat GraphicsEnvironment::ReadTexturePixelFormat(u32 handle) {
    const auto entry{ReadTextureDescriptor(handle)};
    const Shader::TexturePixelFormat result(ConvertTexturePixelFormat(entry));
    texture_pixel_formats.emplace(handle, result);
    return result;
}

bool GraphicsEnvironment::IsTexturePixelFormatInteger(u32 handle) {
    return VideoCore::Surface::IsPixelFormatInteger(
        static_cast<VideoCore::Surface::PixelFormat>(ReadTexturePixelFormat(handle)));
}

u32 GraphicsEnvironment::ReadViewportTransformState() {
    if (snapshot) {
        viewport_transform_state = snapshot->viewport_scale_offset_enabled;
    } else if (maxwell3d != nullptr) {
        viewport_transform_state = maxwell3d->regs.viewport_scale_offset_enabled;
    }
    return viewport_transform_state;
}

Tegra::Texture::TICEntry GraphicsEnvironment::ReadTextureDescriptor(u32 handle) {
    if (!snapshot) {
        const auto& regs{maxwell3d->regs};
        const bool via_header_index{regs.sampler_binding ==
                                    Maxwell::SamplerBinding::ViaHeaderBinding};
        return ReadTextureInfo(regs.tex_header.Address(), regs.tex_header.limit,
                               via_header_index, handle);
    }
    return ReadSnapshotDescriptor(handle);
}

Tegra::Texture::TICEntry GraphicsEnvironment::ReadSnapshotDescriptor(u32 handle) const {
    const auto pair{Tegra::Texture::TexturePair(handle, snapshot->via_header_index)};
    const u32 index{Tegra::Texture::TextureHeaderIndex(pair.first, snapshot->texture_pool_limit,
                                                       snapshot->native_tiling)};
    ASSERT(index <= snapshot->texture_pool_limit);
    Tegra::Texture::TICEntry entry{};
    if (index <= snapshot->texture_pool_limit) {
        // Only the pool's own range was checked to be contiguous: never read past it.
        snapshot->device_memory->ReadBlockUnsafe(snapshot->texture_pool + index * sizeof(entry),
                                                 &entry, sizeof(entry));
    }
    return entry;
}

// Runs on the GPU thread before the environment goes to a translation worker.
// - Enabled constant buffers are copied whole: translation folds some of their values into the
//   shader (bindless handles, storage pointers, branch tables), and uniform memory is reused once
//   the GPU is past the draw. The copy reads like Read<u32> does, without flushing.
// - The texture pool is located, not copied, and read on the worker. A pool the GPU wrote is not
//   detached (its entries would need a flush, which only the GPU thread may do); an entry the CPU
//   rewrites meanwhile gives the newer descriptor, an accepted risk as pools hold long-lived
//   descriptors.
// - The viewport transform flag and the HLE replacements are copied.
bool GraphicsEnvironment::Detach(Tegra::MaxwellDeviceMemoryManager& device_memory) {
    // A handle indexes at most 2^20 descriptors; a larger limit is not a real pool and would make
    // the checks below walk gigabytes of page table.
    constexpr u32 MaxTexturePoolLimit = (1U << 20) - 1;
    const auto& regs{maxwell3d->regs};
    if (regs.tex_header.limit > MaxTexturePoolLimit) {
        return false;
    }
    const GPUVAddr pool_address{regs.tex_header.Address()};
    const size_t pool_size{(size_t{regs.tex_header.limit} + 1) * sizeof(Tegra::Texture::TICEntry)};
    const std::optional<DAddr> pool_device_address{gpu_memory->GpuToCpuAddress(pool_address)};
    if (!pool_device_address || !gpu_memory->IsContinuousRange(pool_address, pool_size) ||
        gpu_memory->IsMemoryDirty(pool_address, pool_size)) {
        return false;
    }
    EngineSnapshot copy;
    const auto& live_buffers{maxwell3d->state.shader_stages[stage_index].const_buffers};
    for (size_t index = 0; index < live_buffers.size(); ++index) {
        const auto& live{live_buffers[index]};
        auto& copied{copy.const_buffers[index]};
        copied.enabled = live.enabled;
        if (!live.enabled || live.size == 0) {
            continue;
        }
        // The size register can exceed what a constant buffer holds; never copy more than that.
        copied.size = (std::min)(live.size, static_cast<u32>(Maxwell::MaxConstBufferSize));
        copied.bytes.resize(copied.size + sizeof(u32));
        gpu_memory->ReadBlockUnsafe(live.address, copied.bytes.data(), copied.size);
    }
    copy.device_memory = &device_memory;
    copy.texture_pool_gpu = pool_address;
    copy.texture_pool = *pool_device_address;
    copy.texture_pool_limit = regs.tex_header.limit;
    copy.via_header_index = regs.sampler_binding == Maxwell::SamplerBinding::ViaHeaderBinding;
    copy.native_tiling = false;
    copy.viewport_scale_offset_enabled = regs.viewport_scale_offset_enabled;
    if (has_hle_engine_state) {
        copy.replace_table = maxwell3d->replace_table;
    }
    snapshot = std::move(copy);
    maxwell3d = nullptr;
    return true;
}

size_t GraphicsEnvironment::SnapshotSizeBytes() const noexcept {
    if (!snapshot) {
        return 0;
    }
    size_t total{};
    for (const auto& cbuf : snapshot->const_buffers) {
        total += cbuf.bytes.size();
    }
    return total;
}

void GraphicsEnvironment::ReleaseSnapshotBuffers() noexcept {
    if (!snapshot) {
        return;
    }
    for (auto& cbuf : snapshot->const_buffers) {
        std::vector<u8>{}.swap(cbuf.bytes);
        cbuf.size = 0;
    }
}

u32 GraphicsEnvironment::TexturePoolEntries() const noexcept {
    return snapshot ? snapshot->texture_pool_limit + 1 : 0;
}

GraphicsEnvironment::TexturePoolCheck GraphicsEnvironment::CheckTextureReads(
    const Tegra::MemoryManager& current) const {
    TexturePoolCheck check;
    if (!snapshot || (texture_types.empty() && texture_pixel_formats.empty())) {
        return check;
    }
    const size_t pool_size{(size_t{snapshot->texture_pool_limit} + 1) *
                           sizeof(Tegra::Texture::TICEntry)};
    const auto device_address{current.GpuToCpuAddress(snapshot->texture_pool_gpu)};
    if (&current != gpu_memory || !device_address || *device_address != snapshot->texture_pool ||
        !current.IsContinuousRange(snapshot->texture_pool_gpu, pool_size)) {
        check.remapped = true;
        return check;
    }
    if (current.IsMemoryDirty(snapshot->texture_pool_gpu, pool_size)) {
        check.dirty = true;
        return check;
    }
    for (const auto& [handle, type] : texture_types) {
        ++check.reads;
        check.changed += ConvertTextureType(ReadSnapshotDescriptor(handle)) != type ? 1 : 0;
    }
    for (const auto& [handle, format] : texture_pixel_formats) {
        ++check.reads;
        check.changed +=
            ConvertTexturePixelFormat(ReadSnapshotDescriptor(handle)) != format ? 1 : 0;
    }
    return check;
}

ComputeEnvironment::ComputeEnvironment(Tegra::Engines::KeplerCompute& kepler_compute_,
                                       Tegra::MemoryManager& gpu_memory_, GPUVAddr program_base_,
                                       u32 start_address_)
    : GenericEnvironment{gpu_memory_, program_base_, start_address_}, kepler_compute{
                                                                          &kepler_compute_} {
    const auto& qmd{kepler_compute->launch_description};
    stage = Shader::Stage::Compute;
    local_memory_size = qmd.local_pos_alloc + qmd.local_crs_alloc;
    texture_bound = kepler_compute->regs.tex_cb_index;
    is_proprietary_driver = texture_bound == 2;
    shared_memory_size = qmd.shared_alloc;
    workgroup_size = {qmd.block_dim_x, qmd.block_dim_y, qmd.block_dim_z};
}

u32 ComputeEnvironment::ReadCbufValue(u32 cbuf_index, u32 cbuf_offset) {
    const auto& qmd{kepler_compute->launch_description};
    ASSERT(((qmd.const_buffer_enable_mask.Value() >> cbuf_index) & 1) != 0);
    const auto& cbuf{qmd.const_buffer_config[cbuf_index]};
    u32 value{};
    if (cbuf_offset < cbuf.size) {
        value = gpu_memory->Read<u32>(cbuf.Address() + cbuf_offset);
    }
    cbuf_values.emplace(MakeCbufKey(cbuf_index, cbuf_offset), value);
    return value;
}

Shader::TextureType ComputeEnvironment::ReadTextureType(u32 handle) {
    const auto& regs{kepler_compute->regs};
    const auto& qmd{kepler_compute->launch_description};
    auto entry = ReadTextureInfo(regs.tic.Address(), regs.tic.limit, qmd.linked_tsc != 0, handle);
    const Shader::TextureType result{ConvertTextureType(entry)};
    texture_types.emplace(handle, result);
    return result;
}

Shader::TexturePixelFormat ComputeEnvironment::ReadTexturePixelFormat(u32 handle) {
    const auto& regs{kepler_compute->regs};
    const auto& qmd{kepler_compute->launch_description};
    auto entry = ReadTextureInfo(regs.tic.Address(), regs.tic.limit, qmd.linked_tsc != 0, handle);
    const Shader::TexturePixelFormat result(ConvertTexturePixelFormat(entry));
    texture_pixel_formats.emplace(handle, result);
    return result;
}

bool ComputeEnvironment::IsTexturePixelFormatInteger(u32 handle) {
    return VideoCore::Surface::IsPixelFormatInteger(
        static_cast<VideoCore::Surface::PixelFormat>(ReadTexturePixelFormat(handle)));
}

u32 ComputeEnvironment::ReadViewportTransformState() {
    return viewport_transform_state;
}

void FileEnvironment::Deserialize(std::ifstream& file) {
    u64 code_size{};
    u64 num_texture_types{};
    u64 num_texture_pixel_formats{};
    u64 num_cbuf_values{};
    u64 num_storage_pointer_types{};
    u64 num_cbuf_replacement_values{};
    file.read(reinterpret_cast<char*>(&code_size), sizeof(code_size))
        .read(reinterpret_cast<char*>(&num_texture_types), sizeof(num_texture_types))
        .read(reinterpret_cast<char*>(&num_texture_pixel_formats),
              sizeof(num_texture_pixel_formats))
        .read(reinterpret_cast<char*>(&num_cbuf_values), sizeof(num_cbuf_values))
        .read(reinterpret_cast<char*>(&num_storage_pointer_types),
              sizeof(num_storage_pointer_types))
        .read(reinterpret_cast<char*>(&num_cbuf_replacement_values),
              sizeof(num_cbuf_replacement_values))
        .read(reinterpret_cast<char*>(&local_memory_size), sizeof(local_memory_size))
        .read(reinterpret_cast<char*>(&texture_bound), sizeof(texture_bound))
        .read(reinterpret_cast<char*>(&start_address), sizeof(start_address))
        .read(reinterpret_cast<char*>(&read_lowest), sizeof(read_lowest))
        .read(reinterpret_cast<char*>(&read_highest), sizeof(read_highest))
        .read(reinterpret_cast<char*>(&viewport_transform_state), sizeof(viewport_transform_state))
        .read(reinterpret_cast<char*>(&stage), sizeof(stage));
    if (!file) {
        throw std::ios_base::failure("truncated shader environment header");
    }
    if (code_size > static_cast<u64>((std::numeric_limits<std::streamsize>::max)())) {
        throw std::ios_base::failure("invalid shader code size");
    }
    const u64 num_words =
        (code_size / sizeof(u64)) + ((code_size % sizeof(u64)) != 0 ? 1ULL : 0ULL);
    if (num_words > code.max_size()) {
        throw std::ios_base::failure("invalid shader code word count");
    }
    code.clear();
    constexpr u64 MaxChunkBytes = 1024ULL * 1024;
    u64 bytes_remaining = code_size;
    u64 byte_offset = 0;
    while (bytes_remaining > 0) {
        const u64 chunk_bytes = (std::min)(bytes_remaining, MaxChunkBytes);
        const u64 new_byte_total = byte_offset + chunk_bytes;
        const u64 new_words =
            (new_byte_total / sizeof(u64)) + ((new_byte_total % sizeof(u64)) != 0 ? 1ULL : 0ULL);
        code.resize(static_cast<size_t>(new_words));
        file.read(reinterpret_cast<char*>(code.data()) + byte_offset,
                  static_cast<std::streamsize>(chunk_bytes));
        if (!file) {
            throw std::ios_base::failure("truncated shader code payload");
        }
        byte_offset = new_byte_total;
        bytes_remaining -= chunk_bytes;
    }
    for (size_t i = 0; i < num_texture_types; ++i) {
        u32 key;
        Shader::TextureType type;
        file.read(reinterpret_cast<char*>(&key), sizeof(key))
            .read(reinterpret_cast<char*>(&type), sizeof(type));
        if (!file) {
            throw std::ios_base::failure("truncated shader environment texture_types");
        }
        texture_types.emplace(key, type);
    }
    for (size_t i = 0; i < num_texture_pixel_formats; ++i) {
        u32 key;
        Shader::TexturePixelFormat format;
        file.read(reinterpret_cast<char*>(&key), sizeof(key))
            .read(reinterpret_cast<char*>(&format), sizeof(format));
        if (!file) {
            throw std::ios_base::failure("truncated shader environment texture_pixel_formats");
        }
        texture_pixel_formats.emplace(key, format);
    }
    for (size_t i = 0; i < num_cbuf_values; ++i) {
        u64 key;
        u32 value;
        file.read(reinterpret_cast<char*>(&key), sizeof(key))
            .read(reinterpret_cast<char*>(&value), sizeof(value));
        if (!file) {
            throw std::ios_base::failure("truncated shader environment cbuf_values");
        }
        cbuf_values.emplace(key, value);
    }
    for (size_t i = 0; i < num_storage_pointer_types; ++i) {
        u64 key;
        u8 value;
        file.read(reinterpret_cast<char*>(&key), sizeof(key))
            .read(reinterpret_cast<char*>(&value), sizeof(value));
        if (!file) {
            throw std::ios_base::failure("truncated shader environment storage_pointer_types");
        }
        storage_pointer_types.emplace(key, value);
    }
    for (size_t i = 0; i < num_cbuf_replacement_values; ++i) {
        u64 key;
        Shader::ReplaceConstant value;
        file.read(reinterpret_cast<char*>(&key), sizeof(key))
            .read(reinterpret_cast<char*>(&value), sizeof(value));
        if (!file) {
            throw std::ios_base::failure("truncated shader environment cbuf_replacements");
        }
        cbuf_replacements.emplace(key, value);
    }
    if (stage == Shader::Stage::Compute) {
        file.read(reinterpret_cast<char*>(&workgroup_size), sizeof(workgroup_size))
            .read(reinterpret_cast<char*>(&shared_memory_size), sizeof(shared_memory_size));
        initial_offset = 0;
    } else {
        file.read(reinterpret_cast<char*>(&sph), sizeof(sph));
        initial_offset = sizeof(sph);
        if (stage == Shader::Stage::Geometry) {
            file.read(reinterpret_cast<char*>(&gp_passthrough_mask), sizeof(gp_passthrough_mask));
        }
    }
    is_proprietary_driver = texture_bound == 2;
}

void FileEnvironment::Dump(u64 pipeline_hash, u64 shader_hash) {
    DumpImpl(pipeline_hash, shader_hash, code, read_highest, read_lowest, initial_offset, stage);
}

u32 FileEnvironment::TranslateProgramAddress(u32 address) const {
    return address;
}

bool FileEnvironment::IsNativeProgram() const {
    return false;
}

std::vector<std::pair<u32, u32>> FileEnvironment::NullStoragePointerSlots() const {
    return VideoCommon::NullStoragePointerSlots(cbuf_values, storage_pointer_types);
}

std::vector<u64> FileEnvironment::MappedStoragePointerKeys() const {
    return VideoCommon::MappedStoragePointerKeys(storage_pointer_types);
}

/// Recorded classification of the constant buffer word at `index`/`offset` as a storage buffer
/// pointer. Without a record, the guess when one is set, else throws.
bool FileEnvironment::IsCbufStorageBufferPointer(u32 index, u32 offset) {
    const auto it = storage_pointer_types.find(MakeCbufKey(index, offset));
    if (it == storage_pointer_types.end()) {
        if (guess) {
            return index == 0 ? guess->storage_pointer_bank0 : guess->storage_pointer_other;
        }
        throw Shader::LogicError("Uncached storage pointer classification");
    }
    return it->second != 0;
}

/// Same as IsCbufStorageBufferPointer for a pointer read through an indirect table.
bool FileEnvironment::IsCbufIndirectStorageBufferPointer(u32 index, u32 offset, u32 indirect) {
    const auto it = storage_pointer_types.find(MakeIndirectCbufKey(index, offset, indirect));
    if (it == storage_pointer_types.end()) {
        if (guess) {
            return index == 0 ? guess->storage_pointer_bank0 : guess->storage_pointer_other;
        }
        throw Shader::LogicError("Uncached storage pointer table classification");
    }
    return it->second != 0;
}

u64 FileEnvironment::ReadInstruction(u32 address) {
    if (address < read_lowest || address > read_highest) {
        throw Shader::LogicError("Out of bounds address {}", address);
    }
    return code[(address - read_lowest) / sizeof(u64)];
}

/// Recorded constant buffer value at `cbuf_index`/`cbuf_offset`. Without a record, the guess when
/// one is set, else throws.
u32 FileEnvironment::ReadCbufValue(u32 cbuf_index, u32 cbuf_offset) {
    const auto it{cbuf_values.find(MakeCbufKey(cbuf_index, cbuf_offset))};
    if (it == cbuf_values.end()) {
        if (guess) {
            return cbuf_index == 0 ? guess->cbuf_bank0 : guess->cbuf_other;
        }
        throw Shader::LogicError("Uncached read texture type");
    }
    return it->second;
}

/// Recorded texture type of `handle`. Without a record, the guess when one is set, else throws.
Shader::TextureType FileEnvironment::ReadTextureType(u32 handle) {
    const auto it{texture_types.find(handle)};
    if (it == texture_types.end()) {
        if (guess) {
            return guess->texture_type;
        }
        throw Shader::LogicError("Uncached read texture type");
    }
    return it->second;
}

/// Recorded texture pixel format of `handle`. Without a record, the guess when one is set, else
/// throws.
Shader::TexturePixelFormat FileEnvironment::ReadTexturePixelFormat(u32 handle) {
    const auto it{texture_pixel_formats.find(handle)};
    if (it == texture_pixel_formats.end()) {
        if (guess) {
            return guess->pixel_format;
        }
        throw Shader::LogicError("Uncached read texture pixel format");
    }
    return it->second;
}

bool FileEnvironment::IsTexturePixelFormatInteger(u32 handle) {
    return VideoCore::Surface::IsPixelFormatInteger(
        static_cast<VideoCore::Surface::PixelFormat>(ReadTexturePixelFormat(handle)));
}

u32 FileEnvironment::ReadViewportTransformState() {
    return viewport_transform_state;
}

u32 FileEnvironment::LocalMemorySize() const {
    return local_memory_size;
}

u32 FileEnvironment::SharedMemorySize() const {
    return shared_memory_size;
}

u32 FileEnvironment::TextureBoundBuffer() const {
    return texture_bound;
}

std::array<u32, 3> FileEnvironment::WorkgroupSize() const {
    return workgroup_size;
}

std::optional<Shader::ReplaceConstant> FileEnvironment::GetReplaceConstBuffer(u32 bank,
                                                                              u32 offset) {
    const u64 key = (static_cast<u64>(bank) << 32) | static_cast<u64>(offset);
    auto it = cbuf_replacements.find(key);
    if (it == cbuf_replacements.end()) {
        return std::nullopt;
    }
    return it->second;
}

void SerializePipeline(std::span<const char> key, std::span<const GenericEnvironment* const> envs,
                       const std::filesystem::path& filename, u32 cache_version) try {
    std::ofstream file(filename, std::ios::binary | std::ios::ate | std::ios::app);
    file.exceptions(std::ifstream::failbit);
    if (!file.is_open()) {
        LOG_ERROR(Common_Filesystem, "Failed to open pipeline cache file {}",
                  Common::FS::PathToUTF8String(filename));
        return;
    }
    if (file.tellp() == 0) {
        // Write header
        file.write(MAGIC_NUMBER.data(), MAGIC_NUMBER.size())
            .write(reinterpret_cast<const char*>(&cache_version), sizeof(cache_version));
    }
    if (!std::ranges::all_of(envs, &GenericEnvironment::CanBeSerialized)) {
        return;
    }
    const u32 num_envs{static_cast<u32>(envs.size())};
    file.write(reinterpret_cast<const char*>(&num_envs), sizeof(num_envs));
    for (const GenericEnvironment* const env : envs) {
        env->Serialize(file);
    }
    file.write(key.data(), key.size_bytes());

} catch (const std::ios_base::failure& e) {
    LOG_ERROR(Common_Filesystem, "{}", e.what());
    if (!Common::FS::RemoveFile(filename)) {
        LOG_ERROR(Common_Filesystem, "Failed to delete pipeline cache file {}",
                  Common::FS::PathToUTF8String(filename));
    }
}

void LoadPipelines(
    std::stop_token stop_loading, const std::filesystem::path& filename, u32 expected_cache_version,
    Common::UniqueFunction<void, std::ifstream&, FileEnvironment> load_compute,
    Common::UniqueFunction<void, std::ifstream&, std::vector<FileEnvironment>> load_graphics,
    u32 min_compatible_version, CacheUpgrade* upgrade) try {
    std::ifstream file(filename, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        return;
    }
    file.exceptions(std::ifstream::failbit);
    const auto end{file.tellg()};
    if (end < 0) {
        return;
    }
    file.seekg(0, std::ios::beg);

    std::array<char, 8> magic_number;
    u32 cache_version;
    file.read(magic_number.data(), magic_number.size())
        .read(reinterpret_cast<char*>(&cache_version), sizeof(cache_version));
    const bool upgrading = upgrade != nullptr && magic_number == MAGIC_NUMBER &&
                           cache_version >= min_compatible_version &&
                           cache_version < expected_cache_version;
    if (upgrading) {
        upgrade->from_version = cache_version;
    }
    if (!upgrading && (magic_number != MAGIC_NUMBER || cache_version != expected_cache_version)) {
        file.close();
        if (cache_version != expected_cache_version && magic_number == MAGIC_NUMBER) {
            std::filesystem::path backup = filename;
            backup += fmt::format(".v{}", cache_version);
            std::error_code ec;
            std::filesystem::rename(filename, backup, ec);
            if (!ec) {
                LOG_INFO(Common_Filesystem, "Renamed old pipeline cache (v{}) to {}",
                         cache_version, Common::FS::PathToUTF8String(backup));
                return;
            }
        }
        if (Common::FS::RemoveFile(filename)) {
            if (magic_number != MAGIC_NUMBER) {
                LOG_ERROR(Common_Filesystem, "Invalid pipeline cache file");
            }
            if (cache_version != expected_cache_version) {
                LOG_INFO(Common_Filesystem, "Deleting old pipeline cache");
            }
        } else {
            LOG_ERROR(Common_Filesystem,
                      "Invalid pipeline cache file and failed to delete it in \"{}\"",
                      Common::FS::PathToUTF8String(filename));
        }
        return;
    }
    constexpr u32 MaxPipelineEnvs = 5;
    while (true) {
        const auto pos{file.tellg()};
        if (pos == end) {
            break;
        }
        if (pos < 0 || pos > end) {
            throw std::ios_base::failure("corrupted pipeline cache offset");
        }
        if (stop_loading.stop_requested()) {
            return;
        }
        const auto record_begin{pos};
        u32 num_envs{};
        file.read(reinterpret_cast<char*>(&num_envs), sizeof(num_envs));
        if (num_envs == 0 || num_envs > MaxPipelineEnvs) {
            throw std::ios_base::failure("invalid pipeline environment count");
        }
        std::vector<FileEnvironment> envs;
        envs.reserve(num_envs);
        for (u32 i = 0; i < num_envs; ++i) {
            envs.emplace_back().Deserialize(file);
        }
        const bool is_compute{envs.front().ShaderStage() == Shader::Stage::Compute};
        if (is_compute) {
            if (num_envs != 1) {
                throw std::ios_base::failure("invalid compute pipeline environment count");
            }
            load_compute(file, std::move(envs.front()));
        } else {
            load_graphics(file, std::move(envs));
        }
        if (upgrading) {
            const auto record_end{file.tellg()};
            if (record_end < record_begin || record_end > end) {
                throw std::ios_base::failure("invalid pipeline cache record bounds");
            }
            std::string& record =
                upgrade->records.emplace_back(static_cast<size_t>(record_end - record_begin), '\0');
            file.seekg(record_begin);
            file.read(record.data(), static_cast<std::streamsize>(record.size()));
            upgrade->is_compute.push_back(is_compute);
        }
    }

} catch (const std::exception& e) {
    LOG_ERROR(Common_Filesystem, "{}", e.what());
    if (upgrade != nullptr && upgrade->from_version != 0) {
        // The records read so far are written again under the current version.
        return;
    }
    if (!Common::FS::RemoveFile(filename)) {
        LOG_ERROR(Common_Filesystem, "Failed to delete pipeline cache file {}",
                  Common::FS::PathToUTF8String(filename));
    }
}

void RewritePipelines(const std::filesystem::path& filename, u32 cache_version, u32 old_version,
                      std::span<const std::string* const> records) try {
    auto temporary{filename};
    temporary += ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.exceptions(std::ofstream::failbit);
        file.write(MAGIC_NUMBER.data(), MAGIC_NUMBER.size())
            .write(reinterpret_cast<const char*>(&cache_version), sizeof(cache_version));
        for (const std::string* const record : records) {
            file.write(record->data(), static_cast<std::streamsize>(record->size()));
        }
    }
    auto backup{filename};
    backup += fmt::format(".v{}.bak", old_version);
    std::filesystem::rename(filename, backup);
    std::filesystem::rename(temporary, filename);
    std::error_code error;
    std::filesystem::remove(backup, error);
} catch (const std::exception& e) {
    LOG_ERROR(Common_Filesystem, "Failed to write pipeline cache file {} again: {}",
              Common::FS::PathToUTF8String(filename), e.what());
    // Keep the old file when the new one couldn't take its place.
    auto backup{filename};
    backup += fmt::format(".v{}.bak", old_version);
    std::error_code error;
    if (!std::filesystem::exists(filename, error) && std::filesystem::exists(backup, error)) {
        std::filesystem::rename(backup, filename, error);
    }
}

} // namespace VideoCommon
