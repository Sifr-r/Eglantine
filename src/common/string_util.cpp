// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cctype>
#include <sstream>
#include <stdexcept>
#include <string_view>

#include "common/string_util.h"

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef __ANDROID__
#include <common/fs/fs_android.h>
#endif

namespace Common {

/// Make a string lowercase
std::string ToLower(const std::string_view sv) {
    std::string str{sv};
    std::transform(str.begin(), str.end(), str.begin(),
                   [](unsigned char const c) { return static_cast<char>(std::tolower(c)); });
    return str;
}

/// Make a string uppercase
std::string ToUpper(const std::string_view sv) {
    std::string str{sv};
    std::transform(str.begin(), str.end(), str.begin(),
                   [](unsigned char const c) { return static_cast<char>(std::toupper(c)); });
    return str;
}

bool SplitPath(const std::string& full_path, std::string* _pPath, std::string* _pFilename,
               std::string* _pExtension) {
    if (full_path.empty())
        return false;

#ifdef __ANDROID__
    if (full_path[0] != '/') {
        if (_pPath) {
            *_pPath = Common::FS::Android::GetParentDirectory(full_path);
        }
        if (_pFilename || _pExtension) {
            const std::string filename = Common::FS::Android::GetFilename(full_path);
            const std::size_t ext_pos = filename.rfind('.');
            const std::size_t name_end =
                (ext_pos == std::string::npos) ? filename.size() : ext_pos;
            if (_pFilename) {
                *_pFilename = filename.substr(0, name_end);
            }
            if (_pExtension) {
                *_pExtension = filename.substr(name_end);
            }
        }
        return true;
    }
#endif

    std::size_t dir_end = full_path.find_last_of("/"
// windows needs the : included for something like just "C:" to be considered a directory
#ifdef _WIN32
                                                 "\\:"
#endif
    );
    if (std::string::npos == dir_end)
        dir_end = 0;
    else
        dir_end += 1;

    std::size_t fname_end = full_path.rfind('.');
    if (fname_end < dir_end || std::string::npos == fname_end)
        fname_end = full_path.size();

    if (_pPath)
        *_pPath = full_path.substr(0, dir_end);

    if (_pFilename)
        *_pFilename = full_path.substr(dir_end, fname_end - dir_end);

    if (_pExtension)
        *_pExtension = full_path.substr(fname_end);

    return true;
}

void SplitString(const std::string& str, const char delim, std::vector<std::string>& output) {
    std::istringstream iss(str);
    output.resize(1);

    while (std::getline(iss, *output.rbegin(), delim)) {
        output.emplace_back();
    }

    output.pop_back();
}

std::string TabsToSpaces(int tab_size, std::string in) {
    std::size_t i = 0;

    while ((i = in.find('\t')) != std::string::npos) {
        in.replace(i, 1, tab_size, ' ');
    }

    return in;
}

std::string ReplaceAll(std::string result, const std::string& src, const std::string& dest) {
    std::size_t pos = 0;

    if (src == dest)
        return result;

    while ((pos = result.find(src, pos)) != std::string::npos) {
        result.replace(pos, src.size(), dest);
        pos += dest.length();
    }

    return result;
}

namespace {

u32 DecodeUTF8(std::string_view input, std::size_t& index) {
    const u8 b0 = static_cast<u8>(input[index]);
    if (b0 < 0x80U) {
        ++index;
        return b0;
    }
    if ((b0 & 0xE0U) == 0xC0U) {
        if (b0 < 0xC2U || index + 1 >= input.size()) {
            throw std::range_error("Invalid UTF-8 2-byte sequence");
        }
        const u8 b1 = static_cast<u8>(input[index + 1]);
        if ((b1 & 0xC0U) != 0x80U) {
            throw std::range_error("Invalid UTF-8 continuation byte");
        }
        index += 2;
        return (static_cast<u32>(b0 & 0x1FU) << 6) | static_cast<u32>(b1 & 0x3FU);
    }
    if ((b0 & 0xF0U) == 0xE0U) {
        if (index + 2 >= input.size()) {
            throw std::range_error("Truncated UTF-8 3-byte sequence");
        }
        const u8 b1 = static_cast<u8>(input[index + 1]);
        const u8 b2 = static_cast<u8>(input[index + 2]);
        if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) {
            throw std::range_error("Invalid UTF-8 continuation byte");
        }
        if ((b0 == 0xE0U && b1 < 0xA0U) || (b0 == 0xEDU && b1 >= 0xA0U)) {
            throw std::range_error("Invalid UTF-8 overlong or surrogate sequence");
        }
        index += 3;
        return (static_cast<u32>(b0 & 0x0FU) << 12) | (static_cast<u32>(b1 & 0x3FU) << 6) |
               static_cast<u32>(b2 & 0x3FU);
    }
    if ((b0 & 0xF8U) == 0xF0U) {
        if (b0 > 0xF4U || index + 3 >= input.size()) {
            throw std::range_error("Invalid or truncated UTF-8 4-byte sequence");
        }
        const u8 b1 = static_cast<u8>(input[index + 1]);
        const u8 b2 = static_cast<u8>(input[index + 2]);
        const u8 b3 = static_cast<u8>(input[index + 3]);
        if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) {
            throw std::range_error("Invalid UTF-8 continuation byte");
        }
        if ((b0 == 0xF0U && b1 < 0x90U) || (b0 == 0xF4U && b1 > 0x8FU)) {
            throw std::range_error("Invalid UTF-8 overlong or out-of-range sequence");
        }
        index += 4;
        return (static_cast<u32>(b0 & 0x07U) << 18) | (static_cast<u32>(b1 & 0x3FU) << 12) |
               (static_cast<u32>(b2 & 0x3FU) << 6) | static_cast<u32>(b3 & 0x3FU);
    }
    throw std::range_error("Invalid UTF-8 leading byte");
}

} // namespace

