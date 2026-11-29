#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

#pragma warning(push)
#pragma warning(disable : 4100)
#include "l4n_plugin.h"
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>

#include "game_build.hpp"
#include "game_abi.hpp"
#include "game_abi_anchors.hpp"
#include "bot_test_api.hpp"
#include "extended_lobby.hpp"
#include "extended_lobby_options.hpp"
#include "survivor_selection.hpp"

#if !defined(_M_IX86)
#error Use the x86 toolchain for the Source game server modules.
#endif

namespace {

constexpr int kStockLimit = coop_slots::kDefaultLobbySlots;
constexpr int kLargestLimit = coop_slots::kMaxLobbySlots;
constexpr int kSurvivorTeam = 2;
constexpr int kPassingNpcTeam = 4;
constexpr char kPluginVersion[] = "0.1.15-test";
constexpr char kCvarHash[] = "37d0c98ddfe7fa199d741dfc24526eb435f71f66d2d0e3d0500c4c1be33cb6c5";

// Instance layouts shared by the verified game builds.
constexpr std::size_t kServerState = 4;
constexpr std::size_t kMaxClients = 0x104;
constexpr std::size_t kDedicated = 0x128;
constexpr std::size_t kServerSlots = 0x180;
constexpr std::size_t kConVarParent = 0x1C;
constexpr std::size_t kConVarString = 0x24;
constexpr std::size_t kConVarInt = 0x30;
constexpr std::size_t kConVarHasMax = 0x3C;
constexpr std::size_t kConVarMax = 0x40;
constexpr std::size_t kPlayerEdict = 0x28;
constexpr std::size_t kPlayerState = 0x1F70;
constexpr std::size_t kPlayerCharacter = 0x2BB4;
constexpr std::size_t kPlayerIdleOwner = 0x4324;

using ActivateFn = void(__thiscall*)(void*, void*, int, int);
using LevelInitFn = bool(__thiscall*)(void*, const char*, const char*, const char*, const char*, bool, bool);
using FrameFn = void(__thiscall*)(void*, bool);
using ShutdownFn = void(__thiscall*)(void*);
using RulesLimitFn = int(__thiscall*)(void*);
using SetIntFn = void(__thiscall*)(void*, int);
using FactoryFn = void*(__cdecl*)(const char*, int*);
using FindVarFn = void*(__thiscall*)(void*, const char*);
using PlayerByIndexFn = void*(__cdecl*)(int);
using AddSurvivorFn = void(__thiscall*)(void*, int);
using CharacterLookupFn = void*(__cdecl*)(int);

std::uint8_t* g_engine = nullptr;
std::uint8_t* g_server = nullptr;
const coop_slots::GameBuild* g_build = nullptr;
bool g_structuralServer = false;
FactoryFn g_cvarFactory = nullptr;
void* g_playerInfoManager = nullptr;
std::atomic<void*> g_activeRules{nullptr};
std::atomic<int> g_effective{4};
std::atomic<unsigned> g_menuContext{0};  // Upper bits identify the hosted map, low byte holds its maximum.
std::atomic<unsigned> g_request{0};
std::atomic<bool> g_reduceBlocked{false};
std::atomic<int> g_lastMenuVisibility{-1};
std::atomic<bool> g_starting{false};
std::atomic<unsigned> g_creditsCharacters{0};
std::uint8_t* g_creditsClient = nullptr;
bool g_creditsAttempted = false;

struct MapState {
    void* rules = nullptr;
    int originalServerSlots = 0;
    bool ownsServerSlots = false;
    int highest = 0;
    int survivorSet = 0;
    int reducingTo = 0;
    bool reducingForChapter = false;
    ULONGLONG reduceDeadline = 0;
    ULONGLONG nextCheck = 0;
    ULONGLONG nextSmallRosterCheck = 0;
    unsigned checksLeft = 0;
    ULONGLONG nextAvatarCheck = 0;
    ULONGLONG avatarDeadline = 0;
    unsigned resolvedAvatars = 0;
    coop_slots::BotTestFixture botFixture;
    extended_lobby::LaunchAvatars botAvatars;
};

MapState g_map;
extended_lobby::LaunchAvatars g_sessionAvatars;
void* g_survivorLimit = nullptr;
int g_sessionLimit = kStockLimit;
bool g_smallLobbyLaunch = false;
bool g_playableLevel = false;
bool g_waitForActivation = false;
unsigned g_mapEpoch = 0;
bool g_passingInstalled = false;
bool g_passingCoop = false;
thread_local bool g_spawningPassingNpc = false;

struct ChatRequest {
    int userId = 0;
    int avatar = -1;
    unsigned epoch = 0;
};

SRWLOCK g_chatLock = SRWLOCK_INIT;
std::array<ChatRequest, kLargestLimit> g_chatRequests{};
std::atomic<bool> g_chatPending{false};
void* g_chatEvents = nullptr;
bool g_chatListening = false;

void StartChatForMap();
void StopChatForMap();

template <typename T>
T Read(const void* base, std::size_t offset) {
    T result;
    std::memcpy(&result, static_cast<const std::uint8_t*>(base) + offset, sizeof(T));
    return result;
}

template <typename T>
void Write(void* base, std::size_t offset, T value) {
    std::memcpy(static_cast<std::uint8_t*>(base) + offset, &value, sizeof(T));
}

template <typename T>
T Method(const void* object, std::size_t slot) {
    return reinterpret_cast<T>((*static_cast<void* const* const*>(object))[slot]);
}

void Log(const char* format, ...) {
    wchar_t path[MAX_PATH];
    const auto length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    auto* slash = std::wcsrchr(path, L'\\');
    if (!slash || wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path),
                          L"left4dead2\\neko\\local_coop_slots.log") != 0) return;

    FILE* file = nullptr;
    if (_wfopen_s(&file, path, L"a") != 0) return;
    SYSTEMTIME now;
    GetLocalTime(&now);
    std::fprintf(file, "%04u-%02u-%02u %02u:%02u:%02u [%s] ",
                 now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, kPluginVersion);
    va_list args;
    va_start(args, format);
    std::vfprintf(file, format, args);
    va_end(args);
    std::fputc('\n', file);
    std::fclose(file);
}

bool FileDigest(HMODULE module, coop_slots::Sha256& digest) {
    wchar_t path[MAX_PATH];
    const auto length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH) return false;

    FILE* file = nullptr;
    if (_wfopen_s(&file, path, L"rb") != 0) return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    std::array<UCHAR, 64 * 1024> buffer;
    while (ok) {
        const auto size = std::fread(buffer.data(), 1, buffer.size(), file);
        if (!size) break;
        ok = BCryptHashData(hash, buffer.data(), static_cast<ULONG>(size), 0) == 0;
    }
    ok = ok && !std::ferror(file) &&
         BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    std::fclose(file);

    return ok;
}

bool MatchesHash(HMODULE module, const char* expected) {
    coop_slots::Sha256 digest{};
    return FileDigest(module, digest) && coop_slots::DigestMatches(digest, expected);
}

// L4D1 campaigns use 0–3 for their original cast. This plugin puts their
// L4D2 guests in 4–7, which the stock credits interpret as the L4D1 cast.
constexpr int CreditsGuestIndex(int character, unsigned guests) noexcept {
    if (character < kStockLimit || character >= kLargestLimit) return -1;
    const int guest = character - kStockLimit;
    return (guests & (1u << guest)) ? guest : -1;
}

static_assert(CreditsGuestIndex(4, 0b0001) == 0 && CreditsGuestIndex(7, 0b1000) == 3);
static_assert(CreditsGuestIndex(4, 0b1000) == -1 && CreditsGuestIndex(6, 0) == -1);
static_assert(CreditsGuestIndex(-1, 15) == -1 && CreditsGuestIndex(0, 15) == -1 &&
              CreditsGuestIndex(3, 15) == -1 && CreditsGuestIndex(8, 15) == -1);

using CreditNameFn = const char* (__cdecl*)(int);
using CreditCharacterFn = int (__cdecl*)(int);

int __cdecl ResolveCreditsCharacter(int character) {
    const int guest = CreditsGuestIndex(character, g_creditsCharacters.load());
    return guest >= 0 ? guest : reinterpret_cast<CreditCharacterFn>(g_creditsClient + g_build->credits.character)(character);
}

const char* __cdecl ResolveCreditsName(int character) {
    constexpr const char* tokens[]{"#L4D360UI_Gambler", "#L4D360UI_Producer", "#L4D360UI_Coach", "#L4D360UI_Mechanic"};
    const int guest = CreditsGuestIndex(character, g_creditsCharacters.load());
    return guest >= 0 ? tokens[guest] : reinterpret_cast<CreditNameFn>(g_creditsClient + g_build->credits.nameToken)(character);
}

