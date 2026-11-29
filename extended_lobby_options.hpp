#pragma once

#include <cstdint>
#include <cstring>

namespace coop_slots {

inline constexpr int kMinLobbySlots = 2;
inline constexpr int kDefaultLobbySlots = 4;
inline constexpr int kMaxLobbySlots = 8;

inline int AvatarIdentity(const char* name) noexcept {
    constexpr const char* avatars[] = {
        "gambler", "producer", "coach", "mechanic", "namvet", "teengirl", "biker", "manager"
    };
    if (!name) return -1;
    for (int identity = 0; identity < kMaxLobbySlots; ++identity) {
        if (std::strcmp(name, avatars[identity]) == 0) return identity;
    }
    return -1;
}

inline bool ValidLobbySlots(int slots) noexcept {
    return slots >= kMinLobbySlots && slots <= kMaxLobbySlots;
}

enum class LobbyCommandKind { Other, Toggle, Resize };

struct LobbyCommand {
    LobbyCommandKind kind = LobbyCommandKind::Other;
    int delta = 0;
};

inline LobbyCommand ReadLobbyCommand(const char* command) noexcept {
    if (!command) return {};
    if (std::strcmp(command, "ExtendedLobbyToggle") == 0)
        return {LobbyCommandKind::Toggle, 0};

    if (std::strcmp(command, "ExtendedLobbyIncrease") == 0)
        return {LobbyCommandKind::Resize, 1};
    if (std::strcmp(command, "ExtendedLobbyDecrease") == 0)
        return {LobbyCommandKind::Resize, -1};
    return {};
}

enum class LobbyResize { Ready, Unchanged, Disabled, Occupied, Invalid };

inline LobbyResize CheckLobbyResize(std::uint64_t optedInLobby, std::uint64_t activeLobby,
                                    int currentLimit, int humans, int requested) noexcept {
    if (!optedInLobby || optedInLobby != activeLobby) return LobbyResize::Disabled;
    if (!ValidLobbySlots(currentLimit) || !ValidLobbySlots(requested) ||
        humans < 1 || humans > currentLimit) return LobbyResize::Invalid;
    if (requested < humans) return LobbyResize::Occupied;
    if (requested == currentLimit) return LobbyResize::Unchanged;
    return LobbyResize::Ready;
}

inline int StartingLobbySlots(int settingsSlots, int engineSlots, int fallback) noexcept {
    if (settingsSlots > kDefaultLobbySlots && ValidLobbySlots(settingsSlots)) return settingsSlots;
    if (engineSlots > kDefaultLobbySlots && ValidLobbySlots(engineSlots)) return engineSlots;
    return fallback;
}

} // namespace coop_slots
