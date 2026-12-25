// The query route end to end: the world adapter and the dispatcher compiled whole (this file includes both production
// .cpp files after its own doubles of the game; tests/doubles names the game headers), with the query, world and
// channel units and serialization linked, and controlled world objects. No server, native transport or provider.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <iostream>
#include <list>
#include <nlohmann/json.hpp>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

#include "SharedDefines.h"
#include "mod-ollama-chat_bridge_query.h"

namespace
{
unsigned checks = 0;
unsigned resolutions = 0;
unsigned fixtureSerial = 0;
std::function<void(unsigned)> onResolve;
void Check(bool value, char const* label)
{
    ++checks;
    if (!value)
        throw std::runtime_error(label);
}
}  // namespace

// --- game doubles (tests/doubles/game-doubles.h) ---------------------------
struct ObjectGuid
{
    uint64_t value = 0;
    explicit ObjectGuid(uint64_t id = 0) : value(id) {}
    uint64_t GetRawValue() const { return value; }
    uint32_t GetCounter() const { return static_cast<uint32_t>(value); }
    bool operator==(ObjectGuid const&) const = default;
};
struct Group;
struct Player;
enum GuildRankRights : uint32_t
{
    GR_RIGHT_GCHATLISTEN = 1,
    GR_RIGHT_GCHATSPEAK = 2
};
struct Guild
{
    bool HasRankRight(void const*, uint32_t) const { return true; }
    template <class Do>
    void BroadcastWorker(Do&) const
    {
    }
};
struct Unit
{
    virtual ~Unit() = default;
    uint64_t guid = 0;
    bool inWorld = true;
    bool visible = true;
    uint32_t map = 1;
    uint32_t instance = 1;
    uint32_t phase = 1;
    float distance = 10;
    float health = 75;
    std::string name = "Unit";
    bool IsInWorld() const { return inWorld; }
    ObjectGuid GetGUID() const { return ObjectGuid(guid); }
    uint32_t GetMapId() const { return map; }
    uint32_t GetInstanceId() const { return instance; }
    uint32_t GetPhaseMask() const { return phase; }
    std::string GetName() const { return name; }
    float GetHealthPct() const { return health; }
    virtual Player* ToPlayer() { return nullptr; }
    bool IsInMap(Unit* unit) const
    {
        return inWorld && unit->inWorld && map == unit->map && instance == unit->instance;
    }
    bool InSamePhase(Unit* unit) const { return (phase & unit->phase) != 0; }
    bool IsWithinDistInMap(Unit* unit, float radius) const { return IsInMap(unit) && unit->distance <= radius; }
    bool CanSeeOrDetect(Unit* unit, bool ignore, bool) const { return ignore || (visible && unit->visible); }
};
struct Player : Unit
{
    bool online = true;
    bool human = false;
    uint32_t team = 0;
    Group* group = nullptr;
    Group* GetGroup() const { return group; }
    uint32_t GetTeamId() const { return team; }
    Player* ToPlayer() override { return this; }
    uint8_t getRace() const { return RACE_HUMAN; }
    uint8_t getClass() const { return CLASS_WARRIOR; }
    uint8_t getGender() const { return GENDER_MALE; }
    uint8_t GetLevel() const { return 10; }
    uint32_t GetZoneId() const { return 12; }
    bool InBattleground() const { return false; }
    bool InArena() const { return false; }
    bool IsAlive() const { return true; }
    bool combat = false;
    bool IsInCombat() const { return combat; }
    bool HasSkill(uint32_t) const { return false; }
    float GetDistance(Player* other) const { return other->distance; }
    Guild* GetGuild() const { return nullptr; }
    uint32_t GetGuildId() const { return 0; }
};
struct Group
{
    struct Slot
    {
        ObjectGuid guid;
    };
    std::list<Slot> members{{ObjectGuid(11)}, {ObjectGuid(22)}, {ObjectGuid(33)}};
    std::array<uint64_t, 8> marks{};
    bool raid = false;
    bool isRaidGroup() const { return raid; }
    bool isBGGroup() const { return false; }
    auto const& GetMemberSlots() const { return members; }
    ObjectGuid GetGUID() const { return ObjectGuid(99); }
    ObjectGuid GetLeaderGUID() const { return ObjectGuid(22); }
    ObjectGuid GetTargetIcon(uint8_t icon) const { return ObjectGuid(marks.at(icon)); }
    bool IsMember(ObjectGuid guid) const
    {
        return std::any_of(members.begin(), members.end(), [&](Slot const& item) { return item.guid == guid; });
    }
};
// No check routes a chat line: every send is refused.
struct PlayerbotAI
{
    Player* master = nullptr;
    Player* GetMaster() { return master; }
    bool IsBotAI() const { return true; }
    bool Say(std::string const&) { return false; }
    bool Yell(std::string const&) { return false; }
    bool Whisper(std::string const&, std::string const&) { return false; }
    bool SayToParty(std::string const&) { return false; }
    bool SayToRaid(std::string const&) { return false; }
    bool SayToGuild(std::string const&) { return false; }
};
struct Channel
{
    bool HasMember(ObjectGuid) const { return false; }
    void Say(ObjectGuid, std::string const&, uint32_t) {}
};
struct ChannelMgr
{
    static ChannelMgr* forTeam(uint32_t) { return nullptr; }
    Channel* GetChannel(std::string const&, Player*, bool = true) { return nullptr; }
};
namespace
{
Player players[3];
Unit enemy;
Group party;
PlayerbotAI ai;
}  // namespace
struct PlayerbotsMgr
{
    static PlayerbotsMgr& instance()
    {
        static PlayerbotsMgr result;
        return result;
    }
    PlayerbotAI* GetPlayerbotAI(Player* player) { return player == &players[0] ? &ai : nullptr; }
};
struct ObjectAccessor
{
    static Player* FindConnectedPlayer(ObjectGuid guid)
    {
        for (auto& player : players)
            if (player.guid == guid.value && player.online)
                return &player;
        return nullptr;
    }
    static Unit* GetUnit(Unit const&, ObjectGuid guid)
    {
        ++resolutions;
        if (onResolve)
            onResolve(resolutions);
        if (guid.value == enemy.guid)
            return &enemy;
        return FindConnectedPlayer(guid);
    }
};
namespace Acore
{
struct AnyPlayerInObjectRangeCheck
{
    AnyPlayerInObjectRangeCheck(Player*, float, bool, bool) {}
};
template <typename Check>
struct PlayerListSearcher
{
    std::list<Player*>& found;
    PlayerListSearcher(Player*, std::list<Player*>& list, Check&) : found(list) {}
};
namespace Crypto
{
template <std::size_t Size>
std::array<uint8_t, Size> GetRandomBytes()
{
    return {};
}
}  // namespace Crypto
}  // namespace Acore
struct Cell
{
    template <typename Searcher>
    static void VisitObjects(Player*, Searcher&, float)
    {
    }
};
#define OLLAMA_SELFTEST_GAME_DOUBLES