const char* __cdecl ResolveCreditsFallbackName(int character) {
    constexpr const char* names[]{"Nick", "Rochelle", "Coach", "Ellis"};
    const int guest = CreditsGuestIndex(character, g_creditsCharacters.load());
    return guest >= 0 ? names[guest] : reinterpret_cast<CreditNameFn>(g_creditsClient + g_build->credits.fallbackName)(character);
}

bool WriteRelativeCall(std::uint8_t* module, std::size_t call, std::uintptr_t target) {
    auto* const operand = module + call + 1;
    DWORD protection;
    if (!VirtualProtect(operand, sizeof(std::uint32_t), PAGE_EXECUTE_READWRITE, &protection)) return false;
    const auto displacement = static_cast<std::uint32_t>(target - reinterpret_cast<std::uintptr_t>(operand + 4));
    Write(operand, 0, displacement);
    DWORD ignored;
    VirtualProtect(operand, sizeof(displacement), protection, &ignored);
    FlushInstructionCache(GetCurrentProcess(), operand, sizeof(displacement));
    return true;
}

struct RelativeCall {
    std::size_t offset;
    std::size_t original;
    std::uintptr_t replacement;
};

template <std::size_t Count>
bool InstallRelativeCalls(std::uint8_t* module, const RelativeCall (&calls)[Count]) {
    for (const auto& call : calls) {
        const auto expected = static_cast<std::uint32_t>(call.original - (call.offset + 5));
        if (module[call.offset] != 0xE8 || Read<std::uint32_t>(module, call.offset + 1) != expected) return false;
    }

    for (std::size_t i = 0; i < Count; ++i) {
        if (WriteRelativeCall(module, calls[i].offset, calls[i].replacement)) continue;
        while (i > 0) {
            const auto& patched = calls[--i];
            WriteRelativeCall(module, patched.offset, reinterpret_cast<std::uintptr_t>(module + patched.original));
        }
        return false;
    }
    return true;
}

bool InstallCreditsNames() {
    // These calls belong only to CStatsCrawl.
    const auto resolveName = reinterpret_cast<std::uintptr_t>(&ResolveCreditsName);
    const auto& credits = g_build->credits;
    const RelativeCall calls[]{
        {credits.nameCalls[0], credits.nameToken, resolveName},
        {credits.nameCalls[1], credits.nameToken, resolveName},
        {credits.nameCalls[2], credits.nameToken, resolveName},
        {credits.nameCalls[3], credits.nameToken, resolveName},
        {credits.fallbackCall, credits.fallbackName, reinterpret_cast<std::uintptr_t>(&ResolveCreditsFallbackName)},
        {credits.characterCall, credits.character, reinterpret_cast<std::uintptr_t>(&ResolveCreditsCharacter)},
    };
    return InstallRelativeCalls(g_creditsClient, calls);
}

bool g_creditsInstalled = false;

bool SupportsCredits(HMODULE client) {
    return MatchesHash(client, g_build->credits.hash) ||
           (g_build == &coop_slots::kSteam26770911 &&
            coop_slots::MatchesAbi(client, coop_slots::kCreditsAnchors, coop_slots::kCreditsDigest));
}

void PrepareCreditsNames() {
    if (g_creditsAttempted) return;
    const auto client = GetModuleHandleW(L"client.dll");
    if (!client) return;
    g_creditsAttempted = true;
    if (SupportsCredits(client)) {
        g_creditsClient = reinterpret_cast<std::uint8_t*>(client);
        g_creditsInstalled = InstallCreditsNames();
    }
    Log(g_creditsInstalled ? "Campaign credits name correction ready." :
                             "Campaign credits client did not match; kept stock credits.");
}

void* FindConVar(const char* name) {
    void* cvar = g_cvarFactory("VEngineCvar007", nullptr);
    if (!cvar) return nullptr;
    void* entry = Method<FindVarFn>(cvar, 12)(cvar, name);
    return entry ? Read<void*>(entry, kConVarParent) : nullptr;
}

std::uint8_t* LocalServer() {
    return g_engine + g_build->engine.localServer;
}

bool HasLocalServer() {
    const auto* server = LocalServer();
    return Read<int>(server, kServerState) >= 2 && !Read<bool>(server, kDedicated);
}

bool IsCoop() {
    const auto* mode = FindConVar("mp_gamemode");
    const auto* name = mode ? Read<const char*>(mode, kConVarString) : nullptr;
    return name && std::strcmp(name, "coop") == 0;
}

int InitialLobbyLimit(int nativeSlots) {
    // The session can retain the lobby size when map setup resets the server slots.
    void* framework = Read<void*>(g_engine, g_build->engine.matchFramework);
    if (!framework) return coop_slots::StartingLobbySlots(0, nativeSlots, g_sessionLimit);
    using GetObjectFn = void*(__thiscall*)(void*);
    void* session = Method<GetObjectFn>(framework, 9)(framework);
    void* settings = session ? Method<GetObjectFn>(session, 1)(session) : nullptr;
    using GetIntFn = int(__thiscall*)(void*, const char*, int);
    const auto getInt = reinterpret_cast<GetIntFn>(g_engine + g_build->engine.keyValuesGetInt);
    const int lobbySlots = settings ? getInt(settings, "Members/numSlots", 0) : 0;
    return coop_slots::StartingLobbySlots(lobbySlots, nativeSlots, g_sessionLimit);
}

int HumanConnections() {
    using CountFn = int(__thiscall*)(void*);
    return Method<CountFn>(LocalServer(), 2)(LocalServer()) -
           Method<CountFn>(LocalServer(), 4)(LocalServer());
}

struct Survivors {
    int count = 0;
    int humans = 0;
    int idleOwners = 0;
    int freeBotCount = 0;
    std::array<int, 64> freeBotIds{};
    std::array<int, 8> characters{};
    std::uint64_t slots = 0;
};

void* PlayerInfo(const void* player) {
    using GetPlayerInfoFn = void*(__thiscall*)(void*, void*);
    void* edict = Read<void*>(player, kPlayerEdict);
    return edict ? Method<GetPlayerInfoFn>(g_playerInfoManager, 0)(g_playerInfoManager, edict) : nullptr;
}

bool IsBot(void* info) {
    using IsFakeClientFn = bool(__thiscall*)(void*);
    return info && Method<IsFakeClientFn>(info, 11)(info);
}

bool SupportsLobbyAvatarLookup() {
    // Verify the stock server call to IVEngineServer::GetClientXUID before
    // using the same vtable method on connected player edicts.
    constexpr std::size_t call = 0x26CF32;
    constexpr char code[] = "\x8B\x01\x8B\x80\x20\x02\x00\x00\x52\xFF\xD0\x8B\xC8\x0B\xCA";
    return g_build == &coop_slots::kSteam26770911 &&
           coop_slots::HasImageAccess(reinterpret_cast<HMODULE>(g_server), call,
                                      sizeof(code) - 1, coop_slots::ImageAccess::Code) &&
           std::memcmp(g_server + call, code, sizeof(code) - 1) == 0;
}

int MaxServerClients() {
    const auto* globals = Read<void*>(g_server, g_build->server.globals);
    const int maxClients = globals ? Read<int>(globals, 0x14) : 0;
    return maxClients >= kStockLimit && maxClients <= 64 ? maxClients : 0;
}

bool IsPassingChapter(const char* map) {
    return map && (_stricmp(map, "c6m1_riverbank") == 0 || _stricmp(map, "c6m3_port") == 0);
}

void* FindPassingNpc(int identity) {
    const auto byIndex = reinterpret_cast<PlayerByIndexFn>(g_server + g_build->server.playerByIndex);
    const int maxClients = MaxServerClients();
    for (int index = 1; index <= maxClients; ++index) {
        void* player = byIndex(index);
        if (player && Read<int>(player, 0x238) == kPassingNpcTeam &&
            Read<int>(player, 0x2BB4) == identity && IsBot(PlayerInfo(player))) return player;
    }
    return nullptr;
}

void* FindStockCharacter(int identity) {
    return reinterpret_cast<CharacterLookupFn>(g_server + g_build->passing.characterLookup)(identity);
}

bool IsPassingNpcIdentity(int identity) {
    return identity >= 5 && identity <= 7;
}

void* __cdecl FindExistingSpawnNpc(int identity) {
    if (g_passingCoop && g_spawningPassingNpc && IsPassingNpcIdentity(identity)) return FindPassingNpc(identity);
    return FindStockCharacter(identity);
}

void* __cdecl FindPassingMapTarget(int identity) {
    if (g_passingCoop && IsPassingNpcIdentity(identity)) return FindPassingNpc(identity);
    return FindStockCharacter(identity);
}

