// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// SDL will break our main function in yuzu-cmd if we don't define this before adding SDL.h
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>

#include "common/logging.h"
#include "input_common/main.h"
#include "sdl_config.h"

namespace {

template <typename ReadFn, typename Buttons, typename Analogs, typename Motions>
void ReadControlGroup(ReadFn&& read_setting, const std::string& prefix,
                      const std::array<int, Settings::NativeButton::NumButtons>& default_buttons,
                      const std::array<std::array<int, 4>, Settings::NativeAnalog::NumAnalogs>&
                          default_analogs,
                      const std::array<int, 2>& default_stick_mod,
                      const std::array<int, Settings::NativeMotion::NumMotions>& default_motions,
                      Buttons& buttons, Analogs& analogs, Motions* motions) {
    for (int i = 0; i < Settings::NativeButton::NumButtons; ++i) {
        const std::string default_param = InputCommon::GenerateKeyboardParam(default_buttons[i]);
        auto& val = buttons[i];
        val = read_setting(std::string(prefix).append(Settings::NativeButton::mapping[i]),
                           default_param);
        if (val.empty()) {
            val = default_param;
        }
    }
    for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; ++i) {
        const std::string default_param = InputCommon::GenerateAnalogParamFromKeys(
            default_analogs[i][0], default_analogs[i][1], default_analogs[i][2],
            default_analogs[i][3], default_stick_mod[i], 0.5f);
        auto& val = analogs[i];
        val = read_setting(std::string(prefix).append(Settings::NativeAnalog::mapping[i]),
                           default_param);
        if (val.empty()) {
            val = default_param;
        }
    }
    if (motions) {
        for (int i = 0; i < Settings::NativeMotion::NumMotions; ++i) {
            const std::string default_param =
                InputCommon::GenerateKeyboardParam(default_motions[i]);
            auto& val = (*motions)[i];
            val = read_setting(std::string(prefix).append(Settings::NativeMotion::mapping[i]),
                               default_param);
            if (val.empty()) {
                val = default_param;
            }
        }
    }
}

template <typename WriteFn, typename Buttons, typename Analogs, typename Motions>
void SaveControlGroup(WriteFn&& write_setting, const std::string& prefix,
                      const std::array<int, Settings::NativeButton::NumButtons>& default_buttons,
                      const std::array<std::array<int, 4>, Settings::NativeAnalog::NumAnalogs>&
                          default_analogs,
                      const std::array<int, 2>& default_stick_mod,
                      const std::array<int, Settings::NativeMotion::NumMotions>& default_motions,
                      const Buttons& buttons, const Analogs& analogs, const Motions* motions) {
    for (int i = 0; i < Settings::NativeButton::NumButtons; ++i) {
        const std::string default_param = InputCommon::GenerateKeyboardParam(default_buttons[i]);
        write_setting(std::string(prefix).append(Settings::NativeButton::mapping[i]), buttons[i],
                      std::make_optional(default_param));
    }
    for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; ++i) {
        const std::string default_param = InputCommon::GenerateAnalogParamFromKeys(
            default_analogs[i][0], default_analogs[i][1], default_analogs[i][2],
            default_analogs[i][3], default_stick_mod[i], 0.5f);
        write_setting(std::string(prefix).append(Settings::NativeAnalog::mapping[i]), analogs[i],
                      std::make_optional(default_param));
    }
    if (motions) {
        for (int i = 0; i < Settings::NativeMotion::NumMotions; ++i) {
            const std::string default_param =
                InputCommon::GenerateKeyboardParam(default_motions[i]);
            write_setting(std::string(prefix).append(Settings::NativeMotion::mapping[i]),
                          (*motions)[i], std::make_optional(default_param));
        }
    }
}

} // namespace

const std::array<int, Settings::NativeButton::NumButtons> SdlConfig::default_buttons = {
    SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_T,
    SDL_SCANCODE_G, SDL_SCANCODE_F, SDL_SCANCODE_H, SDL_SCANCODE_Q, SDL_SCANCODE_W,
    SDL_SCANCODE_M, SDL_SCANCODE_N, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_B,
};

const std::array<int, Settings::NativeMotion::NumMotions> SdlConfig::default_motions = {
    SDL_SCANCODE_7,
    SDL_SCANCODE_8,
};

const std::array<std::array<int, 4>, Settings::NativeAnalog::NumAnalogs> SdlConfig::default_analogs{
    {
        {
            SDL_SCANCODE_UP,
            SDL_SCANCODE_DOWN,
            SDL_SCANCODE_LEFT,
            SDL_SCANCODE_RIGHT,
        },
        {
            SDL_SCANCODE_I,
            SDL_SCANCODE_K,
            SDL_SCANCODE_J,
            SDL_SCANCODE_L,
        },
    }};

const std::array<int, 2> SdlConfig::default_stick_mod = {
    SDL_SCANCODE_D,
    0,
};

const std::array<int, 2> SdlConfig::default_ringcon_analogs{{
    0,
    0,
}};

SdlConfig::SdlConfig(const std::optional<std::string> config_path) {
    Initialize(config_path);
    ReadSdlValues();
    SaveSdlValues();
}

SdlConfig::~SdlConfig() {
    if (global && save_on_destroy) {
        SdlConfig::SaveAllValues();
    }
}