// --- the production units ---------------------------------------------------
#include "../src/mod-ollama-chat_bridge_adapter.cpp"

// LC20b: the store's world is game code (mod-ollama-chat_bridge_store.cpp); these checks send no store packet. 33 is a
// person's own character run as a bot.
OllamaBridge::StoreWorld& OllamaChat_BridgeStoreWorld()
{
    struct None final : OllamaBridge::StoreWorld
    {
        bool Known(uint64_t guid) override { return guid != 33; }
        uint32_t SharedId(uint64_t, uint8_t) override { return 0; }
        bool InEvent(uint64_t, uint32_t) override { return false; }
        PastRules::Refusal Check(OllamaBridge::StoreOp, uint32_t, OllamaBridge::StoreRow const&) override
        {
            return PastRules::Refusal::Missing;
        }
        PastRules::Refusal Apply(OllamaBridge::StoreOp, uint32_t, OllamaBridge::StoreRow const&) override
        {
            return PastRules::Refusal::Missing;
        }
    };
    static None none;
    return none;
}
#include "../src/mod-ollama-chat_dispatch.cpp"

// --- doubles of the module's other units ------------------------------------
bool g_DebugEnabled = false;
bool g_EnableTypingSimulation = false;
uint32_t g_TypingSimulationBaseDelay = 100;
uint32_t g_TypingSimulationDelayPerChar = 10;
uint32_t g_TypingSimulationMaxDelay = 1000;
uint32_t g_MaxQueueDepth = 64;
uint32_t g_GlobalMessagesPerMinute = 40;
uint32_t g_DispatchWorkerThreads = 1;
bool g_Enable = true;
bool g_EnableWhisperReplies = true;
uint32_t g_StarterTurns = 2;
bool g_DisableForSayYell = false;
bool g_DisableForParty = false;
bool g_DisableForGuild = false;
float g_SayDistance = 25.0f;
float g_YellDistance = 100.0f;
uint8_t g_MaxChainDepth = 2;
std::vector<Player*> BotsWhoHear(Player*, ChatChannelSourceLocal) { return {}; }
const char* ChatChannelSourceLocalStr[] = {"Undefined", "Say", "Party", "Raid", "Guild", "Officer", "Yell", "Whisper"};

