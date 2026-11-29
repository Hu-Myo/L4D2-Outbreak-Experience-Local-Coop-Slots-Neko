#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace extended_lobby {

struct LaunchAvatar {
    std::uint64_t xuid = 0;
    int identity = -1;
    int appearance = -1;
    int assigned = -1;
};

struct LaunchAvatars {
    std::array<LaunchAvatar, 8> players{};
    std::size_t count = 0;
    int survivorSet = 0;
};

struct LaunchOptions {
    int slots = 0;
    LaunchAvatars avatars;
};

using LobbyLog = void (*)(const char*) noexcept;
bool InstallExtendedLobby(LobbyLog log) noexcept;
bool ConsumeLaunchOptions(LaunchOptions& options) noexcept;
bool PreviewLaunchAvatars(int survivorSet, LaunchAvatars& out) noexcept;
void ReportLoadingRoster(int count) noexcept;

} // namespace extended_lobby
