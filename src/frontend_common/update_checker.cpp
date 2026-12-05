// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <algorithm>
#include <cctype>
#include <functional>
#include <utility>

#include "common/logging.h"
#include "common/scm_rev.h"
#include "frontend_common/update_checker.h"
#include "frontend_common/update_installer.h"

namespace UpdateChecker {

std::optional<Channel> ChannelOfTag(std::string_view tag) {
    if (ParseDailyTag(tag)) {
        return Channel::Daily;
    }
    const auto version = ParseTag(tag);
    if (!version) {
        return std::nullopt;
    }
    return version->rc == 0 ? Channel::Stable : Channel::ReleaseCandidate;
}

std::string_view BuildTag() {
    if (ParseTag(Common::g_build_version)) {
        return Common::g_build_version;
    }
    // A daily build is not a release build: its tag is in the build id, not the version.
    if (ParseDailyTag(Common::g_build_id)) {
        return Common::g_build_id;
    }
    return {};
}

std::optional<Channel> BuildChannel() {
    return ChannelOfTag(BuildTag());
}

Failure ClassifyFailure(int status) {
    if (status == 403 || status == 429) {
        return Failure::RateLimited;
    }
    return status >= 400 ? Failure::Http : Failure::Network;
}

bool IsChannelSwitch(std::string_view current_tag, std::string_view tag) {
    return ParseDailyTag(current_tag).has_value() != ParseDailyTag(tag).has_value();
}

namespace {

template <typename Rank>
std::vector<std::string> SortTagNames(std::vector<std::pair<Rank, std::string>>& candidates) {
    std::ranges::stable_sort(candidates, std::greater{}, &std::pair<Rank, std::string>::first);
    std::vector<std::string> ranked;
    ranked.reserve(candidates.size());
    for (auto& candidate : candidates) {
        ranked.push_back(std::move(candidate.second));
    }
    return ranked;
}

std::vector<std::string> RankDailyUpdates(std::span<const Common::Net::Tag> tags,
                                         std::optional<u32> current_date,
                                         std::string_view current_commit) {
    std::vector<std::pair<u32, std::string>> candidates;
    for (const auto& tag : tags) {
        const auto date = ParseDailyTag(tag.name);
        if (!date) {
            continue;
        }
        // A rebuild requires a known commit on each side.
        const bool rebuilt =
            !tag.commit.empty() && !current_commit.empty() && tag.commit != current_commit;
        if (current_date && (*date < *current_date || (*date == *current_date && !rebuilt))) {
            continue;
        }
        candidates.emplace_back(*date, tag.name);
    }
    return SortTagNames(candidates);
}

std::vector<std::string> RankVersionUpdates(std::span<const Common::Net::Tag> tags,
                                            std::optional<Version> current_version,
                                            Channel channel) {
    std::vector<std::pair<Version, std::string>> candidates;
    for (const auto& tag : tags) {
        const auto version = ParseTag(tag.name);
        if (!version || (current_version && *version <= *current_version)) {
            continue;
        }
        if (channel == Channel::Stable && version->rc != 0) {
            continue;
        }
        candidates.emplace_back(*version, tag.name);
    }
    return SortTagNames(candidates);
}

bool HasAsset(const Common::Net::Release& release, std::string_view platform,
              Common::Net::LinuxPackage package) {
    return platform.empty() ||
           SelectVerifiedAsset(release, platform, package, /*require_sha256=*/false).has_value();
}

} // namespace

bool IsHttpsUrl(std::string_view url) {
    constexpr std::string_view scheme = "https://";
    if (url.size() <= scheme.size()) {
        return false;
    }
    for (std::size_t i = 0; i < scheme.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(url[i])) !=
            static_cast<unsigned char>(scheme[i])) {
            return false;
        }
    }
    for (const char ch : url) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte <= 0x20u || byte >= 0x7Fu) {
            return false;
        }
    }
    const std::string_view remainder = url.substr(scheme.size());
    const std::size_t authority_end = remainder.find_first_of("/?#");
    const std::string_view authority = remainder.substr(0, authority_end);
    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        return false;
    }
    return true;
}

std::optional<Common::Net::Asset> SelectVerifiedAsset(const Common::Net::Release& release,
                                                      std::string_view platform,
                                                      Common::Net::LinuxPackage package,
                                                      bool require_sha256) {
    for (auto asset : release.GetPlatformAssets(platform, package)) {
        if (!IsHttpsUrl(asset.url) || asset.path.empty() || asset.path.front() != '/') {
            continue;
        }
        if (require_sha256 && !UpdateInstaller::IsValidSha256Hex(asset.sha256)) {
            continue;
        }
        return asset;
    }
    return std::nullopt;
}

std::vector<std::string> RankUpdates(std::span<const Common::Net::Tag> tags,
                                     std::string_view current_tag, std::string_view current_commit,
                                     Channel channel) {
    if (!ChannelOfTag(current_tag)) {
        return {};
    }
    if (channel == Channel::Daily) {
        return RankDailyUpdates(tags, ParseDailyTag(current_tag), current_commit);
    }
    return RankVersionUpdates(tags, ParseTag(current_tag), channel);
}

std::optional<Common::Net::Release> SelectUpdate(std::span<const Common::Net::Release> releases,
                                                 std::string_view current_tag,
                                                 std::string_view current_commit, Channel channel,
                                                 std::string_view platform,
                                                 Common::Net::LinuxPackage package) {
    std::vector<Common::Net::Tag> tags;
    for (const auto& release : releases) {
        tags.push_back({.name = release.tag, .commit = release.commit});
    }
    for (const auto& name : RankUpdates(tags, current_tag, current_commit, channel)) {
        const auto release = std::ranges::find(releases, name, &Common::Net::Release::tag);
        if (HasAsset(*release, platform, package)) {
            return *release;
        }
    }
    return std::nullopt;
}

CheckResult Check(Channel channel) {
    const auto current_tag = BuildTag();
    if (current_tag.empty()) {
        return {.failure = Failure::NotReleaseBuild};
    }

    const auto tags = Common::Net::GetTags(channel == Channel::Daily ? "daily-" : "v");
    if (!tags.ok) {
        LOG_WARNING(Frontend, "Update check failed with status {}", tags.status);
        return {.failure = ClassifyFailure(tags.status), .status = tags.status};
    }

    // Each candidate costs a request against GitHub's unauthenticated rate limit, so only the few
    // best are tried; one is skipped when its release is gone or lacks this platform's asset.
    constexpr std::size_t max_candidates = 3;
    const auto candidates = RankUpdates(tags.tags, current_tag, Common::g_scm_rev, channel);
    for (std::size_t i = 0; i < std::min(candidates.size(), max_candidates); ++i) {
        const auto result = Common::Net::GetRelease(candidates[i]);
        if (!result.ok) {
            if (result.status == 404) {
                continue;
            }
            LOG_WARNING(Frontend, "Update check failed with status {}", result.status);
            return {.failure = ClassifyFailure(result.status), .status = result.status};
        }
        if (result.release && HasAsset(*result.release, Common::g_build_release_platform,
                                       Common::Net::CurrentLinuxPackage())) {
            LOG_INFO(Frontend, "Received update {}", result.release->title);
            return {.update = result.release};
        }
    }
    return {};
}

} // namespace UpdateChecker
