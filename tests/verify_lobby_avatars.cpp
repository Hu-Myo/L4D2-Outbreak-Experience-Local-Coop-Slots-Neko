#include "../lobby_avatar_plan.hpp"
#include "../survivor_selection.hpp"

#include <cassert>
#include <cstdio>

int main() {
    using namespace coop_slots;
    constexpr int firstGame[]{4, 5, 6, 7, 0, 1, 3, 2};
    for (int identity = 0; identity < 8; ++identity) {
        assert(CampaignLobbyAvatar(1, identity) == firstGame[identity]);
        assert(CampaignLobbyAvatar(2, identity) == identity);
    }
    assert(CampaignLobbyAvatar(0, 0) == -1);
    assert(CampaignLobbyAvatar(2, 8) == -1);

    for (int count = 2; count <= 8; ++count) {
        const auto loading = PlanLoadingRoster(2, count, 1u << 5, 0);
        assert(loading.count == count);
        unsigned shown = 0;
        for (int row = 0; row < loading.count; ++row) {
            const auto bit = 1u << loading.identities[row];
            assert(!(shown & bit));
            shown |= bit;
        }
        assert(shown & (1u << 5));
    }
    const auto pair = PlanLoadingRoster(2, 2, 1u << 5, 0);
    assert(pair.identities[0] == 1 && pair.identities[1] == 5);
    const auto twoSelected = PlanLoadingRoster(2, 2, 1u << 5, 1u << 3);
    assert(twoSelected.identities[0] == 3 && twoSelected.identities[1] == 5);
    const auto standard = PlanLoadingRoster(2, 4, 0, 0);
    assert(standard.count == 4 && standard.identities[0] == 0 && standard.identities[3] == 3);
    const auto selected = PlanLoadingRoster(2, 4, (1u << 0) | (1u << 5), 0);
    assert(selected.count == 4 && selected.identities[0] == 0 && selected.identities[1] == 2 &&
           selected.identities[2] == 3 && selected.identities[3] == 5);
    const auto firstGameLoading = PlanLoadingRoster(1, 3, 1u << 0, 0);
    assert(firstGameLoading.count == 3 && firstGameLoading.identities[0] == 5 &&
           firstGameLoading.identities[1] == 7 && firstGameLoading.identities[2] == 0);
    assert(PlanLoadingRoster(2, 9, 0, 0).count == 0);

    std::array<LobbyAvatarSeat, kLobbyAvatarCount> seats{{
        {0, 4, false}, {1, -1, true}, {2, -1, true}, {3, -1, true}
    }};
    auto plan = PlanLobbyAvatars(seats, 4);
    assert(plan.valid && plan.honored == 1 && plan.identities[0] == 4);
    assert(plan.identities[1] == 1 && plan.identities[2] == 2 && plan.identities[3] == 3);

    // The same request can use a two-member team or exchange a full roster's free bot.
    plan = PlanLobbyAvatars(seats, 2);
    assert(plan.valid && plan.honored == 1 && plan.identities[0] == 4);
    seats[4] = {4, -1, true};
    seats[5] = {5, -1, true};
    seats[6] = {6, -1, true};
    seats[7] = {7, -1, true};
    plan = PlanLobbyAvatars(seats, 8);
    assert(plan.valid && plan.honored == 1 && plan.identities[0] == 4 && plan.identities[4] == 0);
    for (std::size_t index = 1; index < 8; ++index)
        if (index != 4) assert(plan.identities[index] == seats[index].identity);

    // Two choices and a free bot can take part in one exchange.
    seats[4] = {4, 7, false};
    plan = PlanLobbyAvatars(seats, 8);
    assert(plan.valid && plan.honored == 0x11);
    assert(plan.identities[0] == 4 && plan.identities[4] == 7 && plan.identities[7] == 0);

    // Rotating the third selected player must not require an extra chair.
    seats[7] = {7, 0, false};
    plan = PlanLobbyAvatars(seats, 8);
    assert(plan.valid && plan.honored == 0x91);
    assert(plan.identities[0] == 4 && plan.identities[4] == 7 && plan.identities[7] == 0);

    // An idle-owned bot or a nonparticipant blocks any dependent changes.
    seats[7].requested = -1;
    plan = PlanLobbyAvatars(seats, 8);
    assert(plan.valid && plan.honored == 0);
    assert(plan.identities[0] == 0 && plan.identities[4] == 4 && plan.identities[7] == 7);

    // Duplicate picks favor the player who already has that character.
    seats[4].requested = 4;
    plan = PlanLobbyAvatars(seats, 8);
    assert(plan.valid && plan.honored == 0x10 && plan.identities[0] == 0);

    // An actor whose stock spawn is still incomplete can be retried later.
    seats[1].identity = 8;
    plan = PlanLobbyAvatars(seats, 8);
    assert(!plan.valid);

    extended_lobby::LaunchAvatars choices;
    choices.players[0] = {10, -1};
    choices.players[1] = {20, -1};
    choices.players[2] = {30, 5};
    choices.count = 3;
    int rolls = 0;
    const auto first = [&rolls](int low, int high) {
        assert(low == 0 && high > 0);
        ++rolls;
        return low;
    };
    assert(extended_lobby::ResolveAvatars(choices, 1, 0, first));
    assert(choices.players[0].assigned == 4 && choices.players[1].assigned == 6 && choices.players[2].assigned == 5);
    assert(choices.players[0].identity == -1 && choices.players[2].identity == 5);
    assert(rolls == 2);
    assert(extended_lobby::ResolveAvatars(choices, 1, 0, first) && rolls == 2);
    const std::array<LobbyAvatarSeat, 8> temporarySeats{{
        {1, CampaignLobbyAvatar(1, choices.players[0].assigned), false},
        {2, CampaignLobbyAvatar(1, choices.players[1].assigned), false},
        {3, CampaignLobbyAvatar(1, choices.players[2].assigned), false}
    }};
    plan = PlanLobbyAvatars(temporarySeats, choices.count);
    assert(plan.valid && plan.honored == 7 && plan.identities[2] == 1);

    // A fifth choice uses the other cast only after all four native identities are held.
    choices.count = 5;
    assert(extended_lobby::ResolveAvatars(choices, 2, 0, first));
    assert(choices.players[2].assigned == 5);
    assert(choices.players[0].assigned == 0 && choices.players[1].assigned == 1 &&
           choices.players[3].assigned == 2 && choices.players[4].assigned == 3);
    choices.players[2].identity = 1;
    choices.survivorSet = 0;
    assert(extended_lobby::ResolveAvatars(choices, 2, 0, first));
    assert(choices.players[0].assigned == 0 && choices.players[1].assigned == 2 && choices.players[2].assigned == 1 &&
           choices.players[3].assigned == 3 && choices.players[4].assigned == 4);

    // A local human already occupying Bill's role is kept in the offline bot fixture.
    assert(extended_lobby::ResolveAvatars(choices, 1, 1u << 4, first));
    assert(choices.players[2].assigned == 1);
    assert(choices.players[0].assigned == 5 && choices.players[1].assigned == 6 &&
           choices.players[3].assigned == 7 && choices.players[4].assigned == 0);
    std::puts("Verified expanded campaign character mapping, open and full rosters, swaps, and occupied roles.");
}