void __fastcall SpawnPassingNpc(void* director, void*, int identity) {
    const bool previous = g_spawningPassingNpc;
    g_spawningPassingNpc = g_passingCoop && IsPassingNpcIdentity(identity);
    reinterpret_cast<AddSurvivorFn>(g_server + g_build->server.addSurvivor)(director, identity);
    g_spawningPassingNpc = previous;
}

bool InstallPassingNpcRouting() {
    // Only the map NPC spawner, its duplicate check, and !character map targets
    // need a team-4 lookup. Ordinary gameplay still uses the native lookup.
    const auto& passing = g_build->passing;
    if (!passing.characterLookup) return false;
    if (g_structuralServer &&
        !coop_slots::MatchesAbi(reinterpret_cast<HMODULE>(g_server), coop_slots::kPassingAnchors,
                               coop_slots::kPassingDigest)) return false;
    const auto mapTarget = reinterpret_cast<std::uintptr_t>(&FindPassingMapTarget);
    const RelativeCall calls[]{
        {passing.spawnNpcCall, g_build->server.addSurvivor, reinterpret_cast<std::uintptr_t>(&SpawnPassingNpc)},
        {passing.duplicateCheckCall, passing.characterLookup, reinterpret_cast<std::uintptr_t>(&FindExistingSpawnNpc)},
        {passing.spawnedNpcLookupCall, passing.characterLookup, mapTarget},
        {passing.namedTargetLookupCall, passing.characterLookup, mapTarget},
    };
    return InstallRelativeCalls(g_server, calls);
}

Survivors GetSurvivors() {
    Survivors team;
    const int maxClients = MaxServerClients();

    const auto byIndex = reinterpret_cast<PlayerByIndexFn>(g_server + g_build->server.playerByIndex);
    using UserIdFn = int(__thiscall*)(void*);
    for (int index = 1; index <= maxClients; ++index) {
        const auto* player = byIndex(index);
        if (!player || Read<int>(player, 0x238) != kSurvivorTeam) continue;
        ++team.count;
        team.slots |= std::uint64_t{1} << (index - 1);
        void* info = PlayerInfo(player);
        if (!IsBot(info)) {
            ++team.humans;
        } else if (Read<int>(player, 0x4324) > 0) {
            ++team.idleOwners;
        } else {
            const auto id = Method<UserIdFn>(info, 1)(info);
            if (id > 0) team.freeBotIds[team.freeBotCount++] = id;
        }

        const int character = Read<int>(player, 0x2BB4);
        if (character >= 0 && character < static_cast<int>(team.characters.size())) ++team.characters[character];
    }
    return team;
}

void HideMenu() {
    g_menuContext.store(0);
    g_request.store(0);
    g_reduceBlocked.store(false);
}

void StopMap() {
    HideMenu();
    StopChatForMap();
    g_creditsCharacters.store(0);
    g_activeRules.store(nullptr);
    if (g_map.ownsServerSlots && Read<int>(LocalServer(), kServerSlots) == g_sessionLimit) {
        Write(LocalServer(), kServerSlots, g_map.originalServerSlots);
    }
    g_map = {};
    g_waitForActivation = false;
    g_playableLevel = false;
    g_passingCoop = false;
}

bool CanReduceTo(const Survivors& team, int requested) {
    return HumanConnections() <= requested && team.humans + team.idleOwners <= requested &&
           team.count - requested <= team.freeBotCount;
}

bool QueueSpareBotRemoval(const Survivors& team, int excess) {
    if (excess <= 0 || excess > team.freeBotCount) return false;
    void* engine = Read<void*>(g_server, g_build->server.engineServer);
    if (!engine) return false;
    using CommandFn = void(__thiscall*)(void*, const char*);
    const auto command = Method<CommandFn>(engine, 0x94 / sizeof(void*));
    for (int index = 0; index < excess; ++index) {
        char text[40];
        const int id = team.freeBotIds[team.freeBotCount - 1 - index];
        std::snprintf(text, sizeof(text), "kickid %d\n", id);
        command(engine, text);
    }
    return true;
}

bool ApplyLimit(int requested, bool newChapter) {
    const int minimum = g_smallLobbyLaunch ? coop_slots::kMinLobbySlots : kStockLimit;
    if (!g_map.rules || !g_survivorLimit || !HasLocalServer() ||
        requested < minimum || requested > g_map.highest) return false;

    const int current = Read<int>(g_survivorLimit, kConVarInt);
    if (requested < current || requested < kStockLimit) {
        const auto team = GetSurvivors();
        const int excess = team.count - requested;
        if (!CanReduceTo(team, requested)) {
            g_reduceBlocked.store(true);
            Log("Kept %d slots because reducing to %d could remove an occupied seat.", current, requested);
            return false;
        }
        if (excess > 0 && requested < current) {
            if (!QueueSpareBotRemoval(team, excess)) return false;
            g_map.reducingTo = requested;
            g_map.reducingForChapter = newChapter;
            g_map.reduceDeadline = GetTickCount64() + 5000;
            g_map.nextCheck = GetTickCount64() + 100;
            g_map.checksLeft = 0;
            g_reduceBlocked.store(false);
            Log("Queued removal of %d spare bots before setting the host limit to %d.", excess, requested);
            return true;
        }
    }

    const auto previousMax = Read<float>(g_survivorLimit, kConVarMax);
    if (requested > previousMax) Write(g_survivorLimit, kConVarMax, static_cast<float>(requested));
    if (current != requested) Method<SetIntFn>(g_survivorLimit, 14)(g_survivorLimit, requested);
    if (Read<int>(g_survivorLimit, kConVarInt) != requested) {
        Write(g_survivorLimit, kConVarMax, previousMax);
        Log("Engine rejected slot limit %d.", requested);
        return false;
    }

    Write(g_survivorLimit, kConVarMax, static_cast<float>(requested));
    if (requested != kStockLimit || g_map.originalServerSlots == kLargestLimit) {
        Write(LocalServer(), kServerSlots, requested);
        g_map.ownsServerSlots = true;
    } else if (g_map.ownsServerSlots) {
        Write(LocalServer(), kServerSlots, g_map.originalServerSlots);
        g_map.ownsServerSlots = false;
    }

    g_sessionLimit = requested;
    g_effective.store(requested);
    g_activeRules.store(requested != kStockLimit ? g_map.rules : nullptr);
    g_reduceBlocked.store(false);
    g_map.nextCheck = GetTickCount64() + (newChapter ? 1500 : 150);
    g_map.nextSmallRosterCheck = g_map.nextCheck;
    g_map.checksLeft = 80;
    Log("Host limit %d applied (%s).", requested, newChapter ? "map activation" : "L4N menu");
    return true;
}

bool ConsumeLobbyLaunch(extended_lobby::LaunchOptions& launch) {
    const auto lobby = GetModuleHandleW(L"NekoExtendedLobbySlots.dll");
    using Consume = int (__cdecl*)(extended_lobby::LaunchOptions*);
#pragma warning(suppress : 4191)
    const auto consume = lobby ? reinterpret_cast<Consume>(GetProcAddress(lobby, "NekoConsumeLobbyLaunchV1")) : nullptr;
    return consume && consume(&launch) == 1 && coop_slots::ValidLobbySlots(launch.slots) &&
           launch.avatars.count <= launch.avatars.players.size();
}

void ReadBotTestFixture(int highest, int initialLimit) {
    if (HumanConnections() > 1) return;
    const auto plugin = GetModuleHandleW(L"NekoBotSurvivorTest.dll");
    using ReadFixture = int (__cdecl*)(coop_slots::BotTestFixture*);
#pragma warning(suppress : 4191)
    const auto read = plugin ? reinterpret_cast<ReadFixture>(GetProcAddress(plugin, "NekoReadBotSurvivorTestV1")) : nullptr;
    coop_slots::BotTestFixture fixture;
    if (!read || read(&fixture) != 1 || !fixture.count ||
        (fixture.survivorSet && fixture.survivorSet != g_map.survivorSet)) return;
    const int limit = fixture.limit ? fixture.limit : initialLimit;
    if (!coop_slots::ValidLobbySlots(limit) || limit > highest || fixture.count >= static_cast<unsigned>(limit)) {
        Log("Bot test ignored: requested bot choices do not fit the hosted limit.");
        return;
    }
    for (unsigned index = 0; index < fixture.count; ++index) {
        if (fixture.choices[index] != -1 && !coop_slots::IsLobbyAvatar(fixture.choices[index])) return;
    }
    g_map.botFixture = fixture;
}

