// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

#include "common/common_types.h"

namespace Service::Audio::DevmgrPolicy {

inline constexpr std::size_t DeviceNameSize = 0x100;
inline constexpr std::string_view DefaultVirtualOutputName = "AudioVirtualOutput0";
inline constexpr std::string_view DefaultPhysicalOutputName = "AudioTvOutput";
inline constexpr std::string_view DefaultVirtualInputName = "AudioVirtualInput0";
inline constexpr std::string_view DefaultPhysicalInputName = "AudioBuiltInMic";

inline constexpr u32 FunctionalityOutput = 1;
inline constexpr u32 FunctionalityInput = 2;

struct StreamFormat {
    u32 sample_type{};
    u32 channels{};
    u32 sample_rate{};
};
static_assert(sizeof(StreamFormat) == 12);

inline constexpr StreamFormat DefaultOutputStreamFormat{
    .sample_type = 2,
    .channels = 2,
    .sample_rate = 48000,
};

inline constexpr StreamFormat DefaultInputStreamFormat{
    .sample_type = 2,
    .channels = 1,
    .sample_rate = 48000,
};

[[nodiscard]] constexpr bool IsOutputFunctionality(u32 functionality) noexcept {
    return functionality == FunctionalityOutput;
}

[[nodiscard]] constexpr bool IsInputFunctionality(u32 functionality) noexcept {
    return functionality == FunctionalityInput;
}

[[nodiscard]] constexpr bool IsSupportedFunctionality(u32 functionality) noexcept {
    return IsOutputFunctionality(functionality) || IsInputFunctionality(functionality);
}

[[nodiscard]] constexpr bool IsValidStreamFormat(const StreamFormat& format) noexcept {
    // Verified against nn::audio::sysmix::OpenStream in DKBananza update.sdk:
    // sample_type in [2, 5], channels in {1, 2, 6}, sample_rate in {16000, 32000, 44100, 48000}.
    if (format.sample_type < 2 || format.sample_type > 5) {
        return false;
    }
    if (format.channels != 1 && format.channels != 2 && format.channels != 6) {
        return false;
    }
    constexpr std::array<u32, 4> ValidSampleRates{16000, 32000, 44100, 48000};
    for (const u32 rate : ValidSampleRates) {
        if (format.sample_rate == rate) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] constexpr std::optional<StreamFormat> DefaultStreamFormat(
    u32 functionality) noexcept {
    if (IsOutputFunctionality(functionality)) {
        return DefaultOutputStreamFormat;
    }
    if (IsInputFunctionality(functionality)) {
        return DefaultInputStreamFormat;
    }
    return std::nullopt;
}

[[nodiscard]] constexpr u32 DefaultVirtualDeviceChannels(u32 functionality) noexcept {
    if (IsOutputFunctionality(functionality)) {
        return DefaultOutputStreamFormat.channels;
    }
    if (IsInputFunctionality(functionality)) {
        return DefaultInputStreamFormat.channels;
    }
    return 0;
}

[[nodiscard]] constexpr std::optional<std::string_view> DefaultVirtualDeviceName(
    u32 functionality) noexcept {
    if (IsOutputFunctionality(functionality)) {
        return DefaultVirtualOutputName;
    }
    if (IsInputFunctionality(functionality)) {
        return DefaultVirtualInputName;
    }
    return std::nullopt;
}

[[nodiscard]] constexpr u32 ListVirtualDeviceCount(u32 functionality,
                                                   std::size_t out_buffer_bytes) noexcept {
    return (IsSupportedFunctionality(functionality) && out_buffer_bytes >= DeviceNameSize) ? 1U
                                                                                             : 0U;
}

[[nodiscard]] constexpr bool IsKnownVirtualDevice(u32 functionality,
                                                  std::string_view name) noexcept {
    const auto expected = DefaultVirtualDeviceName(functionality);
    return expected.has_value() && name == *expected;
}

[[nodiscard]] constexpr std::optional<std::string_view> ResolvePhysicalDeviceName(
    u32 functionality, std::string_view virtual_name) noexcept {
    if (IsOutputFunctionality(functionality)) {
        if (virtual_name.empty() || virtual_name == DefaultVirtualOutputName) {
            return DefaultPhysicalOutputName;
        }
        return std::nullopt;
    }
    if (IsInputFunctionality(functionality)) {
        if (virtual_name.empty() || virtual_name == DefaultVirtualInputName) {
            return DefaultPhysicalInputName;
        }
        return std::nullopt;
    }
    return std::nullopt;
}

} // namespace Service::Audio::DevmgrPolicy
