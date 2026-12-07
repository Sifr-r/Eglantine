// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/audio/nx2_audio_devmgr_policy.h"

namespace Policy = Service::Audio::DevmgrPolicy;

TEST_CASE("NX2 audio devmgr policy distinguishes output and input functionalities",
          "[core][nx2_audio_devmgr]") {
    REQUIRE(sizeof(Policy::StreamFormat) == 12);
    REQUIRE(Policy::DefaultOutputStreamFormat.sample_type == 2);
    REQUIRE(Policy::DefaultOutputStreamFormat.channels == 2);
    REQUIRE(Policy::DefaultOutputStreamFormat.sample_rate == 48000);

    REQUIRE(Policy::ListVirtualDeviceCount(Policy::FunctionalityOutput, Policy::DeviceNameSize) == 1);
    REQUIRE(Policy::ListVirtualDeviceCount(Policy::FunctionalityOutput, Policy::DeviceNameSize - 1) ==
            0);
    REQUIRE(Policy::ListVirtualDeviceCount(Policy::FunctionalityInput, Policy::DeviceNameSize) == 1);
    REQUIRE(Policy::ListVirtualDeviceCount(Policy::FunctionalityInput, Policy::DeviceNameSize - 1) ==
            0);
    REQUIRE(Policy::ListVirtualDeviceCount(99, Policy::DeviceNameSize) == 0);

    REQUIRE(Policy::IsKnownVirtualDevice(Policy::FunctionalityOutput,
                                         Policy::DefaultVirtualOutputName));
    REQUIRE(Policy::IsKnownVirtualDevice(Policy::FunctionalityInput,
                                         Policy::DefaultVirtualInputName));
    REQUIRE_FALSE(Policy::IsKnownVirtualDevice(Policy::FunctionalityInput,
                                               Policy::DefaultVirtualOutputName));
    REQUIRE_FALSE(Policy::IsKnownVirtualDevice(Policy::FunctionalityOutput,
                                               Policy::DefaultVirtualInputName));
    REQUIRE_FALSE(Policy::IsKnownVirtualDevice(Policy::FunctionalityOutput, "OtherDevice"));

    REQUIRE(Policy::ResolvePhysicalDeviceName(Policy::FunctionalityOutput,
                                              Policy::DefaultVirtualOutputName) ==
            Policy::DefaultPhysicalOutputName);
    REQUIRE(Policy::ResolvePhysicalDeviceName(Policy::FunctionalityOutput, "") ==
            Policy::DefaultPhysicalOutputName);
    REQUIRE(Policy::ResolvePhysicalDeviceName(Policy::FunctionalityInput,
                                              Policy::DefaultVirtualInputName) ==
            Policy::DefaultPhysicalInputName);
    REQUIRE(Policy::ResolvePhysicalDeviceName(Policy::FunctionalityInput, "") ==
            Policy::DefaultPhysicalInputName);
    REQUIRE_FALSE(
        Policy::ResolvePhysicalDeviceName(Policy::FunctionalityOutput, "OtherDevice").has_value());
    REQUIRE_FALSE(
        Policy::ResolvePhysicalDeviceName(Policy::FunctionalityInput,
                                          Policy::DefaultVirtualOutputName)
            .has_value());
    REQUIRE_FALSE(
        Policy::ResolvePhysicalDeviceName(Policy::FunctionalityOutput,
                                          Policy::DefaultVirtualInputName)
            .has_value());
}

TEST_CASE("NX2 audio devmgr policy validates StreamFormat and defaults",
          "[core][nx2_audio_devmgr]") {
    REQUIRE(Policy::IsValidStreamFormat(Policy::DefaultOutputStreamFormat));
    REQUIRE(Policy::IsValidStreamFormat(Policy::DefaultInputStreamFormat));
    REQUIRE(Policy::IsValidStreamFormat({.sample_type = 5, .channels = 6, .sample_rate = 44100}));
    REQUIRE(Policy::IsValidStreamFormat({.sample_type = 3, .channels = 1, .sample_rate = 16000}));
    REQUIRE(Policy::IsValidStreamFormat({.sample_type = 4, .channels = 2, .sample_rate = 32000}));

    REQUIRE_FALSE(
        Policy::IsValidStreamFormat({.sample_type = 1, .channels = 2, .sample_rate = 48000}));
    REQUIRE_FALSE(
        Policy::IsValidStreamFormat({.sample_type = 6, .channels = 2, .sample_rate = 48000}));
    REQUIRE_FALSE(
        Policy::IsValidStreamFormat({.sample_type = 2, .channels = 3, .sample_rate = 48000}));
    REQUIRE_FALSE(
        Policy::IsValidStreamFormat({.sample_type = 2, .channels = 2, .sample_rate = 96000}));

    const auto out_fmt = Policy::DefaultStreamFormat(Policy::FunctionalityOutput);
    REQUIRE(out_fmt.has_value());
    REQUIRE(out_fmt->channels == 2);
    const auto in_fmt = Policy::DefaultStreamFormat(Policy::FunctionalityInput);
    REQUIRE(in_fmt.has_value());
    REQUIRE(in_fmt->channels == 1);
    REQUIRE_FALSE(Policy::DefaultStreamFormat(99).has_value());

    REQUIRE(Policy::DefaultVirtualDeviceChannels(Policy::FunctionalityOutput) == 2);
    REQUIRE(Policy::DefaultVirtualDeviceChannels(Policy::FunctionalityInput) == 1);
    REQUIRE(Policy::DefaultVirtualDeviceChannels(99) == 0);
}