void PrepareHostedMap() {
    if (!IsCoop()) return;
    void* rules = Read<void*>(g_server, g_build->server.gameRules);
    const auto stockLimit = reinterpret_cast<RulesLimitFn>(g_server + g_build->server.rulesLimit);
    const auto* globals = Read<void*>(g_server, g_build->server.globals);
    const int physical = Read<int>(LocalServer(), kMaxClients);
    const int capacity = globals ? Read<int>(globals, 0x14) : 0;
    const int highest = (std::min)(kLargestLimit, (std::min)(physical, capacity));
    if (!rules || stockLimit(rules) != kStockLimit || highest < kStockLimit || !g_playerInfoManager) return;

    void* limit = FindConVar("survivor_limit");
    if (!limit || !Read<bool>(limit, kConVarHasMax) ||
        Read<float>(limit, kConVarMax) != g_sessionLimit ||
        Read<int>(limit, kConVarInt) != g_sessionLimit) {
        Log("Hosted map eligibility check failed for survivor_limit.");
        return;
    }

    const bool newSession = !g_survivorLimit;
    g_survivorLimit = limit;
    g_map.rules = rules;
    g_map.highest = highest;
    g_map.survivorSet = reinterpret_cast<int(__cdecl*)()>(g_server + g_build->server.survivorSet)();
    g_map.originalServerSlots = Read<int>(LocalServer(), kServerSlots);
    extended_lobby::LaunchOptions launch;
    const bool hasLaunch = newSession && ConsumeLobbyLaunch(launch);
    if (newSession) g_smallLobbyLaunch = hasLaunch && launch.slots < kStockLimit;
    int initial = newSession
        ? (hasLaunch ? launch.slots : InitialLobbyLimit(g_map.originalServerSlots)) : g_sessionLimit;
    if (!hasLaunch && !g_sessionAvatars.count) {
        ReadBotTestFixture(highest, initial);
        if (g_map.botFixture.limit) {
            initial = g_map.botFixture.limit;
            g_smallLobbyLaunch = initial < kStockLimit;
        }
    }
    if (!ApplyLimit((std::min)(initial, highest), true) &&
        !(initial < kStockLimit && ApplyLimit(kStockLimit, true))) {
        StopMap();
        return;
    }
    if (hasLaunch) {
        g_sessionAvatars = launch.avatars;
        if (g_sessionAvatars.count && !SupportsLobbyAvatarLookup()) {
            g_sessionAvatars = {};
            Log("Lobby character matching is unavailable on this server build.");
        }
    }
    if (g_sessionAvatars.count &&
        !extended_lobby::ResolveLaunchAvatars(g_sessionAvatars, g_map.survivorSet)) {
        Log("Unable to resolve lobby survivor selections for campaign survivor set %d.", g_map.survivorSet);
        g_sessionAvatars = {};
    }
    if (g_sessionAvatars.count || g_map.botFixture.count) {
        const auto now = GetTickCount64();
        g_map.nextAvatarCheck = now + 750;
        g_map.avatarDeadline = now + 120000;
    }
    if (g_map.survivorSet == 1 && (highest > kStockLimit || g_sessionAvatars.count)) PrepareCreditsNames();
    if (newSession && initial != kStockLimit) {
        if (g_map.reducingTo == initial)
            Log("Lobby requested %d slots; waiting for spare bots to leave.", initial);
        else
            Log("Lobby requested %d slots; applied a host limit of %d.", initial, g_sessionLimit);
    }
    g_mapEpoch = (g_mapEpoch % 0xFFFFFFu) + 1;
    g_menuContext.store((g_mapEpoch << 8) | static_cast<unsigned>(highest));
    StartChatForMap();
    Log("Local host menu enabled (4-%d), campaign survivor set %d.", highest, g_map.survivorSet);
}

int __fastcall RulesLimit(void* self, void*) {
    if (g_activeRules.load() == self) return g_effective.load();
    return reinterpret_cast<RulesLimitFn>(g_server + g_build->server.rulesLimit)(self);
}

bool __fastcall LevelInit(void* self, void*, const char* map, const char* entities, const char* oldMap,
                          const char* landmark, bool loadGame, bool background) {
    g_passingCoop = false;
    if (!background && IsPassingChapter(map) && !Read<bool>(LocalServer(), kDedicated) && IsCoop()) {
        if (!g_passingInstalled) g_passingInstalled = InstallPassingNpcRouting();
        g_passingCoop = g_passingInstalled;
        Log(g_passingCoop ? "Passing NPC routing enabled for %s." :
                            "Passing NPC hooks unavailable for %s; kept stock lookups.", map);
    }
    const bool levelReady = reinterpret_cast<LevelInitFn>(g_server + g_build->server.levelInit)(
        self, map, entities, oldMap, landmark, loadGame, background);
    if (!levelReady) g_passingCoop = false;
    g_playableLevel = levelReady && !background;
    return levelReady;
}

void __fastcall ServerActivate(void* self, void*, void* edicts, int count, int maxClients) {
    reinterpret_cast<ActivateFn>(g_server + g_build->server.serverActivate)(self, edicts, count, maxClients);
    g_waitForActivation = g_playableLevel && !Read<bool>(LocalServer(), kDedicated);
}

struct Character {
    const char* name;
    const char* model;
    const char* responseContext;
};

constexpr std::array<Character, 4> kFirstGame{{
    {"Bill", "models/survivors/survivor_namvet.mdl", "who:NamVet:0"},
    {"Zoey", "models/survivors/survivor_teenangst.mdl", "who:TeenGirl:0"},
    {"Francis", "models/survivors/survivor_biker.mdl", "who:Biker:0"},
    {"Louis", "models/survivors/survivor_manager.mdl", "who:Manager:0"},
}};

constexpr std::array<Character, 4> kSecondGame{{
    {"Nick", "models/survivors/survivor_gambler.mdl", "who:Gambler:0"},
    {"Rochelle", "models/survivors/survivor_producer.mdl", "who:Producer:0"},
    {"Coach", "models/survivors/survivor_coach.mdl", "who:Coach:0"},
    {"Ellis", "models/survivors/survivor_mechanic.mdl", "who:Mechanic:0"},
}};

const Character& CampaignSurvivor(int identity) {
    if (g_map.survivorSet == 2) {
        return identity < kStockLimit ? kSecondGame[identity] : kFirstGame[identity - kStockLimit];
    }
    constexpr int campaignOrder[]{0, 1, 3, 2};
    return identity < kStockLimit ? kFirstGame[campaignOrder[identity]] : kSecondGame[identity - kStockLimit];
}

bool PrecacheSurvivor(void* engine, const Character& character) {
    using IsPrecachedFn = bool(__thiscall*)(void*, const char*);
    using PrecacheFn = int(__thiscall*)(void*, const char*, bool);
    return Method<IsPrecachedFn>(engine, 9)(engine, character.model) ||
           Method<PrecacheFn>(engine, 5)(engine, character.model, true) > 0;
}

const char* PlayerModel(void* info) {
    using GetModelFn = const char*(__thiscall*)(void*);
    return info ? Method<GetModelFn>(info, 20)(info) : nullptr;
}

bool SetSurvivorAppearance(void* player, void* info, const Character& character, int identity = -1) {
    using SetModelFn = void(__thiscall*)(void*, const char*);
    using SetCharacterFn = void(__thiscall*)(void*, int);
    Method<SetModelFn>(player, 27)(player, character.model);
    if (identity >= 0)
        reinterpret_cast<SetCharacterFn>(g_server + g_build->server.setCharacter)(player, identity);
    reinterpret_cast<SetModelFn>(g_server + g_build->server.setResponseContext)(player, character.responseContext);
    const char* model = PlayerModel(info);
    return model && _stricmp(model, character.model) == 0;
}

bool SetSurvivorIdentity(void* engine, void* player, void* info, int identity, const Character& character) {
    using SetFakeClientValueFn = void(__thiscall*)(void*, void*, const char*, const char*);
    using NetworkChangedFn = void(__thiscall*)(void*, void*);
    constexpr std::size_t playerClass = 0x2918;
    if (Read<int>(player, playerClass) != identity + 1) {
        Method<NetworkChangedFn>(player, 0x20C / sizeof(void*))(player,
            static_cast<std::uint8_t*>(player) + playerClass);
        Write(player, playerClass, identity + 1);
    }
    const bool appearanceSet = SetSurvivorAppearance(player, info, character, identity);
    if (g_map.survivorSet == 1 && identity >= kStockLimit && IsBot(info)) {
        Method<SetFakeClientValueFn>(engine, 0x15C / sizeof(void*))(engine,
            Read<void*>(player, kPlayerEdict), "name", character.name);
    }
    if (!appearanceSet || Read<int>(player, kPlayerCharacter) != identity)
        return false;
    if (g_map.survivorSet == 1 && identity >= kStockLimit && g_creditsInstalled)
        g_creditsCharacters.fetch_or(1u << (identity - kStockLimit));
    return true;
}

