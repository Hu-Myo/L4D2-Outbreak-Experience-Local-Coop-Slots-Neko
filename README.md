[한국어 안내](README.ko.md)

# L4D2 Outbreak Experience Local Co-op Slots (Built with Neko)

Set the survivor limit in a Left 4 Dead 2 co-op campaign you host. The in-game Neko menu supports four to eight survivors. Start the campaign from the optional Extended Lobby Slots plugin to use a lobby limit of two through eight.

**[Download 0.1.15-test](https://github.com/Hu-Myo/L4D2-Outbreak-Experience-Local-Coop-Slots-Neko/releases/tag/v0.1.15-test)**

The Windows plugin supports Steam build `26770911` and the previous verified build. It can also load after an update changes the file hashes if the game functions, object layouts, and hook sites it uses match build `26770911`.

> **Supported use and account restrictions**  
> This add-on supports local co-op campaigns you host. Follow the rules of the game and any server you use.  
> This DLL modifies the game at runtime. Use it at your discretion and be aware that game or server restrictions and account bans are possible. To the extent permitted by law, the author accepts no responsibility for such penalties.

[Responsibility for original and modified versions](RESPONSIBILITY.md)

## Install and use

1. Install [NekoShaders & L4N](https://steamcommunity.com/sharedfiles/filedetails/?id=3558049615) using the author's instructions. Use Left4Neko 2.51.0 with a supported Windows game build.
2. Close the game. Extract the release ZIP at the game root so the plugin is at `bin/neko/plugins/NekoLocalCoopSlots.dll`. Back up any existing copy before replacing it.
3. Host a local co-op campaign. After the map loads, enter `l4n_menu` in the game console. Open **L4N Plugins**, select **Local Co-op Player Count**, and choose four to eight survivors. The Korean menu label is **로컬 협동 인원수**.

### Extended lobbies

With Extended Lobby Slots installed, create a co-op lobby with **Local Server** and **Friends Only** or **Private** access. Turn on **Extended Lobby** in the campaign settings, then use the lobby's **+** and **−** buttons as the host to set the capacity from 2 to 8 players before starting the game.

Extended Lobby Slots provides the lobby controls and loading-screen roster. When both plugins are installed, Local Co-op Slots applies the host's lobby capacity and assigned survivors in the map. Direct character picks get priority. Random picks use available survivors from the campaign's cast first and draw from the other cast after those roles are filled.

The standard in-game menu works with Local Co-op Slots alone. If you used an earlier combined DLL, replace it with this version before installing the separate companion plugin. [Extended Lobby Slots](https://github.com/Hu-Myo/L4D2-Outbreak-Experience-Extended-Lobby-Slots-Neko)

### Optional teammate HUD

Install the [Extra Survivor HUD](https://github.com/Hu-Myo/L4D2-Outbreak-Experience-HUD-Neko/blob/main/README.md) alongside this plugin to show cards for additional teammates.

## Campaign behavior

- The selected limit carries over to later chapters. Bots fill empty survivor slots. Lowering the limit removes spare bots and protects seats occupied by players or reserved for idle players.
- Additional bots use survivors from the other cast. The Passing retains its scripted survivor appearances, and credits use the corrected names for added L4D2 survivors in L4D1 campaigns.
- In a locally hosted campaign, select your survivor from all chat or team chat using `!n` Nick, `!r` Rochelle, `!c` Coach, `!e` Ellis, `!b` Bill, `!z` Zoey, `!f` Francis, or `!l` Louis. If that role is occupied, your current survivor slot takes on the requested appearance and dialogue while keeping your equipment and health.

The in-game menu is available to the local host. The runtime log is `left4dead2/neko/local_coop_slots.log`.

## Build and verify

Place the Neko SDK header at `sdk/l4n_plugin.h` following the [SDK instructions](sdk/README.md). From an x86 Native Tools Command Prompt for Visual Studio 2022, run `build.cmd`. The output is `build/NekoLocalCoopSlots.dll`.

Run `tests\verify.cmd "<Left 4 Dead 2>"` from the same prompt to verify compatibility against the reference game build and exercise survivor assignment.