OllamaEndpointSettings OllamaConfig_Snapshot() { return {}; }
OllamaApiResult QueryOllamaBridge(OllamaEndpointSettings const&, OllamaBridge::Request const&) { return {}; }
OllamaBridge::RouteResult QueryOllamaRoute(OllamaEndpointSettings const&, OllamaBridge::RouteRequest const&)
{
    return {};
}
bool OllamaIsRealPlayer(Player* player) { return player && player->human; }
bool OllamaGroupHasRealPlayer(Player*) { return true; }
bool OllamaSayToSide(Player*, std::string const&) { return false; }
void OllamaWorldSnapshot::Build() {}
bool OllamaWorldSnapshot::RealPlayerInChannel(Channel*) const { return true; }
void Governor_NoteRateBlocked() {}
void EventLog::Emit(Player*, EventLog::EventType, char const*, uint32_t, int64_t) {}
std::string Governor_MakeScopeKey(char const*, uint32_t, std::string const&, uint32_t, uint32_t) { return "scope"; }

// The production channel names the world-only typed effect adapter (bridge_effect.cpp). This fixture stands in with
// the closed release gate: every command is refused without a game read. No plan lives here.
OllamaBridge::CommandExecutor& OllamaChat_BridgeCommandExecutor()
{
    struct Closed final : OllamaBridge::CommandExecutor
    {
        OllamaBridge::EffectResult Execute(OllamaBridge::EffectPhase const&, OllamaBridge::WorldTicket const&,
                                           OllamaBridge::DispatchGuard const&, OllamaBridge::ChannelCommand const&,
                                           std::function<bool()> const&) override
        {
            return OllamaBridge::EffectResult::Rejected;
        }
    };
    static Closed executor;
    return executor;
}

// --- doubles of playerbots' readers: the state, facts and traits are fixed; topics are not part of these checks --
namespace PlayerbotBridge
{
uint64_t FollowedBy(Player*) { return 22; }
bool ReadBotState(ObjectGuid const&, ObjectGuid const&, BotStateFacts& facts)
{
    facts.healthPct = 90.0f;
    facts.alive = true;
    return true;
}
bool ReadBotFacts(ObjectGuid const&, BotFacts&) { return true; }
bool ReadBotPersonality(ObjectGuid const&, BotPersonality&) { return true; }
bool ReadBotStateTopic(ObjectGuid const&, BotStateTopic, std::string const&, std::vector<BotStateItem>& items)
{
    items.clear();
    return false;
}
bool ReadPastEvent(ObjectGuid const&, uint32_t, PastEvent& event)
{
    event = {1207, "kill", "You slew Hogger with them.", 3, {{11, "Thrall"}, {33, "Aldric"}, {44, "Maribel"}}};
    return true;
}
std::span<AbilityRow const> AbilityRows() { return {}; }
std::vector<AbilityData> Catalogue() { return {}; }
uint64_t CatalogueHash(std::vector<AbilityData> const&) { return 0; }
char const* KindWord(AbilityKind) { return ""; }
char const* KindWord(ParamKind) { return ""; }
char const* CompletionWord(Completion) { return ""; }
}  // namespace PlayerbotBridge