void SetExtraCharacter(std::uint64_t newSlots, const Survivors& before) {
    if (!newSlots || (newSlots & (newSlots - 1)) || (g_map.survivorSet != 1 && g_map.survivorSet != 2)) return;
    const auto available = std::find(before.characters.begin() + kStockLimit, before.characters.end(), 0);
    if (available == before.characters.end()) return;
    const int identity = static_cast<int>(available - before.characters.begin());
    const Character& character = CampaignSurvivor(identity);
    int index = 1;
    for (; (newSlots & 1) == 0; newSlots >>= 1) ++index;
    const auto byIndex = reinterpret_cast<PlayerByIndexFn>(g_server + g_build->server.playerByIndex);
    void* bot = byIndex(index);
    if (!bot || Read<int>(bot, 0x238) != kSurvivorTeam || Read<int>(bot, kPlayerIdleOwner) > 0) return;
    void* info = PlayerInfo(bot);
    if (!IsBot(info)) return;
    void* engine = Read<void*>(g_server, g_build->server.engineServer);
    if (!engine) return;
    if (!PrecacheSurvivor(engine, character)) {
        Log("Model not available for extra survivor %s; retained the stock bot.", character.name);
        return;
    }
    if (SetSurvivorIdentity(engine, bot, info, identity, character)) {
        Log("Extra survivor %s ready (identity %d, survivor set %d, team %d, model %s).", character.name,
            identity, g_map.survivorSet, Read<int>(bot, 0x238), character.model);
    } else {
        Log("Could not verify the final character and model for extra survivor %s.", character.name);
    }
}

struct LobbyAvatarActor {
    void* player = nullptr;
    void* info = nullptr;
    int selection = -1;
};

int FindLobbySelection(void* engine, void* player, void* info) {
    void* edict = Read<void*>(player, kPlayerEdict);
    if (!info || !edict || Read<int>(player, kPlayerState) == 2) return -1;
    using GetClientXuidFn = std::uint64_t(__thiscall*)(void*, void*);
    const auto xuid = Method<GetClientXuidFn>(engine, 0x220 / sizeof(void*))(engine, edict);
    for (std::size_t index = 0; xuid && index < g_sessionAvatars.count; ++index) {
        if (g_sessionAvatars.players[index].xuid == xuid) return static_cast<int>(index);
    }
    return -1;
}

bool ResolveBotTestRoster(unsigned reserved) {
    auto& roster = g_map.botAvatars;
    if (roster.count) return true;
    roster.count = g_map.botFixture.count;
    for (std::size_t index = 0; index < roster.count; ++index) {
        roster.players[index].identity = g_map.botFixture.choices[index];
    }
    if (extended_lobby::ResolveLaunchAvatars(roster, g_map.survivorSet, reserved)) return true;
    roster = {};
    return false;
}

void AssignLobbyAvatars(ULONGLONG now) {
    if (!g_map.avatarDeadline || now < g_map.nextAvatarCheck) return;
    const bool botTest = g_map.botFixture.count != 0;
    const std::size_t participants = botTest ? g_map.botFixture.count : g_sessionAvatars.count;
    const auto pending = ((1u << participants) - 1u) & ~g_map.resolvedAvatars;
    if (botTest && HumanConnections() > 1) {
        g_map.avatarDeadline = 0;
        Log("Bot test stopped because another human joined the hosted session.");
        return;
    }
    if (!pending || now >= g_map.avatarDeadline) {
        if (pending) Log("%s survivor choices did not resolve before the deadline (pending=0x%x).",
                         botTest ? "Bot test" : "Lobby", pending);
        g_map.avatarDeadline = 0;
        return;
    }
    g_map.nextAvatarCheck = now + 350;
    void* engine = Read<void*>(g_server, g_build->server.engineServer);
    if (!engine) return;

    std::array<LobbyAvatarActor, coop_slots::kLobbyAvatarCount> actors{};
    std::array<coop_slots::LobbyAvatarSeat, coop_slots::kLobbyAvatarCount> seats{};
    const auto byIndex = reinterpret_cast<PlayerByIndexFn>(g_server + g_build->server.playerByIndex);
    const int maxClients = MaxServerClients();
    std::size_t count = 0;
    std::size_t freeBots = 0;
    unsigned protectedAvatars = 0;
    for (int index = 1; index <= maxClients; ++index) {
        void* player = byIndex(index);
        if (!player || Read<int>(player, 0x238) != kSurvivorTeam) continue;
        if (count == seats.size()) return;
        const int identity = Read<int>(player, kPlayerCharacter);
        if (!coop_slots::IsLobbyAvatar(identity)) return;
        void* info = PlayerInfo(player);
        if (!info) return;
        const bool bot = IsBot(info);
        const bool freeBot = bot && Read<int>(player, kPlayerIdleOwner) <= 0;
        int selection = !botTest && !bot ? FindLobbySelection(engine, player, info) : -1;
        if (botTest && freeBot) {
            if (freeBots < participants) selection = static_cast<int>(freeBots);
            ++freeBots;
        } else if (botTest) {
            const int canonical = coop_slots::CanonicalLobbyAvatar(g_map.survivorSet, identity);
            if (!coop_slots::IsLobbyAvatar(canonical)) return;
            protectedAvatars |= 1u << canonical;
        }
        actors[count] = {player, info, selection};
        seats[count++] = {identity, -1, freeBot && selection < 0};
    }
    if (botTest && (HumanConnections() != 1 || freeBots < participants || count < static_cast<std::size_t>(g_sessionLimit) ||
                    !ResolveBotTestRoster(protectedAvatars))) return;
    const auto& roster = botTest ? g_map.botAvatars : g_sessionAvatars;
    for (std::size_t index = 0; index < count; ++index) {
        const auto selection = actors[index].selection;
        if (selection >= 0) {
            seats[index].requested = coop_slots::CampaignLobbyAvatar(g_map.survivorSet,
                                                                     roster.players[selection].assigned);
        }
    }

    const auto plan = coop_slots::PlanLobbyAvatars(seats, count);
    if (!plan.valid || !plan.honored) return;
    for (std::size_t index = 0; index < count; ++index) {
        if (plan.identities[index] != seats[index].identity &&
            !PrecacheSurvivor(engine, CampaignSurvivor(plan.identities[index]))) return;
    }
    for (std::size_t index = 0; index < count; ++index) {
        const auto& actor = actors[index];
        const int identity = plan.identities[index];
        const auto& character = CampaignSurvivor(identity);
        const auto* model = PlayerModel(actor.info);
        const bool testChoice = botTest && actor.selection >= 0 && (plan.honored & (1u << index));
        if (identity != seats[index].identity &&
            !SetSurvivorIdentity(engine, actor.player, actor.info, identity, character)) return;
        if (identity == seats[index].identity && testChoice && (!model || _stricmp(model, character.model) != 0) &&
            (!PrecacheSurvivor(engine, character) ||
             !SetSurvivorIdentity(engine, actor.player, actor.info, identity, character))) return;
    }
    for (std::size_t index = 0; index < count; ++index) {
        const auto& actor = actors[index];
        if (!(plan.honored & (1u << index)) || actor.selection < 0 || !(pending & (1u << actor.selection))) continue;
        const auto& choice = roster.players[actor.selection];
        const int identity = plan.identities[index];
        const auto& character = CampaignSurvivor(identity);
        const int appearance = coop_slots::CampaignLobbyAvatar(g_map.survivorSet,
                                                               choice.appearance);
        if (appearance >= 0 && appearance != identity) {
            const auto& clone = CampaignSurvivor(appearance);
            if (!PrecacheSurvivor(engine, clone) || !SetSurvivorAppearance(actor.player, actor.info, clone)) continue;
        }
        if (g_map.survivorSet == 1 && identity >= kStockLimit && g_creditsInstalled)
            g_creditsCharacters.fetch_or(1u << (identity - kStockLimit));
        if (botTest) {
            const auto* model = PlayerModel(actor.info);
            if (Read<int>(actor.player, kPlayerCharacter) != identity ||
                !model || _stricmp(model, character.model) != 0) continue;
            Log("Bot test seat %d input=%s chosen=%s survivor_set=%d old=%d actual=%d model=%s.",
                actor.selection + 1,
                coop_slots::IsLobbyAvatar(choice.identity) ? CampaignSurvivor(
                    coop_slots::CampaignLobbyAvatar(g_map.survivorSet, choice.identity)).name : "random",
                character.name, g_map.survivorSet, seats[index].identity, identity, model);
        } else {
            Log("Lobby character %s matched to its connected player (identity %d, survivor set %d).",
                character.name, identity, g_map.survivorSet);
        }
        g_map.resolvedAvatars |= 1u << actor.selection;
    }
}

