#pragma once

#include "extended_lobby.hpp"
#include "lobby_avatar_plan.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace extended_lobby {

// Canonical IDs 0-3 are L4D2 and 4-7 are L4D1 on either map.
template <typename RandomInt>
bool ResolveAvatars(LaunchAvatars& roster, int survivorSet, unsigned reserved, RandomInt randomInt) noexcept {
    if ((survivorSet != 1 && survivorSet != 2) || roster.count > roster.players.size() ||
        (reserved & ~0xffu)) return false;
    if (roster.survivorSet == survivorSet) return true;

    auto resolved = roster;
    for (std::size_t index = 0; index < resolved.count; ++index) {
        auto& player = resolved.players[index];
        player.assigned = -1;
        if (!coop_slots::IsLobbyAvatar(player.identity)) continue;
        const unsigned bit = 1u << player.identity;
        if (reserved & bit) continue;
        player.assigned = player.identity;
        reserved |= bit;
    }

    const unsigned localCast = survivorSet == 1 ? 0xf0u : 0x0fu;
    for (std::size_t index = 0; index < resolved.count; ++index) {
        auto& player = resolved.players[index];
        if (coop_slots::IsLobbyAvatar(player.assigned)) continue;
        const unsigned available = 0xffu & ~reserved;
        const unsigned localAvailable = available & localCast;
        const unsigned pool = localAvailable ? localAvailable : available;
        std::array<int, coop_slots::kLobbyAvatarCount> candidates{};
        int count = 0;
        for (int identity = 0; coop_slots::IsLobbyAvatar(identity); ++identity) {
            if (pool & (1u << identity)) candidates[count++] = identity;
        }
        if (!count) return false;
        const int picked = count == 1 ? 0 : randomInt(0, count - 1);
        if (picked < 0 || picked >= count) return false;
        player.assigned = candidates[picked];
        reserved |= 1u << player.assigned;
    }
    resolved.survivorSet = survivorSet;
    roster = resolved;
    return true;
}

#ifdef _WIN32
inline bool ResolveLaunchAvatars(LaunchAvatars& roster, int survivorSet, unsigned reserved = 0) noexcept {
    using EngineRandomInt = int (__cdecl*)(int, int);
    const auto library = GetModuleHandleW(L"vstdlib.dll");
#pragma warning(suppress : 4191)
    const auto randomInt = library ? reinterpret_cast<EngineRandomInt>(GetProcAddress(library, "RandomInt")) : nullptr;
    return ResolveAvatars(roster, survivorSet, reserved, [randomInt](int low, int high) noexcept {
        return randomInt ? randomInt(low, high) : -1;
    });
}
#endif

} // namespace extended_lobby
