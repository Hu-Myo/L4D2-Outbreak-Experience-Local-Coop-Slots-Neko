#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace coop_slots {

inline constexpr std::size_t kLobbyAvatarCount = 8;

constexpr bool IsLobbyAvatar(int identity) noexcept {
    return identity >= 0 && identity < static_cast<int>(kLobbyAvatarCount);
}

constexpr int ChatAvatar(std::string_view text) noexcept {
    const auto start = text.find_first_not_of(" \t");
    if (start == std::string_view::npos) return -1;
    const auto end = text.find_last_not_of(" \t");
    if (end - start != 1 || text[start] != '!') return -1;
    char key = text[end];
    if (key >= 'A' && key <= 'Z') key = static_cast<char>(key + ('a' - 'A'));
    const auto identity = std::string_view{"nrcebzfl"}.find(key);
    return identity == std::string_view::npos ? -1 : static_cast<int>(identity);
}

static_assert(ChatAvatar("!z") == 5 && ChatAvatar(" !N ") == 0);
static_assert(ChatAvatar("!zz") == -1 && ChatAvatar("hello !n") == -1);

constexpr int CampaignLobbyAvatar(int survivorSet, int canonicalIdentity) noexcept {
    if (!IsLobbyAvatar(canonicalIdentity)) return -1;
    // The server stores the L4D1 campaign cast in 0..3. The extra-survivor
    // plugin uses 4..7 for L4D2 guests in those campaigns.
    constexpr int firstGame[]{4, 5, 6, 7, 0, 1, 3, 2};
    if (survivorSet == 1) return firstGame[canonicalIdentity];
    return survivorSet == 2 ? canonicalIdentity : -1;
}

constexpr int CanonicalLobbyAvatar(int survivorSet, int campaignIdentity) noexcept {
    if (!IsLobbyAvatar(campaignIdentity)) return -1;
    for (int identity = 0; IsLobbyAvatar(identity); ++identity) {
        if (CampaignLobbyAvatar(survivorSet, identity) == campaignIdentity) return identity;
    }
    return -1;
}

static_assert(CanonicalLobbyAvatar(1, 3) == 6 && CanonicalLobbyAvatar(1, 2) == 7);

struct LoadingRoster {
    std::array<int, kLobbyAvatarCount> identities{};
    int count = 0;
};

constexpr LoadingRoster PlanLoadingRoster(int survivorSet, int slots, unsigned chosen,
                                           unsigned stockPlayers) noexcept {
    LoadingRoster roster;
    if ((survivorSet != 1 && survivorSet != 2) || slots < 2 ||
        slots > static_cast<int>(roster.identities.size())) return roster;
    const std::array<int, kLobbyAvatarCount> order = survivorSet == 1
        ? std::array<int, kLobbyAvatarCount>{4, 5, 7, 6, 0, 1, 2, 3}
        : std::array<int, kLobbyAvatarCount>{0, 1, 2, 3, 4, 5, 6, 7};

    unsigned defaultCast = 0xffu;
    if (slots <= 4) {
        defaultCast = 0;
        for (int slot = 0; slot < slots; ++slot) defaultCast |= 1u << order[slot];
        const unsigned selected = (chosen | stockPlayers) & 0xffu;
        int replacements = 0;
        for (unsigned moved = selected & ~defaultCast; moved; moved &= moved - 1) ++replacements;
        // Selections outside the starting cast replace the earliest unclaimed seats.
        for (int slot = 0; slot < slots && replacements; ++slot) {
            const auto seat = 1u << order[slot];
            if (selected & seat) continue;
            defaultCast &= ~seat;
            --replacements;
        }
    }
    unsigned included = 0;
    int remaining = slots;
    // Reserve a row for chosen characters and for players already named by the poster.
    for (const unsigned candidates : {chosen, stockPlayers, defaultCast}) {
        for (const int identity : order) {
            const auto bit = 1u << identity;
            if (remaining == 0 || !(candidates & bit) || (included & bit)) continue;
            included |= bit;
            --remaining;
        }
    }
    for (const int identity : order) {
        if (included & (1u << identity)) roster.identities[roster.count++] = identity;
    }
    return roster;
}

struct LobbyAvatarSeat {
    int identity = -1;
    int requested = -1;
    bool freeBot = false;
};

struct LobbyAvatarPlan {
    std::array<int, kLobbyAvatarCount> identities{};
    std::uint32_t honored = 0;
    bool valid = false;
};

constexpr LobbyAvatarPlan PlanLobbyAvatars(
    const std::array<LobbyAvatarSeat, kLobbyAvatarCount>& seats, std::size_t count) noexcept {
    LobbyAvatarPlan plan;
    if (count > seats.size()) return plan;

    std::array<bool, kLobbyAvatarCount> accepted{};
    for (std::size_t index = 0; index < count; ++index) {
        const auto& seat = seats[index];
        if (!IsLobbyAvatar(seat.identity)) return plan;
        plan.identities[index] = seat.identity;
        if (seat.freeBot || !IsLobbyAvatar(seat.requested)) continue;

        accepted[index] = true;
        // Prefer an occupant who already has the requested identity, then
        // preserve the order of the selected participants for duplicate picks.
        for (std::size_t other = 0; other < count; ++other) {
            if (other == index || seats[other].freeBot || seats[other].requested != seat.requested) continue;
            const bool alreadyMatched = seat.requested == seat.identity;
            const bool otherMatched = seat.requested == seats[other].identity;
            if (otherMatched != alreadyMatched ? otherMatched : other < index) accepted[index] = false;
        }
    }

    // A choice can displace a free bot or a participant who will move. An
    // idle player's bot and a participant without a selection keep their role.
    bool discarded;
    do {
        discarded = false;
        for (std::size_t index = 0; index < count; ++index) {
            if (!accepted[index] || seats[index].identity == seats[index].requested) continue;
            for (std::size_t other = 0; other < count; ++other) {
                if (other == index || seats[other].freeBot || accepted[other] ||
                    seats[other].identity != seats[index].requested) continue;
                accepted[index] = false;
                discarded = true;
                break;
            }
        }
    } while (discarded);

    std::uint32_t occupied = 0;
    std::uint32_t requested = 0;
    std::uint32_t vacated = 0;
    for (std::size_t index = 0; index < count; ++index) {
        if (seats[index].freeBot) continue;
        if (accepted[index]) {
            plan.honored |= 1u << index;
            plan.identities[index] = seats[index].requested;
            if (plan.identities[index] != seats[index].identity) {
                requested |= 1u << plan.identities[index];
                vacated |= 1u << seats[index].identity;
            }
        }
        occupied |= 1u << plan.identities[index];
    }
    for (std::size_t index = 0; index < count; ++index) {
        if (seats[index].freeBot && !(requested & (1u << seats[index].identity)))
            occupied |= 1u << seats[index].identity;
    }
    for (std::size_t index = 0; index < count; ++index) {
        if (!seats[index].freeBot || !(requested & (1u << seats[index].identity))) continue;
        int destination = 0;
        const auto vacant = ((vacated & ~occupied) != 0 ? vacated : 0xFFu) & ~occupied;
        while (IsLobbyAvatar(destination) && !(vacant & (1u << destination))) ++destination;
        if (!IsLobbyAvatar(destination)) return plan;
        plan.identities[index] = destination;
        occupied |= 1u << destination;
    }
    plan.valid = true;
    return plan;
}

}  // namespace coop_slots