void RememberChatAvatar(void* engine, void* player, int identity, int appearance) {
    if (!SupportsLobbyAvatarLookup()) return;
    using GetClientXuidFn = std::uint64_t(__thiscall*)(void*, void*);
    void* edict = Read<void*>(player, kPlayerEdict);
    if (!edict) return;
    const auto xuid = Method<GetClientXuidFn>(engine, 0x220 / sizeof(void*))(engine, edict);
    if (!xuid) return;
    auto& choices = g_sessionAvatars;
    std::size_t index = 0;
    while (index < choices.count && choices.players[index].xuid != xuid) ++index;
    if (index == choices.players.size()) return;
    if (index == choices.count) ++choices.count;
    const int canonical = coop_slots::CanonicalLobbyAvatar(g_map.survivorSet, identity);
    choices.players[index] = {xuid, canonical, appearance, canonical};
    g_map.resolvedAvatars |= 1u << index;
}

void ReplyToChatAvatar(void* engine, void* player, const char* text) {
    void* edict = Read<void*>(player, kPlayerEdict);
    if (!edict || (*static_cast<void***>(engine))[46] != g_engine + 0x1325B0) return;
    using ClientPrintFn = void(__thiscall*)(void*, void*, const char*);
    Method<ClientPrintFn>(engine, 46)(engine, edict, text);
}

void ApplyChatAvatar(const ChatRequest& request) {
    const int desired = coop_slots::CampaignLobbyAvatar(g_map.survivorSet, request.avatar);
    if (desired < 0) return;
    const auto& character = CampaignSurvivor(desired);
    const auto byIndex = reinterpret_cast<PlayerByIndexFn>(g_server + g_build->server.playerByIndex);
    using PlayerFlagFn = bool(__thiscall*)(void*);
    using UserIdFn = int(__thiscall*)(void*);
    void* player = nullptr;
    void* info = nullptr;
    bool occupied = false;
    const int maxClients = MaxServerClients();
    for (int index = 1; index <= maxClients; ++index) {
        void* seat = byIndex(index);
        if (!seat || Read<int>(seat, 0x238) != kSurvivorTeam) continue;
        void* seatInfo = PlayerInfo(seat);
        if (seatInfo && Method<UserIdFn>(seatInfo, 1)(seatInfo) == request.userId) {
            if (IsBot(seatInfo) || !Method<PlayerFlagFn>(seatInfo, 7)(seatInfo) ||
                Method<PlayerFlagFn>(seatInfo, 12)(seatInfo) || Read<int>(seat, kPlayerState) == 2) return;
            player = seat;
            info = seatInfo;
            continue;
        }
        const char* model = PlayerModel(seatInfo);
        occupied |= Read<int>(seat, kPlayerCharacter) == desired ||
                    (model && _stricmp(model, character.model) == 0);
    }
    if (!player) return;
    const int previous = Read<int>(player, kPlayerCharacter);
    void* engine = Read<void*>(g_server, g_build->server.engineServer);
    if (!engine || !coop_slots::IsLobbyAvatar(previous)) return;

    const bool clone = occupied && previous != desired;
    const int identity = clone ? previous : desired;
    if (!PrecacheSurvivor(engine, character)) {
        ReplyToChatAvatar(engine, player, "[L4N] Survivor model could not be loaded.\n");
        return;
    }

    const char* previousModel = PlayerModel(info);
    const Character* previousAppearance = &CampaignSurvivor(previous);
    for (int candidate = 0; previousModel && coop_slots::IsLobbyAvatar(candidate); ++candidate) {
        const auto& appearance = CampaignSurvivor(candidate);
        if (_stricmp(previousModel, appearance.model) != 0) continue;
        previousAppearance = &appearance;
        break;
    }
    const bool changed = identity == previous
        ? SetSurvivorAppearance(player, info, character)
        : SetSurvivorIdentity(engine, player, info, identity, character);
    if (!changed) {
        if (identity == previous) SetSurvivorAppearance(player, info, *previousAppearance);
        else SetSurvivorIdentity(engine, player, info, previous, *previousAppearance);
        ReplyToChatAvatar(engine, player, "[L4N] Survivor could not be changed.\n");
        return;
    }

    RememberChatAvatar(engine, player, identity, clone ? request.avatar : -1);
    char message[96];
    std::snprintf(message, sizeof(message), "[L4N] Survivor selected: %s%s\n", character.name,
                  clone ? " (appearance copy)" : "");
    ReplyToChatAvatar(engine, player, message);
    Log("Chat survivor %s applied for userid %d (slot %d -> %d, survivor set %d, clone=%d).",
        character.name, request.userId, previous, Read<int>(player, kPlayerCharacter), g_map.survivorSet, clone ? 1 : 0);
}

class ChatListener {
public:
    virtual ~ChatListener() = default;

    virtual void FireGameEvent(void* event) {
        const auto epoch = g_menuContext.load() >> 8;
        if (!epoch || !event || Read<const void*>(event, 0) != g_engine + 0x388224) return;
        using ReadTextFn = const char*(__thiscall*)(void*, const char*, const char*);
        const char* text = Method<ReadTextFn>(event, 9)(event, "text", "");
        const int avatar = text ? coop_slots::ChatAvatar(text) : -1;
        if (avatar < 0) return;
        using ReadIntFn = int(__thiscall*)(void*, const char*, int);
        const int userId = Method<ReadIntFn>(event, 6)(event, "userid", 0);
        if (userId <= 0) return;

        AcquireSRWLockExclusive(&g_chatLock);
        const auto same = [userId, epoch](const ChatRequest& pending) {
            return pending.userId == userId && pending.epoch == epoch;
        };
        auto slot = std::find_if(g_chatRequests.begin(), g_chatRequests.end(), same);
        if (slot == g_chatRequests.end()) {
            slot = std::find_if(g_chatRequests.begin(), g_chatRequests.end(), [epoch](const ChatRequest& pending) {
                return !pending.userId || pending.epoch != epoch;
            });
        }
        if (slot != g_chatRequests.end()) {
            *slot = {userId, avatar, epoch};
            g_chatPending.store(true);
        }
        ReleaseSRWLockExclusive(&g_chatLock);
    }

    virtual int GetEventDebugID() { return 42; }
};

ChatListener g_chatListener;

void StartChatForMap() {
    if (!g_chatEvents || g_chatListening) return;
    using AddFn = bool(__thiscall*)(void*, ChatListener*, const char*, bool);
    g_chatListening = Method<AddFn>(g_chatEvents, 3)(g_chatEvents, &g_chatListener, "player_say", true);
    Log(g_chatListening ? "Survivor chat commands enabled for the hosted map." :
                          "Could not listen for player chat on the hosted map.");
}

void StopChatForMap() {
    if (g_chatListening) {
        using RemoveFn = void(__thiscall*)(void*, ChatListener*);
        Method<RemoveFn>(g_chatEvents, 5)(g_chatEvents, &g_chatListener);
        g_chatListening = false;
    }
    AcquireSRWLockExclusive(&g_chatLock);
    g_chatRequests = {};
    g_chatPending.store(false);
    ReleaseSRWLockExclusive(&g_chatLock);
}

void ProcessChatAvatars() {
    if (!g_chatPending.load() || !IsCoop()) return;
    AcquireSRWLockExclusive(&g_chatLock);
    const auto requests = g_chatRequests;
    g_chatRequests = {};
    g_chatPending.store(false);
    ReleaseSRWLockExclusive(&g_chatLock);

    const auto epoch = g_menuContext.load() >> 8;
    for (const auto& request : requests) {
        if (request.userId > 0 && request.epoch == epoch) ApplyChatAvatar(request);
    }
}

void UpdateRoster() {
    auto team = GetSurvivors();
    if (team.count < g_sessionLimit && g_sessionLimit > kStockLimit &&
        team.count >= kStockLimit && HumanConnections() > 0) {
        void* director = Read<void*>(g_server, g_build->server.director);
        if (director) {
            const auto fewest = std::min_element(team.characters.begin(), team.characters.begin() + 4);
            const int character = static_cast<int>(fewest - team.characters.begin());
            reinterpret_cast<AddSurvivorFn>(g_server + g_build->server.addSurvivor)(director, character);
            const auto after = GetSurvivors();
            // A launch choice may move a human to the extra cast before bots
            // spawn. Fill the primary identity it vacated first.
            if (!g_map.resolvedAvatars || *fewest != 0 || after.characters[character] == 0)
                SetExtraCharacter(after.slots & ~team.slots, team);
            team = after;
        }
    }
    if (team.count == g_sessionLimit || !g_map.checksLeft) {
        Log("Host roster %d survivors, %d connected humans, survivor_limit=%d, server slots=%d.",
            team.count, HumanConnections(), Read<int>(g_survivorLimit, kConVarInt),
            Read<int>(LocalServer(), kServerSlots));
        g_map.checksLeft = 0;
    }
}

