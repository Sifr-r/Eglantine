// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "common/common_types.h"
#include "common/fs/file.h"
#include "common/fs/fs_types.h"
#include "common/fs/path_util.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "input_common/drivers/tas_input.h"

namespace {

using InputCommon::TasInput::Tas;
using InputCommon::TasInput::TasAnalog;
using InputCommon::TasInput::TasButton;
using InputCommon::TasInput::TasState;

struct ScopedTempDir {
    std::filesystem::path path;

    ScopedTempDir() {
        const auto unique =
            std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               fmt::format("eglantine-tas-test-{}", unique);
        std::filesystem::create_directories(path);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct RecordedEvent {
    std::size_t port{};
    int kind{}; // 0 = button, 1 = axis
    int index{};
    bool button_value{};
    float axis_value{};
};

void AttachCaptureCallbacks(Tas& tas, std::size_t port, std::vector<RecordedEvent>& events) {
    const PadIdentifier id{
        .guid = Common::UUID{},
        .port = port,
        .pad = 0,
    };
    for (int b = 0; b < 20; ++b) {
        tas.SetCallback(InputCommon::InputIdentifier{
            .identifier = id,
            .type = EngineInputType::Button,
            .index = b,
            .callback =
                {
                    .on_change =
                        [&tas, id, port, b, &events] {
                            events.push_back({port, 0, b, tas.GetButton(id, b), 0.0f});
                        },
                },
        });
    }
    for (int a = 0; a < 4; ++a) {
        tas.SetCallback(InputCommon::InputIdentifier{
            .identifier = id,
            .type = EngineInputType::Analog,
            .index = a,
            .callback =
                {
                    .on_change =
                        [&tas, id, port, a, &events] {
                            events.push_back({port, 1, a, false, tas.GetAxis(id, a)});
                        },
                },
        });
    }
}

} // namespace

TEST_CASE("Tas records, compacts neutral frames, and saves to custom path", "[tas][input_common]") {
    const bool prev_enable = Settings::values.tas_enable.GetValue();
    const bool prev_loop = Settings::values.tas_loop.GetValue();
    SCOPE_EXIT {
        Settings::values.tas_enable.SetValue(prev_enable);
        Settings::values.tas_loop.SetValue(prev_loop);
    };

    ScopedTempDir temp;
    const auto out_file = temp.path / "nested" / "debug_run.txt";

    Tas tas{"tas"};
    tas.SetRecordOutputPath(out_file);
    REQUIRE(tas.StartRecording());
    CHECK(tas.IsRecording());

    // Frame 0: A + B + left stick right
    tas.RecordInput(static_cast<u64>(TasButton::BUTTON_A) | static_cast<u64>(TasButton::BUTTON_B),
                    {1.0f, -0.5f}, {0.0f, 0.0f});
    tas.UpdateThread();

    // Frame 1 & 2: neutral (should be compacted, except frame 3 which is final)
    tas.RecordInput(0, {0.0f, 0.0f}, {0.0f, 0.0f});
    tas.UpdateThread();
    tas.UpdateThread();

    // Frame 3: neutral final frame (preserved so script keeps total frame count = 4)
    tas.UpdateThread();

    const auto [rec_state, rec_frame, rec_lengths] = tas.GetStatus();
    CHECK(rec_state == TasState::Recording);
    CHECK(rec_frame == 4);
    CHECK(rec_lengths[0] == 4);

    const auto saved = tas.StopAndSaveRecording(true);
    REQUIRE(saved.ok);
    CHECK(saved.path == out_file);
    CHECK(saved.frames == 4);
    CHECK_FALSE(tas.IsRecording());

    const std::string text =
        Common::FS::ReadStringFromFile(out_file, Common::FS::FileType::TextFile);
    // Clean button joining without trailing semicolon, integer stick values, compacted neutral gaps.
    CHECK(text == "0 KEY_A;KEY_B 32767;-16384 0;0\n3 NONE 0;0 0;0\n");

    // StopAndSaveRecording(true) sets custom_script_path to out_file and reloads it.
    const auto [idle_state, idle_frame, idle_lengths] = tas.GetStatus();
    CHECK(idle_state == TasState::Stopped);
    CHECK(idle_frame == 0);
    CHECK(idle_lengths[0] == 4);
}

TEST_CASE("Tas loads CRLF script with comments and replays with handheld mirroring",
          "[tas][input_common]") {
    const bool prev_enable = Settings::values.tas_enable.GetValue();
    const bool prev_loop = Settings::values.tas_loop.GetValue();
    SCOPE_EXIT {
        Settings::values.tas_enable.SetValue(prev_enable);
        Settings::values.tas_loop.SetValue(prev_loop);
    };

    ScopedTempDir temp;
    const auto script_file = temp.path / "crlf_script.txt";
    const std::string content =
        "# comment line\r\n"
        "\r\n"
        "1 KEY_X;KEY_ZL 32767;0 -16384;16384\r\n"
        "2 NONE 0;0 0;0\r\n";
    REQUIRE(Common::FS::WriteStringToFile(script_file, Common::FS::FileType::BinaryFile, content) ==
            content.size());

    Settings::values.tas_loop.SetValue(false);
    Tas tas{"tas"};
    std::vector<RecordedEvent> events;
    AttachCaptureCallbacks(tas, 0, events);
    AttachCaptureCallbacks(tas, 8, events);

    tas.SetCustomScriptPath(script_file);
    REQUIRE(tas.StartPlayback(true));
    CHECK(tas.IsRunning());

    // Frame 0 (gap frame: neutral)
    tas.UpdateThread(false);
    CHECK(tas.IsRunning());

    // Frame 1 with handheld mirroring enabled: both port 0 and port 8 receive X + ZL
    events.clear();
    tas.UpdateThread(true);
    bool p0_x = false;
    bool p8_x = false;
    for (const auto& ev : events) {
        if (ev.kind == 0 && ev.index == 2 && ev.button_value) {
            if (ev.port == 0) {
                p0_x = true;
            } else if (ev.port == 8) {
                p8_x = true;
            }
        }
    }
    CHECK(p0_x);
    CHECK(p8_x);

    // Frame 2 (final frame)
    tas.UpdateThread(true);
    CHECK(tas.IsRunning());

    // Past end with tas_loop = false: stops and clears input once
    tas.UpdateThread(true);
    CHECK_FALSE(tas.IsRunning());

    // Subsequent idle UpdateThread should not emit redundant callbacks
    events.clear();
    tas.UpdateThread(true);
    CHECK(events.empty());
}

TEST_CASE("Tas loop mode wraps and StartRecording stops playback", "[tas][input_common]") {
    const bool prev_enable = Settings::values.tas_enable.GetValue();
    const bool prev_loop = Settings::values.tas_loop.GetValue();
    SCOPE_EXIT {
        Settings::values.tas_enable.SetValue(prev_enable);
        Settings::values.tas_loop.SetValue(prev_loop);
    };

    Settings::values.tas_enable.SetValue(false);
    Tas tas{"tas"};
    // Record() must return false when TAS is disabled (bugfix check).
    CHECK_FALSE(tas.Record());

    ScopedTempDir temp;
    const auto script_file = temp.path / "loop.txt";
    REQUIRE(Common::FS::WriteStringToFile(script_file, Common::FS::FileType::TextFile,
                                          "0 KEY_A 0;0 0;0\n") > 0);

    Settings::values.tas_loop.SetValue(true);
    tas.SetCustomScriptPath(script_file);
    REQUIRE(tas.StartPlayback(true));
    CHECK(tas.IsRunning());

    // Advance frame 0, then hit end-of-script -> loops cleanly at frame 0
    tas.UpdateThread();
    tas.UpdateThread();
    CHECK(tas.IsRunning());
    const auto [state, frame, lengths] = tas.GetStatus();
    CHECK(state == TasState::Running);
    CHECK(frame == 0);
    CHECK(lengths[0] == 1);

    // StartRecording stops active playback
    REQUIRE(tas.StartRecording());
    CHECK(tas.IsRecording());
    CHECK_FALSE(tas.IsRunning());
}
