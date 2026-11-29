// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <filesystem>

namespace FrontendCommon::DataManager {

enum class DataDir { Saves, UserNand, SysNand, Mods, Shaders };

const std::filesystem::path GetDataDir(DataDir dir, const std::string &user_id = "");

}; // namespace FrontendCommon::DataManager