void __fastcall GameFrame(void* self, void*, bool simulating) {
    reinterpret_cast<FrameFn>(g_server + g_build->server.gameFrame)(self, simulating);
    if (g_waitForActivation && HasLocalServer()) {
        g_waitForActivation = false;
        PrepareHostedMap();
    }
    if (!g_map.rules || !HasLocalServer()) return;

    if (const unsigned request = g_request.exchange(0)) {
        const auto context = g_menuContext.load();
        if ((request >> 8) == (context >> 8) && IsCoop()) {
            g_map.reducingTo = 0;
            ApplyLimit(request & 0xFFu, false);
        }
    }
    if (g_map.reducingTo) {
        const auto now = GetTickCount64();
        if (now < g_map.nextCheck) return;
        g_map.nextCheck = now + 100;
        if (GetSurvivors().count <= g_map.reducingTo) {
            const int limit = g_map.reducingTo;
            g_map.reducingTo = 0;
            if (IsCoop() && ApplyLimit(limit, g_map.reducingForChapter)) return;
        } else if (now >= g_map.reduceDeadline) {
            g_map.reducingTo = 0;
            Log("Could not confirm the spare bots were removed; kept the current host limit.");
        } else {
            return;
        }
        // Keep the previous roster usable if only some kicks succeeded.
        g_map.nextCheck = now + 350;
        g_map.checksLeft = 80;
        return;
    }
    if (simulating) ProcessChatAvatars();
    const bool smallRoster = g_sessionLimit < kStockLimit;
    if (!simulating || (!smallRoster && !g_map.checksLeft && !g_map.avatarDeadline)) return;
    const auto now = GetTickCount64();
    AssignLobbyAvatars(now);
    if (smallRoster && now >= g_map.nextSmallRosterCheck) {
        g_map.nextSmallRosterCheck = now + 1500;
        const auto team = GetSurvivors();
        const int excess = team.count - g_sessionLimit;
        if (excess > 0 && CanReduceTo(team, g_sessionLimit) && QueueSpareBotRemoval(team, excess)) {
            g_map.nextCheck = now + 350;
            g_map.checksLeft = 80;
            Log("Queued removal of %d spare bots added by the campaign at the %d-slot limit.",
                excess, g_sessionLimit);
        }
    }
    if (!g_map.checksLeft || now < g_map.nextCheck) return;
    g_map.nextCheck = now + 350;
    --g_map.checksLeft;
    UpdateRoster();
}

void __fastcall LevelShutdown(void* self, void*) {
    StopMap();
    reinterpret_cast<ShutdownFn>(g_server + g_build->server.levelShutdown)(self);
}

void __fastcall GameShutdown(void* self, void*) {
    StopMap();
    g_sessionAvatars = {};
    if (g_survivorLimit && g_sessionLimit != kStockLimit) {
        if (Read<float>(g_survivorLimit, kConVarMax) == g_sessionLimit) {
            Write(g_survivorLimit, kConVarMax, static_cast<float>(kStockLimit));
            if (Read<int>(g_survivorLimit, kConVarInt) == g_sessionLimit) {
                Method<SetIntFn>(g_survivorLimit, 14)(g_survivorLimit, kStockLimit);
            }
        }
        Log("Local host session ended; restored the stock survivor limit.");
    }
    g_survivorLimit = nullptr;
    g_sessionLimit = kStockLimit;
    g_smallLobbyLaunch = false;
    g_effective.store(kStockLimit);
    reinterpret_cast<ShutdownFn>(g_server + g_build->server.gameShutdown)(self);
}
struct Patch {
    void** slot;
    void* original;
    void* replacement;
};

bool Swap(const Patch& patch, bool install) {
    DWORD protection;
    if (!VirtualProtect(patch.slot, sizeof(void*), PAGE_READWRITE, &protection)) return false;
    auto* expected = install ? patch.original : patch.replacement;
    auto* desired = install ? patch.replacement : patch.original;
    const auto previous = InterlockedCompareExchangePointer(patch.slot, desired, expected);
    DWORD ignored;
    VirtualProtect(patch.slot, sizeof(void*), protection, &ignored);
    return previous == expected;
}

bool InstallHooks() {
    auto** game = reinterpret_cast<void**>(g_server + g_build->server.gameVtable);
    auto** rules = reinterpret_cast<void**>(g_server + g_build->server.rulesVtable);
    const Patch patches[] = {
        {rules + 136, g_server + g_build->server.rulesLimit, reinterpret_cast<void*>(&RulesLimit)},
        {game + 7, g_server + g_build->server.gameShutdown, reinterpret_cast<void*>(&GameShutdown)},
        {game + 6, g_server + g_build->server.levelShutdown, reinterpret_cast<void*>(&LevelShutdown)},
        {game + 4, g_server + g_build->server.gameFrame, reinterpret_cast<void*>(&GameFrame)},
        {game + 3, g_server + g_build->server.serverActivate, reinterpret_cast<void*>(&ServerActivate)},
        {game + 2, g_server + g_build->server.levelInit, reinterpret_cast<void*>(&LevelInit)},
    };
    for (const auto& patch : patches) {
        if (*patch.slot != patch.original) return false;
    }
    for (std::size_t i = 0; i < std::size(patches); ++i) {
        if (Swap(patches[i], true)) continue;
        while (i) Swap(patches[--i], false);
        return false;
    }
    return true;
}

struct BuildMatch {
    const coop_slots::GameBuild* profile;
    bool structuralServer;
    bool structuralEngine;
    const char* failure;
};

BuildMatch FindGameBuild(HMODULE engine, HMODULE server) {
    using namespace coop_slots;
    Sha256 engineHash{}, serverHash{};
    const bool hasEngineHash = FileDigest(engine, engineHash);
    const bool hasServerHash = FileDigest(server, serverHash);
    if (hasEngineHash && hasServerHash && DigestMatches(engineHash, kPreviousBuild.engine.hash) &&
        DigestMatches(serverHash, kPreviousBuild.server.hash)) return {&kPreviousBuild, false, false, nullptr};

    const auto& profile = kSteam26770911;
    const bool knownEngine = hasEngineHash && DigestMatches(engineHash, profile.engine.hash);
    const bool knownServer = hasServerHash && DigestMatches(serverHash, profile.server.hash);
    if (!knownEngine &&
        (!HasImageAccess(engine, profile.engine.localServer, kServerSlots + sizeof(int), ImageAccess::Write) ||
         !HasImageAccess(engine, profile.engine.matchFramework, sizeof(void*), ImageAccess::Write) ||
         !MatchesAbi(engine, kEngineAnchors, kEngineDigest))) return {nullptr, false, false, "engine"};

    if (!knownServer &&
        (!HasImageAccess(server, profile.server.gameRules, sizeof(void*), ImageAccess::Write) ||
         !HasImageAccess(server, profile.server.director, sizeof(void*), ImageAccess::Write) ||
         !HasImageAccess(server, profile.server.globals, 2 * sizeof(void*) + sizeof(int), ImageAccess::Write) ||
         !MatchesAbi(server, kServerAnchors, kServerDigest) ||
         !MatchesAbi(server, kPassingAnchors, kPassingDigest))) return {nullptr, false, false, "server"};

    return {&profile, !knownServer, !knownEngine, nullptr};
}

bool MatchFactory(HMODULE module, FARPROC factory, std::size_t entry) {
    return reinterpret_cast<std::uintptr_t>(factory) == reinterpret_cast<std::uintptr_t>(module) + entry;
}

bool HasCompatibleCvar(HMODULE module, FARPROC factory, bool knownHash) {
    return knownHash ||
           (MatchFactory(module, factory, 0x10D30) &&
            coop_slots::MatchesAbi(module, coop_slots::kCvarAnchors, coop_slots::kCvarDigest));
}

bool IsVerifiedCvarInterface(HMODULE module, const void* object) {
    const auto* base = reinterpret_cast<const std::uint8_t*>(module);
    return object == base + 0x2C0D0 &&
           coop_slots::HasImageAccess(module, 0x2C0D0, sizeof(void*), coop_slots::ImageAccess::Write) &&
           Read<const void*>(object, 0) == base + 0x207AC;
}