using namespace OllamaBridge;
using PlayerbotBridge::BotStateTopic;
using Json = nlohmann::json;

namespace
{
OllamaBridge::Clock clockNow;
}  // namespace

namespace
{
Settings const settings{"fixture", "codex", "http://127.0.0.1:47800", "synthetic-game-link-token"};

// The channel's observer: only the dispatcher asks why a capture failed.
bool Observe(WorldTicket const& ticket, DispatchGuard& guard)
{
    CaptureMiss miss;
    return OllamaChat_BridgeObserve(ticket, guard, miss);
}

struct Fixture
{
    WorldTicket ticket;
    DispatchGuard guard;
    Fixture()
    {
        g_bridgeObserver = OllamaChat_BridgeObserve;  // OllamaDispatch_Start's observer.
        onResolve = {};
        resolutions = 0;
        g_bridgeChannel.Retire();
        OllamaChat_BridgeReset();
        g_bridgeWorld.Shutdown();
        clockNow = Now();
        g_Enable = true;
        g_EnableWhisperReplies = true;
        party = {};
        for (unsigned i = 0; i < 3; ++i)
        {
            players[i] = {};
            players[i].guid = (i + 1) * 11;
            players[i].human = i != 0;
            players[i].group = &party;
            players[i].name = "Player" + std::to_string(i);
        }
        enemy = {};
        enemy.guid = 77;
        enemy.name = "Visible enemy";
        ai.master = &players[1];
        g_bridgeWorld.Configured(true, settings, "epoch-" + std::to_string(++fixtureSerial));
        Check(g_bridgeWorld.ObserveDrain(true), "select epoch");
        g_bridgeChannel.Configure(true);
        Check(g_bridgeChannel.Activate(), "activate production dispatcher mailbox");
        BindingCapture view;
        CaptureMiss miss;
        Check(BridgeCapture(11, 22, DispatchSource::Whisper, view, miss), "capture production game scope");
        auto& scope = view.guard.scope;
        scope.contextRevision = scope.membershipRevision = scope.perceptionScope = "rev1";
        guard = view.guard;
        Check(g_bridgeWorld.ObserveScope(scope, clockNow), "observe trusted scope");
        g_bridgeBindings.push_back({g_bridgeWorld.Generation(), view, CaptureDeadline(clockNow, BindingHeartbeatMs),
                                    CaptureDeadline(clockNow, MaxLifetimeMs), ""});
        auto input = view.context;
        input.text = "What can we see?";
        ticket = g_bridgeWorld.Reserve(scope, input, clockNow, 30000);
        Check(ticket.generation && g_bridgeChannel.Register(ticket, guard), "register game generation");
        resolutions = 0;
    }
    ~Fixture()
    {
        onResolve = {};
        g_bridgeChannel.Retire();
        OllamaChat_BridgeReset();
        g_bridgeWorld.Shutdown();
    }
    std::string Query(std::string id = "query-1") const
    {
        return Json{{"version", 1},
                    {"type", "query"},
                    {"instance", "fixture"},
                    {"provider", "codex"},
                    {"epoch", ticket.scope.epoch},
                    {"requestId", id},
                    {"deadlineUnixMs", ticket.request.deadline.unixMs},
                    {"controllerGuid", "22"},
                    {"botGuid", "11"},
                    {"query", "observable_group"}}
            .dump();
    }
    // LCB6b: the answer a listener thread waits on.
    std::shared_ptr<ChannelAnswer> Receive()
    {
        auto receipt = std::make_shared<ChannelAnswer>();
        Check(OllamaDispatch_ChannelReceive(ticket.request.requestId, Query(), receipt) == ChannelError::None,
              "actual dispatcher receive");
        return receipt;
    }
    static std::unique_ptr<ChannelPacket> Take(std::shared_ptr<ChannelAnswer> const& receipt)
    {
        std::unique_ptr<ChannelPacket> packet;
        Check(receipt->Wait(std::chrono::steady_clock::now(), packet) && packet, "actual dispatcher answer");
        return packet;
    }
};

void Queries()
{
    {
        Fixture f;
        players[2].visible = false;
        auto receipt = f.Receive();
        uint64_t const checked = g_bridgeWorld.Checks();
        Check(g_bridgeChannel.Update() == 1, "dequeue actual query");
        Check(g_bridgeWorld.Checks() - checked == 1,
              "LCB6b: one WorldPolicy check for an observable_group packet through the production adapter");
        auto packet = f.Take(receipt);
        auto value = Json::parse(packet->body);
        Check(value["type"] == "query.result" && value["units"].size() == 2, "production visible query result");
        for (auto const& unit : value["units"])
            Check(unit.contains("healthPercent") && !unit.contains("role") && !unit.contains("visibleTargetGuid"),
                  "UI health only; unknown role/target omitted");
        g_bridgeChannel.Retire();
        Check(g_bridgeChannel.Used() == 1, "asynchronous payload owns slot after retirement");
        packet.reset();
        Check(g_bridgeChannel.Drained(), "payload disposal releases slot");
    }
    // LCB6b: the read follows the one check at once on the world thread, so a change before the tick is what the
    // read sees (the unit filtered, or its fresh name), and a partner lost before it answers the packet stale.
    for (unsigned change = 0; change < 4; ++change)
    {
        Fixture f;
        auto receipt = f.Receive();
        if (change == 0)
            players[2].visible = false;
        if (change == 1)
            players[2].group = nullptr;
        if (change == 2)
            players[2].name = "Changed";
        if (change == 3)
            players[1].online = false;
        Check(g_bridgeChannel.Update() == 1, "dequeue actual query");
        auto packet = f.Take(receipt);
        if (change == 3)
            Check(packet->error == ChannelError::Stale && packet->body.empty(), "a partner lost before the read");
        else
        {
            auto const units = Json::parse(packet->body)["units"];
            Check(change == 2 ? units.size() == 3 && packet->body.find("Changed") != std::string::npos
                              : units.size() == 2,
                  "a change before the tick is what the read sees");
        }
        packet.reset();
        Check(g_bridgeChannel.Drained(), "every answered query releases its slot");
    }
    for (unsigned change = 0; change < 5; ++change)
    {
        Fixture f;
        if (change == 0)
            players[2].online = false;
        if (change == 1)
            players[2].distance = 26;
        if (change == 2)
            players[2].map = 2;
        if (change == 3)
            players[2].instance = 2;
        if (change == 4)
            players[2].phase = 2;
        auto receipt = f.Receive();
        g_bridgeChannel.Update();
        auto packet = f.Take(receipt);
        Check(Json::parse(packet->body)["units"].size() == 2, "current missing/perception-filtered group units");
    }
}

void PastEvents()
{
    Fixture f;
    PlayerbotBridge::PastEvent event;
    Check(OllamaChat_BridgeQuerySource().ReadPast(f.ticket, 1207, event) && event.eventId == 1207 &&
              event.participants.size() == 2 && event.participants[0].guid == 11 && event.participants[1].guid == 44,
          "WTR4b: a character the game stores nothing of is left out of a past event, the others stay in order");
}

void Events()
{
    Fixture f;
    // LC.35: there is no event route. A mark change opens no route, holds no packet slot and reserves nothing in the
    // world, however many changes come.
    auto const used = g_bridgeChannel.Used();
    auto const reserved = g_bridgeWorld.Pending();
    for (unsigned i = 0; i < 2 * WorldChannel::MaxPackets; ++i)
    {
        party.marks[0] = i % 2 ? 0 : 77;
        OllamaChat_BridgeRefresh();
    }
    Check(g_bridgeChannel.Used() == used && g_bridgeWorld.Pending() == reserved,
          "128 mark changes open no route and hold no packet slot");
}

void Lifetimes()
{
    {
        Fixture f;
        // Reproduce independent clock samples crossing a wall-clock millisecond boundary.
        // The policy's monotonic remainder must be tightened, preserving the original wire deadline.
        ++clockNow.unixMs;
        WorldChannel channel(g_bridgeWorld, Observe, [] { return clockNow; }, &OllamaChat_BridgeQuerySource());
        channel.Configure(true);
        Check(channel.Activate() && channel.Register(f.ticket, f.guard),
              "one millisecond wall/steady skew cannot falsely reject captured generation");
        auto const original = Json::parse(f.Query())["deadlineUnixMs"].get<int64_t>();
        Check(f.ticket.request.deadline.unixMs == original, "channel cap preserves original wire deadline");
    }
    for (unsigned clock = 0; clock < 3; ++clock)
    {
        Fixture f;
        WorldChannel channel(g_bridgeWorld, Observe, [] { return clockNow; }, &OllamaChat_BridgeQuerySource());
        channel.Configure(true);
        Check(channel.Activate() && channel.Register(f.ticket, f.guard), "controlled-clock production channel");
        auto const receipt = std::make_shared<ChannelAnswer>();
        Check(channel.Receive(f.ticket.request.requestId, f.Query(), receipt) == ChannelError::None,
              "capture bounded query packet age");
        if (clock == 0)
            clockNow.unixMs += WorldLivenessMs;
        else
        {
            clockNow.steadyMs += WorldLivenessMs;
            if (clock == 2)
                clockNow.unixMs -= 10000;
        }
        Check(g_bridgeWorld.ObserveScope(f.guard.scope, clockNow), "heartbeat cannot renew packet age");
        Check(channel.Update() == 1, "either clock expires at equality, including rollback");
        Check(Fixture::Take(receipt)->error == ChannelError::Stale, "LCB6b: an expired query is answered stale");
        Check(channel.Drained(), "expired query never enters publication map");
    }
    {
        Fixture f;
        std::vector<std::shared_ptr<ChannelAnswer>> answers;
        for (unsigned i = 0; i < 12; ++i)
        {
            answers.push_back(std::make_shared<ChannelAnswer>());
            Check(OllamaDispatch_ChannelReceive(f.ticket.request.requestId, f.Query("query-" + std::to_string(i)),
                                                answers.back()) == ChannelError::None,
                  "admit bounded receive batch");
        }
        Check(g_bridgeChannel.Update() == WorldChannel::TickBudget, "eight dequeues per world tick");
        Check(g_bridgeChannel.Used() == 12, "completions and remaining receives share physical slots");
        g_bridgeChannel.Retire();
        unsigned inactive = 0;
        for (auto const& answer : answers)
            inactive += Fixture::Take(answer)->error == ChannelError::Inactive ? 1 : 0;
        Check(inactive == 12 - WorldChannel::TickBudget, "LCB6b: a reload answers every queued packet inactive");
        answers.clear();
        Check(g_bridgeChannel.Drained(), "reload disposes both receive and completion payloads");
        Check(!g_bridgeChannel.Activate(), "reconnect cannot reuse retired epoch");
        auto const receipt = std::make_shared<ChannelAnswer>();
        Check(OllamaDispatch_ChannelReceive(f.ticket.request.requestId, f.Query(), receipt) == ChannelError::Inactive,
              "a retired channel cannot admit old routes");
    }
    {
        Fixture f;
        auto receipt = f.Receive();
        g_bridgeWorld.Configured(true, settings, "replacement-epoch");
        Check(g_bridgeChannel.Update() == 0, "reload invalidates selection before world work");
        g_bridgeChannel.Retire();
        Check(Fixture::Take(receipt)->error == ChannelError::Inactive, "LCB6b: a reload answers the queued packet");
        Check(g_bridgeChannel.Drained(), "reload failure disposes old queued payload");
    }
}
}  // namespace

int main()
{
    try
    {
        Queries();
        PastEvents();
        Events();
        Lifetimes();
        std::cout << "PASS " << checks << " query dispatch checks (adapter and dispatcher compiled whole)\n";
    }
    catch (std::exception const& error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