bool SdlConfig::ReadToolValues(const std::string& path) {
    SdlConfig config;
    return config.InitializeReadOnly(path);
}

void SdlConfig::ReloadAllValues() {
    Reload();
    ReadSdlValues();
    SaveSdlValues();
}

void SdlConfig::SaveAllValues() {
    SaveValues();
    SaveSdlValues();
}

void SdlConfig::ReadSdlValues() {
    ReadSdlControlValues();
}

void SdlConfig::ReadSdlControlValues() {
    BeginGroup(Settings::TranslateCategory(Settings::Category::Controls));

    Settings::values.players.SetGlobal(!IsCustomConfig());
    for (std::size_t p = 0; p < Settings::values.players.GetValue().size(); ++p) {
        ReadSdlPlayerValues(p);
    }
    if (IsCustomConfig()) {
        EndGroup();
        return;
    }
    ReadDebugControlValues();
    ReadHidbusValues();

    EndGroup();
}

void SdlConfig::ReadSdlPlayerValues(const std::size_t player_index) {
    std::string player_prefix;
    if (type != ConfigType::InputProfile) {
        player_prefix.append("player_").append(ToString(player_index)).append("_");
    }

    auto& player = Settings::values.players.GetValue()[player_index];
    if (IsCustomConfig()) {
        const auto profile_name =
            ReadStringSetting(std::string(player_prefix).append("profile_name"));
        if (profile_name.empty()) {
            // Use the global input config
            player = Settings::values.players.GetValue(true)[player_index];
            player.profile_name = "";
            return;
        }
    }

    ReadControlGroup(
        [this](const std::string& key, const std::string& def) {
            return ReadStringSetting(key, def);
        },
        player_prefix, default_buttons, default_analogs, default_stick_mod, default_motions,
        player.buttons, player.analogs, &player.motions);
}

void SdlConfig::ReadDebugControlValues() {
    ReadControlGroup(
        [this](const std::string& key, const std::string& def) {
            return ReadStringSetting(key, def);
        },
        "debug_pad_", default_buttons, default_analogs, default_stick_mod, default_motions,
        Settings::values.debug_pad_buttons, Settings::values.debug_pad_analogs,
        static_cast<decltype(Settings::values.players.GetValue()[0].motions)*>(nullptr));
}

void SdlConfig::ReadHidbusValues() {
    const std::string default_param = InputCommon::GenerateAnalogParamFromKeys(
        0, 0, default_ringcon_analogs[0], default_ringcon_analogs[1], 0, 0.05f);
    auto& ringcon_analogs = Settings::values.ringcon_analogs;

    ringcon_analogs = ReadStringSetting(std::string("ring_controller"), default_param);
    if (ringcon_analogs.empty()) {
        ringcon_analogs = default_param;
    }
}

void SdlConfig::SaveSdlValues() {
    LOG_DEBUG(Config, "Saving SDL configuration values");
    SaveSdlControlValues();

    WriteToIni();
}

void SdlConfig::SaveSdlControlValues() {
    BeginGroup(Settings::TranslateCategory(Settings::Category::Controls));

    Settings::values.players.SetGlobal(!IsCustomConfig());
    for (std::size_t p = 0; p < Settings::values.players.GetValue().size(); ++p) {
        SaveSdlPlayerValues(p);
    }
    if (IsCustomConfig()) {
        EndGroup();
        return;
    }
    SaveDebugControlValues();
    SaveHidbusValues();

    EndGroup();
}

void SdlConfig::SaveSdlPlayerValues(const std::size_t player_index) {
    std::string player_prefix;
    if (type != ConfigType::InputProfile) {
        player_prefix = std::string("player_").append(ToString(player_index)).append("_");
    }

    const auto& player = Settings::values.players.GetValue()[player_index];
    if (IsCustomConfig() && player.profile_name.empty()) {
        // No custom profile selected
        return;
    }

    SaveControlGroup(
        [this](const std::string& key, const std::string& val,
               const std::optional<std::string>& def) { WriteStringSetting(key, val, def); },
        player_prefix, default_buttons, default_analogs, default_stick_mod, default_motions,
        player.buttons, player.analogs, &player.motions);
}

void SdlConfig::SaveDebugControlValues() {
    SaveControlGroup(
        [this](const std::string& key, const std::string& val,
               const std::optional<std::string>& def) { WriteStringSetting(key, val, def); },
        "debug_pad_", default_buttons, default_analogs, default_stick_mod, default_motions,
        Settings::values.debug_pad_buttons, Settings::values.debug_pad_analogs,
        static_cast<const decltype(Settings::values.players.GetValue()[0].motions)*>(nullptr));
}

void SdlConfig::SaveHidbusValues() {
    const std::string default_param = InputCommon::GenerateAnalogParamFromKeys(
        0, 0, default_ringcon_analogs[0], default_ringcon_analogs[1], 0, 0.05f);
    WriteStringSetting(std::string("ring_controller"), Settings::values.ringcon_analogs,
                       std::make_optional(default_param));
}

std::vector<Settings::BasicSetting*>& SdlConfig::FindRelevantList(Settings::Category category) {
    return Settings::values.linkage.by_category[category];
}