void* FindChatEvents(HMODULE engine, HMODULE server) {
    constexpr coop_slots::AbiAnchor engineAnchors[]{
        {0x3887C0, 0xc, false, 3, {0, 4, 8}},
        {0x181610, 0x30, true, 2, {0xc, 0x21}},
        {0x388228, 0x4, false, 1, {0}},
        {0x38823C, 0x10, false, 4, {0, 4, 8, 0xc}},
        {0x17E9F0, 0x10, true, 0, {}},
        {0x17E8F0, 0xc, true, 0, {}},
        {0x17E940, 0xc, true, 0, {}},
    };
    constexpr coop_slots::AbiAnchor playerAnchors[]{
        {0x62B5E8, 0x4, false, 1, {0}},
        {0x62B600, 0x4, false, 1, {0}},
        {0x62B610, 0x8, false, 2, {0, 4}},
        {0x16DD90, 0x15, true, 1, {8}},
        {0x16B140, 0x10, true, 0, {}},
        {0x16B170, 0xd, true, 0, {}},
        {0x16DE00, 0x10, true, 0, {}},
    };
    if (!coop_slots::MatchesAbi(engine, engineAnchors, "4911afcbed407fe5f5907459f13938e90a118c92bd4c4a911ee5c31e9e9e7fff") ||
        !coop_slots::MatchesAbi(server, playerAnchors, "4e543c25dd80eef24ff783208d8dfe3ff0ee00e2d4c693cf1287748ee27fc626"))
        return nullptr;
#pragma warning(suppress : 4191)
    const auto factory = reinterpret_cast<FactoryFn>(GetProcAddress(engine, "CreateInterface"));
    void* events = factory ? factory("GAMEEVENTSMANAGER002", nullptr) : nullptr;
    return events && Read<const void*>(events, 0) == g_engine + 0x3887B4 ? events : nullptr;
}

DWORD WINAPI Start(void*) {
    for (int attempt = 0; attempt < 1200; ++attempt) {
        const auto engine = GetModuleHandleW(L"engine.dll");
        const auto server = GetModuleHandleW(L"server.dll");
        const auto cvar = GetModuleHandleW(L"vstdlib.dll");
        if (engine && server && cvar) {
            const auto match = FindGameBuild(engine, server);
            if (!match.profile) {
                Log("%s.dll compatibility check failed. Kept stock game behavior.", match.failure);
                return 0;
            }
            const auto cvarEntry = GetProcAddress(cvar, "CreateInterface");
            const auto serverEntry = GetProcAddress(server, "CreateInterface");
            const bool knownCvar = MatchesHash(cvar, kCvarHash);
            if (!HasCompatibleCvar(cvar, cvarEntry, knownCvar)) {
                Log("vstdlib.dll compatibility check failed. Kept stock game behavior.");
                return 0;
            }
            if (match.structuralServer && !MatchFactory(server, serverEntry, 0x501DF0)) {
                Log("server.dll interface factory moved. Kept stock game behavior.");
                return 0;
            }
            g_build = match.profile;
            g_structuralServer = match.structuralServer;
            g_engine = reinterpret_cast<std::uint8_t*>(engine);
            g_server = reinterpret_cast<std::uint8_t*>(server);
#pragma warning(suppress : 4191)
            g_cvarFactory = reinterpret_cast<FactoryFn>(cvarEntry);
#pragma warning(suppress : 4191)
            const auto serverFactory = reinterpret_cast<FactoryFn>(serverEntry);
            g_playerInfoManager = serverFactory ? serverFactory("PlayerInfoManager002", nullptr) : nullptr;
            g_chatEvents = FindChatEvents(engine, server);
            if (g_cvarFactory && g_playerInfoManager &&
                (!match.structuralServer || g_playerInfoManager == g_server + 0x7829C0) &&
                (knownCvar || IsVerifiedCvarInterface(cvar, g_cvarFactory("VEngineCvar007", nullptr))) &&
                InstallHooks()) {
                if (match.structuralEngine || match.structuralServer || !knownCvar) {
                    Log("Local co-op ABI matched %s (engine: %s, server: %s, vstdlib: %s).",
                        g_build->name, match.structuralEngine ? "anchors" : "hash",
                        match.structuralServer ? "anchors" : "hash", knownCvar ? "hash" : "anchors");
                } else {
                    Log("%s recognized. Waiting for a locally hosted campaign.", g_build->name);
                }
                if (!g_chatEvents) Log("Chat event compatibility check failed. Survivor chat commands unavailable.");
            } else {
                Log("Engine entry points did not match.");
            }
            return 0;
        }
        Sleep(50);
    }
    Log("Timed out waiting for the game server modules.");
    return 0;
}

bool IsKoreanLanguage(const char* language) noexcept {
    return language && (_stricmp(language, "koreana") == 0 || _stricmp(language, "korean") == 0);
}

bool UseKoreanMenu() noexcept {
    // Use the effective game UI language, including an explicit game override.
    __try {
        const auto* variable = g_cvarFactory ? FindConVar("cl_language") : nullptr;
        const auto* language = variable ? Read<const char*>(variable, kConVarString) : nullptr;
        if (language && *language) return IsKoreanLanguage(language);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Try the game's Steam language when the client value is unavailable.
    }

    const auto steam = GetModuleHandleW(L"steam_api.dll");
    if (!steam) return false;
    using AppsFn = void* (__cdecl*)();
    using LanguageFn = const char* (__cdecl*)(void*);
#pragma warning(suppress : 4191)
    const auto apps = reinterpret_cast<AppsFn>(GetProcAddress(steam, "SteamAPI_SteamApps_v008"));
#pragma warning(suppress : 4191)
    const auto language = reinterpret_cast<LanguageFn>(GetProcAddress(steam, "SteamAPI_ISteamApps_GetCurrentGameLanguage"));
    if (!apps || !language) return false;
    __try {
        void* instance = apps();
        return instance && IsKoreanLanguage(language(instance));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const char* MenuTitle(bool korean) noexcept {
    return korean ? u8"로컬 협동 인원수" : "Local Co-op Player Count";
}

const char* __cdecl SelectLimit(void* data) noexcept;

const char* BuildMenu(unsigned context) noexcept {
    if (!context) return nullptr;
    static thread_local char menu[640];
    const auto callback = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(&SelectLimit));
    const int current = g_effective.load();
    const bool korean = UseKoreanMenu();
    const char* playerSuffix = korean ? u8"명" : " players";
    const char* occupiedStatus = korean ? u8" / 사용 중인 자리 있음" : " / Slots occupied";
    const char* status = g_reduceBlocked.load() ? occupiedStatus : "";
    int used = std::snprintf(menu, sizeof(menu), "\"%s (%d%s%s)\" { \"_refresh\" \"1\" ",
                             MenuTitle(korean), current, playerSuffix, status);
    for (int limit = kStockLimit; limit <= static_cast<int>(context & 0xFFu); ++limit) {
        const auto action = (context & ~0xFFu) | static_cast<unsigned>(limit);
        if (used < 0 || static_cast<std::size_t>(used) >= sizeof(menu) - 2) return nullptr;
        const int written = std::snprintf(menu + used, sizeof(menu) - used,
            "\"%d%s\" { \"callback\" \"0x%X\" \"user_data\" \"0x%X\" } ", limit, playerSuffix, callback, action);
        if (written < 0 || static_cast<std::size_t>(written) >= sizeof(menu) - used) return nullptr;
        used += written;
    }
    if (used < 0 || static_cast<std::size_t>(used) >= sizeof(menu) - 1) return nullptr;
    menu[used++] = '}';
    menu[used] = '\0';
    return menu;
}

const char* __cdecl SelectLimit(void* data) noexcept {
    const auto action = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(data));
    const unsigned context = g_menuContext.load();
    if (!context || (action >> 8) != (context >> 8)) return nullptr;
    const auto requested = action & 0xFFu;
    if (requested >= kStockLimit && requested <= (context & 0xFFu)) {
        g_request.store(action);
        Log("L4N menu selected %u slots.", requested);
    }
    return BuildMenu(context);
}

class Plugin final : public IL4NPlugin {
public:
    const char* GetName() override { return "NekoLocalCoopSlots"; }
    const char* GetVersion() override { return kPluginVersion; }

    void OnGameLaunch() override {
        if (g_starting.exchange(true)) return;
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                reinterpret_cast<LPCWSTR>(&g_starting), &pinned)) return;
        const auto thread = CreateThread(nullptr, 0, &Start, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    }

    const char* RequestHudMenu(bool title) override {
        const unsigned context = g_menuContext.load();
        if (title) {
            const int visible = context ? 1 : 0;
            if (g_lastMenuVisibility.exchange(visible) != visible) {
                Log(visible ? "L4N menu title offered to the host." : "L4N menu title hidden outside a hosted campaign.");
            }
            return context ? MenuTitle(UseKoreanMenu()) : nullptr;
        }
        return BuildMenu(context);
    }
};

}  // namespace

extern "C" __declspec(dllexport) IL4NPlugin* GetL4NPluginInstance() {
    static Plugin instance;
    return &instance;
}