std::string UTF16ToUTF8(std::u16string_view input) {
    std::string output;
    output.reserve(input.size());
    std::size_t index = 0;
    while (index < input.size()) {
        const u16 c = static_cast<u16>(input[index++]);
        u32 cp = c;
        if (c >= 0xD800U && c <= 0xDBFFU) {
            if (index >= input.size()) {
                throw std::range_error("Truncated UTF-16 surrogate pair");
            }
            const u16 low = static_cast<u16>(input[index++]);
            if (low < 0xDC00U || low > 0xDFFFU) {
                throw std::range_error("Invalid UTF-16 low surrogate");
            }
            cp = 0x10000U + ((static_cast<u32>(c - 0xD800U) << 10) |
                             static_cast<u32>(low - 0xDC00U));
        } else if (c >= 0xDC00U && c <= 0xDFFFU) {
            throw std::range_error("Unpaired UTF-16 low surrogate");
        }

        if (cp < 0x80U) {
            output.push_back(static_cast<char>(cp));
        } else if (cp < 0x800U) {
            output.push_back(static_cast<char>(0xC0U | (cp >> 6)));
            output.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp < 0x10000U) {
            output.push_back(static_cast<char>(0xE0U | (cp >> 12)));
            output.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            output.push_back(static_cast<char>(0xF0U | (cp >> 18)));
            output.push_back(static_cast<char>(0x80U | ((cp >> 12) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
            output.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }
    return output;
}

std::u16string UTF8ToUTF16(std::string_view input) {
    std::u16string output;
    output.reserve(input.size());
    std::size_t index = 0;
    while (index < input.size()) {
        const u32 cp = DecodeUTF8(input, index);
        if (cp <= 0xFFFFU) {
            output.push_back(static_cast<char16_t>(cp));
        } else {
            const u32 adjusted = cp - 0x10000U;
            output.push_back(static_cast<char16_t>(0xD800U + (adjusted >> 10)));
            output.push_back(static_cast<char16_t>(0xDC00U + (adjusted & 0x3FFU)));
        }
    }
    return output;
}

std::u32string UTF8ToUTF32(std::string_view input) {
    std::u32string output;
    output.reserve(input.size());
    std::size_t index = 0;
    while (index < input.size()) {
        output.push_back(static_cast<char32_t>(DecodeUTF8(input, index)));
    }
    return output;
}

#ifdef _WIN32
static std::wstring CPToUTF16(u32 code_page, std::string_view input) {
    const auto size =
        MultiByteToWideChar(code_page, 0, input.data(), static_cast<int>(input.size()), nullptr, 0);

    if (size == 0) {
        return {};
    }

    std::wstring output(size, L'\0');

    if (size != MultiByteToWideChar(code_page, 0, input.data(), static_cast<int>(input.size()),
                                    &output[0], static_cast<int>(output.size()))) {
        output.clear();
    }

    return output;
}

std::string UTF16ToUTF8(std::wstring_view input) {
    const auto size = WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (size == 0) {
        return {};
    }

    std::string output(size, '\0');

    if (size != WideCharToMultiByte(CP_UTF8, 0, input.data(), static_cast<int>(input.size()),
                                    &output[0], static_cast<int>(output.size()), nullptr,
                                    nullptr)) {
        output.clear();
    }

    return output;
}

std::wstring UTF8ToUTF16W(std::string_view input) {
    return CPToUTF16(CP_UTF8, input);
}

#endif

std::u16string U16StringFromBuffer(const u16* input, std::size_t length) {
    return std::u16string(reinterpret_cast<const char16_t*>(input), length);
}

std::string StringFromFixedZeroTerminatedBuffer(std::string_view buffer, std::size_t max_len) {
    std::size_t len = 0;
    while (len < buffer.length() && len < max_len && buffer[len] != '\0') {
        ++len;
    }
    return std::string(buffer.begin(), buffer.begin() + len);
}

std::u16string UTF16StringFromFixedZeroTerminatedBuffer(std::u16string_view buffer,
                                                        std::size_t max_len) {
    std::size_t len = 0;
    while (len < buffer.length() && len < max_len && buffer[len] != '\0') {
        ++len;
    }
    return std::u16string(buffer.begin(), buffer.begin() + len);
}

} // namespace Common
