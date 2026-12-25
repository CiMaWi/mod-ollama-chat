// The dispatcher and the bridge's world adapter, compiled whole: this file includes the two production .cpp files
// after its own doubles of the game, playerbots and the module's other units (tests/doubles names the game headers).
// The bridge, world-policy, channel, query and listener units are linked. No live-game proof.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <list>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

#include "SharedDefines.h"
#include "mod-ollama-chat_bridge_query.h"
#include "mod-ollama-chat_bridge_world.h"
#include "mod-ollama-chat_reply_split.h"

namespace
{
unsigned checks = 0;
unsigned routeCalls = 0;
unsigned rateBlockedCalls = 0;
bool storeKnown = true;
unsigned observeCalls = 0;
unsigned revokeOnObserve = 0;
unsigned changeScopeOnObserve = 0;
unsigned scopeChange = 0;
void ChangeScope();
OllamaBridge::DispatchGuard gameGuard;
std::atomic<unsigned> apiCalls{0};
std::mutex apiMutex;
std::condition_variable apiCv;
bool apiBlocked = false;
bool apiEntered = false;
bool throwApi = false;
std::string routedText;
std::vector<std::string> routed;  // LC10: every routed message, in order.
unsigned routeFailAt = 0;         // LC10: the route call (1-based) that fails; 0 = none.
bool adapterMode = false;
bool secondBot = false;  // From players[3] on, whoever is no human is a bot too, sharing the first bot's AI double.
unsigned listenersRead = 0;  // LC27: personality reads, one per accepted listener.
unsigned findCalls = 0;  // LCB3c: game reads in adapter mode, to count captures.

void Check(bool condition, char const* message)
{
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}

// Where every route of the production RouteMessage ends: one of the bot AI's send calls.
bool Routed(std::string const& text)
{
    if (++routeCalls == routeFailAt)
        return false;
    routedText = text;
    routed.push_back(text);
    return true;
}
}  // namespace

// --- game doubles (tests/doubles/game-doubles.h) ---------------------------
struct ObjectGuid
{
    uint64_t value;
    explicit ObjectGuid(uint64_t guid) : value(guid) {}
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
    template <class Member>
    bool HasRankRight(Member* member, uint32_t right) const
    {
        return (member->guildRights & right) != 0;
    }
    template <class Do>
    void BroadcastWorker(Do& act) const;
};
struct Unit
{
    virtual ~Unit() = default;
    uint64_t guid = 11;
    bool inWorld = true;
    bool visible = true;
    uint32_t map = 1;
    uint32_t instance = 1;
    uint32_t phase = 1;
    float distance = 0;
    float health = 75;
    std::string name = "Bot";
    bool IsInWorld() const { return inWorld; }
    ObjectGuid GetGUID() const { return ObjectGuid(guid); }
    uint32_t GetMapId() const { return map; }
    uint32_t GetInstanceId() const { return instance; }
    uint32_t GetPhaseMask() const { return phase; }
    std::string GetName() const { return name; }
    float GetHealthPct() const { return health; }
    virtual Player* ToPlayer() { return nullptr; }
    bool IsInMap(Unit* p) const { return inWorld && p->inWorld && map == p->map && instance == p->instance; }
    bool InSamePhase(Unit* p) const { return (phase & p->phase) != 0; }
    bool IsWithinDistInMap(Unit* p, float d) const
    {
        return IsInMap(p) && InSamePhase(p) && std::abs(p->distance - distance) <= d;
    }
    bool CanSeeOrDetect(Unit* p, bool ignoreStealth, bool) const { return ignoreStealth || (visible && p->visible); }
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
    bool arena = false;
    bool InArena() const { return arena; }
    bool alive = true;
    bool IsAlive() const { return alive; }
    bool combat = false;
    bool IsInCombat() const { return combat; }
    float GetDistance(Player* other) const { return std::abs(other->distance - distance); }
    uint32_t tongue = 0;  // The one racial language skill it has.
    bool HasSkill(uint32_t skill) const { return skill == tongue; }
    uint32_t guild = 0;
    uint32_t guildRights = 3;  // GuildRankRights of its rank.
    Guild* GetGuild() const
    {
        static Guild any;
        return guild ? &any : nullptr;
    }
    uint32_t GetGuildId() const { return guild; }
};
struct Group
{
    struct Slot
    {
        ObjectGuid guid;
    };
    std::list<Slot> members{{ObjectGuid(11)}, {ObjectGuid(22)}, {ObjectGuid(33)}};
    uint64_t guid = 99;
    uint64_t leader = 22;
    bool raid = false;
    bool isRaidGroup() const { return raid; }
    bool battleground = false;
    bool isBGGroup() const { return battleground; }
    auto const& GetMemberSlots() const { return members; }
    ObjectGuid GetGUID() const { return ObjectGuid(guid); }
    ObjectGuid GetLeaderGUID() const { return ObjectGuid(leader); }
    std::array<uint64_t, 8> marks{};
    ObjectGuid GetTargetIcon(uint8_t icon) const { return ObjectGuid(marks.at(icon)); }
    bool IsMember(ObjectGuid id) const
    {
        return std::any_of(members.begin(), members.end(), [&](Slot const& slot) { return slot.guid == id; });
    }
};
unsigned guildCalls = 0;  // LC27: lines sent to guild chat.
struct PlayerbotAI
{
    Player* master = nullptr;
    bool isBot = true;
    Player* GetMaster() { return master; }
    bool IsBotAI() const { return isBot; }
    bool Say(std::string const& text) { return Routed(text); }
    bool Yell(std::string const& text) { return Routed(text); }
    bool Whisper(std::string const& text, std::string const&) { return Routed(text); }
    bool SayToParty(std::string const& text) { return Routed(text); }
    bool SayToRaid(std::string const& text) { return Routed(text); }
    bool SayToGuild(std::string const& text)
    {
        ++guildCalls;
        return Routed(text);
    }
};
struct Channel
{
    std::string name;
    std::vector<uint64_t> members;
    std::vector<uint64_t> said;  // By whom, in order.
    bool HasMember(ObjectGuid guid) const { return std::ranges::find(members, guid.value) != members.end(); }
    void Say(ObjectGuid guid, std::string const& text, uint32_t)
    {
        if (Routed(text))
            said.push_back(guid.value);
    }
};
Channel channels[2];  // LC27: two zones' General.
struct ChannelMgr
{
    static ChannelMgr* forTeam(uint32_t)
    {
        static ChannelMgr manager;
        return &manager;
    }
    Channel* GetChannel(std::string const& name, Player*, bool = true)
    {
        for (Channel& channel : channels)
            if (!name.empty() && channel.name == name)
                return &channel;
        return nullptr;
    }
};
namespace
{
Player players[70];
Group party;
PlayerbotAI gameAI;
std::vector<Player*> guildOnline;  // Whom a guild line's broadcast walks.
std::vector<Player*> guildFar;     // Of them, those not around the speaker.
}  // namespace
template <class Do>
void Guild::BroadcastWorker(Do& act) const
{
    for (Player* member : guildOnline)
        act(member);
}
struct ObjectAccessor
{
    static Player* FindConnectedPlayer(ObjectGuid guid)
    {
        if (adapterMode)
        {
            ++findCalls;
            for (auto& player : players)
                if (player.guid == guid.value && player.online)
                    return &player;
            return nullptr;
        }
        static Player player;
        player.group = &party;  // A party line's route asks for the bot's group.
        return &player;
    }
    static Unit* GetUnit(Unit const&, ObjectGuid guid) { return FindConnectedPlayer(guid); }
};
struct PlayerbotsMgr
{
    static PlayerbotsMgr& instance()
    {
        static PlayerbotsMgr manager;
        return manager;
    }
    PlayerbotAI* GetPlayerbotAI(Player* player)
    {
        if (adapterMode)
            return (player == &players[0] || (secondBot && !player->human && player >= &players[3])) ? &gameAI
                                                                                                     : nullptr;
        static PlayerbotAI ai;
        return &ai;
    }
};
// The grid search of a say or yell route: every online player of the fixture stands in range.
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
    static void VisitObjects(Player*, Searcher& searcher, float)
    {
        for (auto& player : players)
            if (player.online)
                searcher.found.push_back(&player);
    }
};
#define OLLAMA_SELFTEST_GAME_DOUBLES

// --- the production units ---------------------------------------------------
#include "../src/mod-ollama-chat_bridge_adapter.cpp"

// LC20b: the store's world is game code (mod-ollama-chat_bridge_store.cpp); these checks send no store packet.
OllamaBridge::StoreWorld& OllamaChat_BridgeStoreWorld()
{
    struct None final : OllamaBridge::StoreWorld
    {
        bool Known(uint64_t) override { return storeKnown; }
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

bool Wakes(OllamaBridge::Watch const& watch)
{
    return OllamaChat_BridgeWake(watch) == OllamaBridge::WakeOutcome::Opened;
}
#include "../src/mod-ollama-chat_dispatch.cpp"
#include "bridge-ability-double.h"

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
// The handler's search: the fixture's bots, of the party for a party line.
std::vector<Player*> BotsWhoHear(Player* speaker, ChatChannelSourceLocal source)
{
    std::vector<Player*> bots;
    for (Player& player : players)
        if (&player != speaker && player.online && PlayerbotsMgr::instance().GetPlayerbotAI(&player) &&
            (source != SRC_PARTY_LOCAL || party.IsMember(player.GetGUID())))
            bots.push_back(&player);
    return bots;
}
const char* ChatChannelSourceLocalStr[] = {"Undefined", "Say",     "Party", "Raid", "Guild", "Officer",
                                           "Yell",      "Whisper", "8",     "9",    "10",    "11",
                                           "12",        "13",      "14",    "15",   "16",    "General"};

namespace
{
OllamaEndpointSettings config;
OllamaEndpointSettings observedSettings;
OllamaApiResult apiResult;
// LC25b: the router's answer, and which requests were posted from which thread
OllamaBridge::RouteResult routerResult;
std::vector<OllamaBridge::RouteRequest> routerAsked;
std::vector<std::thread::id> routerThreads;
bool throwRouter = false;
}  // namespace

OllamaEndpointSettings OllamaConfig_Snapshot() { return config; }
OllamaApiResult QueryOllamaBridge(OllamaEndpointSettings const& settings, OllamaBridge::Request const&)
{
    ++apiCalls;
    observedSettings = settings;
    std::unique_lock lock(apiMutex);
    apiEntered = true;
    apiCv.notify_all();
    if (!apiCv.wait_for(lock, std::chrono::seconds(3), [] { return !apiBlocked; }))
        throw std::runtime_error("API fixture deadline");
    if (throwApi)
        throw std::runtime_error("synthetic failure");
    return apiResult;
}
OllamaBridge::RouteResult QueryOllamaRoute(OllamaEndpointSettings const&, OllamaBridge::RouteRequest const& request)
{
    routerAsked.push_back(request);
    routerThreads.push_back(std::this_thread::get_id());
    if (throwRouter)
        throw std::runtime_error("synthetic failure");
    return routerResult;
}
bool OllamaIsRealPlayer(Player* player) { return player && player->human; }
bool OllamaGroupHasRealPlayer(Player*) { return true; }
std::vector<uint64_t> saidToSide;  // VB20b: who spoke in battleground chat, in order.
bool OllamaSayToSide(Player* bot, std::string const& text)
{
    saidToSide.push_back(bot->guid);
    return Routed(text);
}
void OllamaWorldSnapshot::Build()
{
    guildsWithRealPlayer.clear();
    for (Player const& player : players)
        if (player.human && player.guild)
            guildsWithRealPlayer.insert(player.guild);
}
bool OllamaWorldSnapshot::RealPlayerInChannel(Channel*) const { return true; }
void Governor_NoteRateBlocked() { ++rateBlockedCalls; }
std::vector<std::string> starterRows;  // GR28b: the sources of the module's StarterDrop rows
void EventLog::Emit(Player*, EventLog::EventType, char const* source, uint32_t, int64_t)
{
    starterRows.emplace_back(source);
}
// J6e-c: the wake's governor scope is the partner's, keyed by the governor. LC27: a guild's and a channel's are their
// own.
std::string Governor_MakeScopeKey(char const*, uint32_t id, std::string const& name, uint32_t guild, uint32_t)
{
    return !name.empty() ? name + ':' + std::to_string(id) : guild ? 'g' + std::to_string(guild) : "wake-scope";
}

// The typed effect adapter (bridge_effect.cpp) needs playerbots' executor. This double is the closed release gate
// (every command refused without a game read) unless a DS.14 silent-answer test opens it: then it asks the channel's
// authorization once and reports the chosen result only when granted. No lasting plan lives here.
OllamaBridge::EffectResult executorResult = OllamaBridge::EffectResult::Rejected;
OllamaBridge::CommandExecutor& OllamaChat_BridgeCommandExecutor()
{
    struct Closed final : OllamaBridge::CommandExecutor
    {
        std::vector<OllamaBridge::ChannelStepResult> ran;  // LC3b: every step applied, or the one failed step.
        std::vector<OllamaBridge::ChannelStepResult> Steps() const override { return ran; }
        OllamaBridge::EffectResult Execute(OllamaBridge::EffectPhase const&, OllamaBridge::WorldTicket const&,
                                           OllamaBridge::DispatchGuard const&,
                                           OllamaBridge::ChannelCommand const& command,
                                           std::function<bool()> const& authorize) override
        {
            ran.clear();
            if (executorResult == OllamaBridge::EffectResult::Rejected || !authorize())
                return OllamaBridge::EffectResult::Rejected;
            if (executorResult == OllamaBridge::EffectResult::Applied)
                ran.assign(command.steps.size(), {OllamaBridge::ChannelOutcome::Applied, "", ""});
            else if (executorResult == OllamaBridge::EffectResult::Failed)
                ran.assign(1, {OllamaBridge::ChannelOutcome::Failed, "", ""});
            return executorResult;
        }
    };
    static Closed executor;
    return executor;
}

// --- doubles of playerbots' readers -----------------------------------------
namespace
{
// J5f: each state read is 10 points less health, the rest stays fixed; the marker zone shows whether state leaked
// into a capture or a prompt.
unsigned stateFactsCalls = 0;
// LC10: the facts and traits carry markers that show a leak. LCB3c: a nonzero factsTick changes the facts and traits
// of every request.
unsigned factsCalls = 0;
unsigned factsTick = 0;
// Groups-3 GC4: the bot is a random bot (no master), and who asked it to follow (0: nobody).
bool randomBot = false;
uint64_t askedToFollow = 0;
}  // namespace

namespace PlayerbotBridge
{
uint64_t FollowedBy(Player* bot)
{
    Group const* group = bot->GetGroup();
    return CompanyRules::Followed(randomBot ? CompanyRules::Who::RandomBot : CompanyRules::Who::AccountBot,
                                  gameAI.master ? gameAI.master->guid : 0, group ? group->leader : 0, askedToFollow);
}
bool ReadBotState(ObjectGuid const&, ObjectGuid const&, BotStateFacts& facts)
{
    ++stateFactsCalls;
    facts.healthPct = 100.0f - 10.0f * static_cast<float>(stateFactsCalls);
    facts.alive = true;
    facts.zone = "MARKERZONE";
    return true;
}
bool ReadBotFacts(ObjectGuid const&, BotFacts& facts)
{
    ++factsCalls;
    facts.phrase = "MARKERFACT";
    if (factsTick)
        facts.phrase += std::to_string(factsTick);
    return true;
}
bool ReadBotPersonality(ObjectGuid const&, BotPersonality& out)
{
    ++listenersRead;
    out.words = {"MARKERTRAIT"};
    if (factsTick)
        out.words.push_back("trait" + std::to_string(factsTick));
    return true;
}
// J5f-b: the topic reader is not exercised here.
bool ReadBotStateTopic(ObjectGuid const&, BotStateTopic, std::string const&, std::vector<BotStateItem>& items)
{
    items.clear();
    return false;
}
bool ReadPastEvent(ObjectGuid const&, uint32_t, PastEvent& event)
{
    event = {};
    return false;
}
// LC3: the tests install bridge-ability-double.h's index; the adapter's own installer is not run.
std::span<AbilityRow const> AbilityRows() { return {}; }
std::vector<AbilityData> Catalogue() { return {}; }
uint64_t CatalogueHash(std::vector<AbilityData> const&) { return 0; }
char const* KindWord(AbilityKind) { return ""; }
char const* KindWord(ParamKind) { return ""; }
char const* CompletionWord(Completion) { return ""; }
PostMapJoin::PostMapJoin() : _thread(std::this_thread::get_id()) {}
}  // namespace PlayerbotBridge

// The post-map-join token's one construction site is this class's world update; here it runs one dispatcher tick.
class OllamaBotRandomChatter
{
public:
    static void Tick()
    {
        PlayerbotBridge::PostMapJoin const join;
        OllamaDispatch_Update(0, join);
    }
};

namespace
{
bool Observe(OllamaBridge::WorldTicket const&, OllamaBridge::DispatchGuard& guard, OllamaBridge::CaptureMiss&)
{
    guard = gameGuard;
    ++observeCalls;
    if (revokeOnObserve && observeCalls >= revokeOnObserve)
        guard.authority = false;
    if (changeScopeOnObserve && observeCalls == changeScopeOnObserve)
        ChangeScope();
    return true;
}
}  // namespace

namespace
{
void ChangeScope()
{
    auto now = OllamaBridge::Now();
    if (scopeChange < 2)
        g_bridgeWorld.InvalidateScope(gameGuard.scope.botGuid, gameGuard.scope.contextId);
    else if (scopeChange < 4)
    {
        // Expire only the heartbeat, without an Expire sweep or a request deadline change.
        if (scopeChange == 2)
            now.unixMs -= OllamaBridge::WorldLivenessMs + 1;
        else
            now.steadyMs -= OllamaBridge::WorldLivenessMs + 1;
        Check(g_bridgeWorld.ObserveScope(gameGuard.scope, now), "backdated heartbeat installed");
    }
    else
    {
        now.unixMs += OllamaBridge::WorldLivenessMs + 1;
        now.steadyMs += OllamaBridge::WorldLivenessMs + 1;
        g_bridgeWorld.Expire(now);
    }
    if (scopeChange == 1 || scopeChange == 4)
        Check(g_bridgeWorld.ObserveScope(gameGuard.scope, now), "same-value scope reobserved");
}

void Reset()
{
    adapterMode = false;
    OllamaChat_BridgeReset();
    g_queue.clear();
    g_done.clear();
    Check(OllamaBridge::DispatchSlot::Used() == 0, "all physical slots disposed");
    config = {};
    config.bridge = {"fixture", "codex", "http://127.0.0.1:47800", "synthetic-game-link-bearer-only"};
    // LCB6b: the channel runs whenever the bridge does, so the fixture opens it as OllamaDispatch_BridgeConfigured
    // does. ChannelPolicy never rebinds its previous epoch, so every fixture selects its own.
    static unsigned fixtures = 0;
    std::string const epoch = "epoch-r" + std::to_string(++fixtures);
    g_bridgeWorld.Configured(true, config.bridge, epoch);
    Check(g_bridgeWorld.ObserveDrain(true), "selected");
    g_bridgeChannel.Configure(true);
    Check(g_bridgeChannel.Activate(), "channel open");
    g_bridgeGeneration = g_bridgeWorld.Generation();
    gameGuard = {};
    gameGuard.scope = {1, "fixture", "codex", epoch, 11, 22, "conversation", "party", "visible", "c1", "m1"};
    gameGuard.source = OllamaBridge::DispatchSource::Party;
    gameGuard.speakerGuid = 33;
    gameGuard.groupGuid = 99;
    gameGuard.phaseMask = 1;
    gameGuard.audience = {11, 22, 33};
    gameGuard.humanSpeaker = true;
    gameGuard.authority = true;
    gameGuard.perceptible = true;
    gameGuard.audienceOnline = true;
    gameGuard.nonRaid = true;
    Check(g_bridgeWorld.ObserveScope(gameGuard.scope, OllamaBridge::Now()), "scope observed");
    g_bridgeObserver = Observe;
    g_running = true;
    g_MaxQueueDepth = 64;
    g_GlobalMessagesPerMinute = 40;
    g_EnableTypingSimulation = false;
    apiResult = {};
    apiResult.ok = true;
    apiResult.text = "Ready when you are.";
    apiCalls = 0;
    apiBlocked = false;
    apiEntered = false;
    throwApi = false;
    routeCalls = rateBlockedCalls = observeCalls = revokeOnObserve = 0;
    g_lineCeiling = {};
    changeScopeOnObserve = scopeChange = 0;
    routedText.clear();
    routed.clear();
    routeFailAt = 0;
}

bool Submit(bool addressed = true, std::string memory = {}, int64_t lifetimeMs = 1000)
{
    OllamaChatRequest request;
    request.botGuid = gameGuard.scope.botGuid;  // 11 except in the DS.14 silent tests (one bot per command).
    request.targetGuid = 33;
    request.botName = "Bot";
    request.source = gameGuard.source == OllamaBridge::DispatchSource::Say       ? SRC_SAY_LOCAL
                     : gameGuard.source == OllamaBridge::DispatchSource::Whisper ? SRC_WHISPER_LOCAL
                                                                                 : SRC_PARTY_LOCAL;
    request.directAddress = addressed;
    request.scopeKey = "party-99";
    OllamaBridge::Context input;
    input.speakerGuid = 33;
    input.channel = gameGuard.scope.channel;
    input.text = "Are you ready?";
    input.directAddress = addressed;
    input.memory = std::move(memory);
    return OllamaDispatch_SubmitBridge(std::move(request), gameGuard.scope, std::move(input), gameGuard, lifetimeMs);
}

Completion Finish()
{
    Task task = std::move(g_queue.front());
    g_queue.pop_front();
    RunBridgeTask(task);
    Completion done = std::move(g_done.front());
    g_done.pop_front();
    return done;
}

void GuardTests()
{
    Reset();
    Check(Submit(), "separate speaker and controller admitted");
    auto const& ticket = g_queue.front().request.bridgeTicket;
    auto const captured = gameGuard;
    auto const now = OllamaBridge::Now();
    Check(OllamaBridge::DispatchGuardCurrent(ticket, captured, gameGuard, now), "exact current guard");
    auto reject = [&](OllamaBridge::DispatchGuard changed, char const* label)
    { Check(!OllamaBridge::DispatchGuardCurrent(ticket, captured, changed, now), label); };
    auto changed = captured;
    changed.authority = false;
    reject(changed, "authority lost");
    changed = captured;
    changed.scope.controllerGuid = 44;
    reject(changed, "controller changed");
    changed = captured;
    changed.groupGuid = 100;
    reject(changed, "different exact group");
    changed = captured;
    changed.nonRaid = false;
    reject(changed, "raid forbidden");
    changed = captured;
    changed.perceptible = false;
    reject(changed, "stealth/hearing loss");
    changed = captured;
    changed.audienceOnline = false;
    reject(changed, "audience logout");
    changed = captured;
    changed.audience.push_back(44);
    reject(changed, "audience addition");
    changed = captured;
    changed.instanceId = 2;
    reject(changed, "instance changed");
    changed = captured;
    changed.mapId = 2;
    reject(changed, "map changed");
    changed = captured;
    changed.phaseMask = 2;
    reject(changed, "phase changed");
    changed = captured;
    changed.scope.membershipRevision = "m2";
    reject(changed, "membership revision changed");
    changed = captured;
    changed.humanSpeaker = false;
    reject(changed, "bot-origin forbidden");
    changed = captured;
    changed.place = {1, "General - Westfall"};
    reject(changed, "channel changed");
    Check(
        !OllamaBridge::DispatchGuardCurrent(ticket, captured, captured, {ticket.request.deadline.unixMs, now.steadyMs}),
        "UTC deadline");
    Check(
        !OllamaBridge::DispatchGuardCurrent(ticket, captured, captured, {now.unixMs, ticket.request.deadline.steadyMs}),
        "steady deadline");

    Reset();
    gameGuard.source = OllamaBridge::DispatchSource::Say;
    gameGuard.scope.channel = "direct";
    gameGuard.scope.contextId = "say";
    Check(g_bridgeWorld.ObserveScope(gameGuard.scope, OllamaBridge::Now()), "say scope observed");
    Check(!Submit(false) && g_queue.empty(), "a say that is not addressed needs a reason");
    Check(Submit(), "an addressed say needs none");
}

// LC24: a bot that joins the asker's group (or leaves one) in its answer still says its line; a party line needs its
// group unchanged.
void GroupChangeTests()
{
    using OllamaBridge::DispatchSource;
    for (auto const source : {DispatchSource::Whisper, DispatchSource::Say, DispatchSource::Party})
    {
        bool const party = source == DispatchSource::Party;
        for (auto const& [before, after] : {std::pair{0u, 99u}, std::pair{99u, 0u}, std::pair{99u, 100u}})
        {
            if (party && !before)
                continue;  // No party line without a group.
            Reset();
            gameGuard.source = source;
            gameGuard.groupGuid = before;
            gameGuard.nonRaid = before != 0;
            if (!party)
            {
                gameGuard.scope.channel = "direct";
                gameGuard.scope.contextId = "direct-33";
                gameGuard.audience = {11, 33};
                Check(g_bridgeWorld.ObserveScope(gameGuard.scope, OllamaBridge::Now()), "direct scope observed");
            }
            Check(Submit(), "group change: the line is admitted");
            auto done = Finish();
            gameGuard.groupGuid = after;
            gameGuard.nonRaid = after != 0;
            bool const prepared = PrepareBridge(done);
            Check(prepared == !party, "group change: only a party line is dropped");
            if (prepared)
                DeliverBridge(done, {});
            Check(routeCalls == (party ? 0u : 1u), "group change: the words of a direct line arrive once");
        }
    }
}

void AdmissionTests()
{
    Reset();
    g_bridgeObserver = nullptr;
    Check(!Submit() && !apiCalls && !OllamaBridge::DispatchSlot::Used(), "unbound fails closed");
    g_bridgeObserver = Observe;
    Check(!Submit(true, std::string(8193, 'x')), "actual builder rejects oversize context");
    Check(Submit(), "bound request admitted");
    auto const original = config;
    config.bridge.token = "synthetic-game-link-bearer-rotated";
    auto done = Finish();
    Check(apiCalls == 1 && observedSettings.bridge.token == original.bridge.token,
          "worker uses immutable full snapshot");
    g_bridgeWorld.Configured(true, config.bridge, "epoch-2");
    g_bridgeGeneration = 0;
    Check(!PrepareBridge(done) && !routeCalls, "token reload rejects before delivery");
}

void CapacityTests()
{
    // LC.38: no fixed count of reservations or slots; the generation queue's depth is the bound, and a full queue
    // stages its bounded terminal (the outage line) as before.
    Reset();
    g_MaxQueueDepth = 200;
    for (unsigned i = 0; i < 200; ++i)
        Check(Submit(), "LC.38: 200 generations admitted, no slot cap");
    Check(g_queue.size() == 200 && g_done.empty() && OllamaBridge::DispatchSlot::Used() == 200,
          "every queued task holds its physical slot");
    auto now = OllamaBridge::Now();
    now.unixMs += 1001;
    now.steadyMs += 1001;
    g_bridgeWorld.Expire(now);
    Check(!g_bridgeWorld.Pending() && OllamaBridge::DispatchSlot::Used() == 200, "expiry retains physical queue slots");
    g_queue.pop_front();
    Check(OllamaBridge::DispatchSlot::Used() == 199, "actual disposal releases exactly one slot");
    g_queue.clear();
    Check(!OllamaBridge::DispatchSlot::Used(), "queue disposal frees slots");
    Reset();
    g_MaxQueueDepth = 1;
    Check(Submit() && Submit(), "queue full stages bounded terminal");
    Check(g_queue.size() == 1 && g_done.size() == 1 && OllamaBridge::DispatchSlot::Used() == 2, "staging counted");
    auto done = std::move(g_done.front());
    g_done.pop_front();
    Check(PrepareBridge(done), "queue-full completes Reserved ticket");
    DeliverBridge(done, {});
    DeliverBridge(done, {});
    Check(routeCalls == 1 && routedText == OllamaBridge::DispatchOutageText() && apiCalls == 0,
          "queue-full outage once, no provider retry");
}

void PublicationTest()
{
    Reset();
    Check(Submit() && Submit(), "two generations queued");
    Task task = std::move(g_queue.front());
    g_queue.pop_front();
    RunBridgeTask(task);
    Check(OllamaBridge::DispatchSlot::Used() == 2 && g_done.size() == 1, "publication keeps its slot owned");
    Check(!task.bridgeSlot && !task.request.bridgeGeneration && task.request.bridgeSettings.bridge.token.empty() &&
              task.request.bridgeTicket.request.input.text.empty() && task.request.bridgeGuard.audience.empty(),
          "published completion leaves no worker request payload");
    g_bridgeWorld.Cancel(g_done.front().request.bridgeTicket);
    g_done.clear();
    Check(OllamaBridge::DispatchSlot::Used() == 1, "completion disposal releases exactly its slot");
    Check(!task.request.bridgeGeneration && task.request.bridgeTicket.request.input.text.empty(),
          "old worker remains alive but empty after replacement admission");
}

void ClaimedScopeTests()
{
    using OllamaBridge::WorldOutcome;
    for (auto outcome : {WorldOutcome::Success, WorldOutcome::Unavailable})
    {
        for (unsigned change = 0; change < 5; ++change)
        {
            // CN4b: a reply is captured twice, when it is prepared (1) and when it is due (2); 3 is never reached.
            for (unsigned boundary = 1; boundary <= 3; ++boundary)
            {
                Reset();
                Check(Submit(true, {}, 20000), "long-lived request for short scope heartbeat");
                auto done = Finish();
                done.bridgeOutcome = outcome;
                auto later = OllamaBridge::Now();
                later.unixMs += OllamaBridge::WorldLivenessMs + 1;
                later.steadyMs += OllamaBridge::WorldLivenessMs + 1;
                Check(OllamaBridge::DispatchGuardCurrent(done.request.bridgeTicket, gameGuard, gameGuard, later),
                      "equal game values and request deadline alone still authorize");
                observeCalls = 0;
                changeScopeOnObserve = boundary;
                scopeChange = change;
                Completion replay;
                replay.request = done.request;
                replay.bridgeOutcome = outcome;
                replay.bridgePrepared = true;
                replay.text = "Said again.";
                g_done.push_back(std::move(done));
                OllamaBotRandomChatter::Tick();  // Prepares and delivers a reply that has no typing delay.
                unsigned const said = boundary > 2 ? 1u : 0u;
                Check(routeCalls == said && observeCalls == std::min(boundary, 2u),
                      "scope loss at either capture ends the reply; there is no third capture");
                Check(!g_bridgeWorld.Pending() && g_done.empty(), "every exit releases the policy claim");
                Check(g_bridgeWorld.ObserveScope(gameGuard.scope, OllamaBridge::Now()), "refresh after terminal exit");
                DeliverBridge(replay, {});
                Check(routeCalls == said, "same-value scope cannot replay disposed claim");
            }
        }
    }
    // A reply that waits for its typing delay keeps its place; only the capture at its due time decides.
    for (bool lost : {true, false})
    {
        Reset();
        Check(Submit(true, {}, 20000), "typed reply admitted");
        g_done.push_back(Finish());
        g_EnableTypingSimulation = true;
        observeCalls = 0;
        OllamaBotRandomChatter::Tick();
        Check(observeCalls == 1 && !routeCalls && g_done.size() == 1 && g_done.front().bridgePrepared,
              "typed reply prepared by one capture, not due yet");
        OllamaBotRandomChatter::Tick();
        Check(observeCalls == 1 && g_done.size() == 1, "a waiting reply costs no capture");
        g_done.front().deliverAt = Clock::now();
        revokeOnObserve = lost ? 2 : 0;
        OllamaBotRandomChatter::Tick();
        Check(observeCalls == 2 && routeCalls == (lost ? 0u : 1u) && g_done.empty() && !g_bridgeWorld.Pending(),
              "someone who no longer perceives the bot when the reply is due hears nothing");
    }
    Reset();
    Check(Submit(), "one-shot claim admitted");
    auto done = Finish();
    Check(PrepareBridge(done), "one-shot claim prepared");
    auto const& ticket = done.request.bridgeTicket;
    auto const now = OllamaBridge::Now();
    Check(g_bridgeWorld.Consume(ticket, now) && g_bridgeWorld.Current(ticket, now), "claim retains authorization");
    Check(!g_bridgeWorld.Consume(ticket, now) && !g_bridgeWorld.Complete(ticket, WorldOutcome::Success, now),
          "claim cannot be consumed or completed again");
    DeliverBridge(done, {});
    Check(!routeCalls, "reentrant delivery cannot reuse terminal claim");
    g_bridgeWorld.Cancel(ticket);
    Check(!g_bridgeWorld.Current(ticket, now) && !g_bridgeWorld.Pending(), "claim disposal ends authorization");
}

void TerminalTests()
{
    using OllamaBridge::WorldOutcome;
    for (auto outcome : {WorldOutcome::Unavailable, WorldOutcome::Timeout, WorldOutcome::Malformed, WorldOutcome::Empty,
                         WorldOutcome::Filtered, WorldOutcome::QueueFull})
    {
        Reset();
        Check(Submit(), "fallback admission");
        auto done = Finish();
        done.bridgeOutcome = outcome;
        Check(PrepareBridge(done), "eligible fallback prepared");
        DeliverBridge(done, {});
        DeliverBridge(done, {});
        Check(routeCalls == 1 && routedText == OllamaBridge::DispatchOutageText(), "fixed one-shot routed outage");
        Check(OllamaBridge::DispatchTerminal(outcome, false) == OllamaBridge::TerminalAction::Silence,
              "unaddressed failures silent");
    }
    Reset();
    Check(Submit(), "success admission");
    auto done = Finish();
    Check(PrepareBridge(done), "success prepared");
    Check(!g_bridgeWorld.Complete(done.request.bridgeTicket, WorldOutcome::Success, OllamaBridge::Now()),
          "duplicate completion rejected");
    DeliverBridge(done, {});
    Check(routeCalls == 1 && routedText == apiResult.text, "success text preserved");
    done = {};
    Reset();
    apiResult.text = "the server poured ale";
    Check(Submit(), "former forbidden word admission");
    done = Finish();
    Check(PrepareBridge(done), "former forbidden word prepared");
    DeliverBridge(done, {});
    Check(routeCalls == 1 && routedText == "the server poured ale", "former forbidden word delivered whole");
    done = {};
    Reset();
    apiResult.text = "\xF0\x9F\x8D\xBA";
    Check(Submit(), "emoji-only admission");
    done = Finish();
    Check(PrepareBridge(done) && done.text == OllamaBridge::DispatchOutageText(), "empty client text yields outage");
    done = {};
    Reset();
    Check(Submit(), "delayed admission");
    done = Finish();
    g_EnableTypingSimulation = true;
    Check(PrepareBridge(done) && done.deliverAt > Clock::now(), "typing staged without sleep");
    auto const typedUntil = done.deliverAt - Clock::now();
    Check(typedUntil <= std::chrono::milliseconds(750), "typing ends before the turn's deadline");
    auto later = OllamaBridge::Now();
    later.unixMs += 1001;
    later.steadyMs += 1001;
    g_bridgeWorld.Expire(later);
    Check(OllamaBridge::DispatchSlot::Used() == 1, "delayed expiry retains slot until disposal");
    DeliverBridge(done, {});
    Check(!routeCalls, "delayed expiry produces no effects");
    done = {};
    Reset();
    Check(Submit(), "guard recheck admission");
    done = Finish();
    Check(PrepareBridge(done), "guard recheck prepared");
    observeCalls = 0;
    revokeOnObserve = 1;
    DeliverBridge(done, {});
    Check(!routeCalls && !g_bridgeWorld.Pending(), "the due capture blocks the route and ends the request");
    done = {};
    Reset();
    Check(Submit(), "cancel admission");
    done = Finish();
    done.bridgeOutcome = WorldOutcome::Cancelled;
    Check(!PrepareBridge(done) && !routeCalls, "cancelled silent");
    done = {};
    Reset();
    Check(Submit(), "exception admission");
    throwApi = true;
    done = Finish();
    Check(PrepareBridge(done) && done.text == OllamaBridge::DispatchOutageText() && apiCalls == 1,
          "exception becomes one fixed outage");
}

void DrainTest()
{
    Reset();
    Check(Submit(), "worker drain admission");
    apiBlocked = true;
    std::thread worker(WorkerLoop);
    bool entered;
    {
        std::unique_lock lock(apiMutex);
        entered = apiCv.wait_for(lock, std::chrono::seconds(3), [] { return apiEntered; });
    }
    bool const counted = g_bridgeInFlight == 1 && OllamaBridge::DispatchSlot::Used() == 1;
    config.bridge.token = "synthetic-game-link-bearer-new";
    g_bridgeWorld.Configured(true, config.bridge, "epoch-2");
    g_bridgeGeneration = 0;
    bool const waits = !g_bridgeWorld.ObserveDrain(g_bridgeInFlight == 0);
    {
        std::lock_guard lock(g_queueMutex);
        g_running = false;
    }
    {
        std::lock_guard lock(apiMutex);
        apiBlocked = false;
    }
    apiCv.notify_all();
    g_queueCv.notify_all();
    worker.join();
    Check(entered && counted && waits, "cancellation is not actual worker drain");
    Check(!g_bridgeInFlight && !OllamaBridge::DispatchSlot::Used() && g_done.empty(),
          "stale worker disposes actual payload before drain");
    Check(g_bridgeWorld.ObserveDrain(true), "actual drain permits selection");
}

void AdapterFixture()
{
    Reset();
    g_bridgeWorld.InvalidateScope(gameGuard.scope.botGuid, gameGuard.scope.contextId);
    adapterMode = true;
    secondBot = false;
    party = {};
    for (unsigned i = 0; i < std::size(players); ++i)
    {
        players[i] = {};
        players[i].guid = (i + 1) * 11;
        players[i].human = i != 0;
        players[i].name = "Person" + std::to_string(i);
        players[i].group = &party;
    }
    gameAI = {};
    gameAI.master = &players[1];
    randomBot = false;
    askedToFollow = 0;
    g_Enable = g_EnableWhisperReplies = true;
    g_DisableForParty = g_DisableForSayYell = g_DisableForGuild = false;
    g_SayDistance = 25.0f;
    g_YellDistance = 100.0f;
    g_bridgeObserver = OllamaChat_BridgeObserve;
}

bool AdapterSubmit(ChatChannelSourceLocal source = SRC_PARTY_LOCAL, std::string text = "A public question.")
{
    return BridgeSubmit(&players[0], &players[2], source, text, true, "party-99");
}

// DS.14 (b): one typed act on the generation's own route, as the bridge sends it before the terminal result.
void SendAct(OllamaBridge::WorldTicket const& ticket, OllamaBridge::EffectResult result)
{
    executorResult = result;
    nlohmann::json const act = {
        {"version", 1},
        {"instance", ticket.scope.instance},
        {"provider", ticket.scope.provider},
        {"epoch", ticket.scope.epoch},
        {"requestId", ticket.request.requestId},
        {"deadlineUnixMs", ticket.request.deadline.unixMs},
        {"type", "command"},
        {"commandId", "act-" + ticket.request.requestId},  // Ids are once per epoch.
        {"issuerGuid", std::to_string(ticket.scope.controllerGuid)},
        {"botGuid", std::to_string(ticket.scope.botGuid)},
        {"steps", nlohmann::json::array({{{"act", "follow"}, {"params", nlohmann::json::object()}}})}};
    auto const receipt = std::make_shared<OllamaBridge::ChannelAnswer>();
    auto const before = g_bridgeChannel.Commands();
    Check(g_bridgeChannel.Receive(ticket.request.requestId, act.dump(), receipt) == OllamaBridge::ChannelError::None,
          "DS.14: the act was received on the generation route");
    OllamaBotRandomChatter::Tick();  // One world tick takes the act.
    Check(g_bridgeChannel.Commands().proposed == before.proposed + 1, "DS.14: the act was decided");
    std::unique_ptr<OllamaBridge::ChannelPacket> packet;
    char const* const outcome = result == OllamaBridge::EffectResult::Applied  ? "applied"
                                : result == OllamaBridge::EffectResult::Failed ? "failed"
                                                                               : "rejected";
    Check(receipt->Wait(std::chrono::steady_clock::now(), packet) && packet &&
              packet->error == OllamaBridge::ChannelError::None &&
              nlohmann::json::parse(packet->body).at("outcome") == outcome,
          "DS.14: the bridge sees the act's outcome");
    executorResult = OllamaBridge::EffectResult::Rejected;
}

// The channel binds an epoch once (ChannelPolicy never reuses one); Reset keeps the same selected identity.
void OpenChannel()
{
    if (!g_bridgeChannel.Activate())
        g_bridgeChannel.Configure(true);
    Check(g_bridgeChannel.Activate(), "DS.14: game link channel open");
}

// GR28b: an announcement through the production adapter. A conversation that waits for an answer and the used up
// ceiling keep it for a later pass, counted once; one no longer true is never sent; one that ran out writes `unheard`
void AnnounceTests()
{
    using StarterRules::Kind;
    AdapterFixture();
    OpenChannel();
    uint64_t seq = 0;
    auto const offer = [&seq](Kind kind, uint64_t age)
    {
        StarterRules::Entry entry;
        entry.Seq = ++seq;
        entry.Bot = static_cast<uint32_t>(players[0].guid);
        entry.StarterKind = kind;
        entry.Where = StarterRules::Scope::Party;
        entry.AtMs = StarterNowMs() - age;
        StarterMgr::Queue = {entry};
    };
    StarterMgr::Listening = {players[2].GetGUID()};
    auto const answerAll = []
    {
        auto done = Finish();
        Check(PrepareBridge(done), "GR28b: line prepared");
        DeliverBridge(done, {});
    };

    Check(AdapterSubmit(SRC_PARTY_LOCAL, "Where are we going?"), "GR28b: the conversation waits for an answer");
    offer(Kind::Answer, 0);
    OllamaChat_BridgeStarters();
    OllamaChat_BridgeStarters();
    Check(g_queue.size() == 1, "GR28b: no cause turn while the conversation waits");
    answerAll();
    OllamaChat_BridgeStarters();
    Check(g_queue.size() == 1 && !g_queue.back().request.bridgeTicket.request.input.cause.empty(),
          "GR28b: the announcement is sent after the answer");
    answerAll();
    OllamaChat_BridgeStarters();
    Check(g_queue.empty(), "GR28b: and only once");

    g_GlobalMessagesPerMinute = 1;
    rateBlockedCalls = 0;
    offer(Kind::Answer, 0);
    OllamaChat_BridgeStarters();
    OllamaChat_BridgeStarters();
    Check(g_queue.empty() && rateBlockedCalls == 1, "GR28b: refused at the ceiling, counted once");
    g_GlobalMessagesPerMinute = 0;
    OllamaChat_BridgeStarters();
    Check(g_queue.size() == 1, "GR28b: sent once the ceiling allows");
    answerAll();

    offer(Kind::Wish, 0);  // the board holds no wish of this bot
    OllamaChat_BridgeStarters();
    Check(g_queue.empty() && starterRows.empty(), "GR28b: a wish no longer true is not sent");
    offer(Kind::Answer, OllamaStarters::ANNOUNCE_MS + 1);
    OllamaChat_BridgeStarters();
    Check(g_queue.empty() && starterRows == std::vector<std::string>{"unheard"}, "GR28b: one that ran out is unheard");

    // One that needs somebody between maps waits like a busy one, and is written as unheard when it runs out
    starterRows.clear();
    for (std::size_t const away : {std::size_t{1}, std::size_t{0}})
    {
        players[away].inWorld = false;
        offer(Kind::Answer, 0);
        OllamaChat_BridgeStarters();
        Check(g_queue.empty() && starterRows.empty(), "an announcement waits for a loading screen");
        players[away].inWorld = true;
        OllamaChat_BridgeStarters();
        Check(g_queue.size() == 1, "and is sent after it");
        answerAll();
    }

    // GR23a: a party member hears an announcement at any distance; chatter and a human's line keep the radius
    starterRows.clear();
    players[2].visible = false;
    players[2].distance = 1000;
    offer(Kind::Kill, 0);
    OllamaChat_BridgeStarters();
    Check(g_queue.empty(), "GR23a: chatter out of range is dropped");
    Check(!AdapterSubmit(), "GR23a: a human's party line out of range is still refused");
    offer(Kind::Answer, 0);
    OllamaChat_BridgeStarters();
    Check(g_queue.size() == 1, "GR23a: a party announcement is sent at any distance");
    g_bridgeBindings[0].heartbeat.steadyMs = 1;
    OllamaChat_BridgeRefresh();
    routeCalls = 0;
    answerAll();
    Check(routeCalls == 1, "GR23a: and its line is delivered");

    // A say announcement out of hearing waits like a busy one, and is written as unheard when it runs out
    auto const offerSay = [&offer](uint64_t age)
    {
        offer(Kind::Answer, age);
        StarterMgr::Queue[0].Where = StarterRules::Scope::Say;
    };
    offerSay(0);
    OllamaChat_BridgeStarters();
    Check(g_queue.empty() && starterRows.empty(), "GR23a: a say announcement out of range waits");
    players[2].visible = true;
    players[2].distance = 0;
    OllamaChat_BridgeStarters();
    Check(g_queue.size() == 1, "GR23a: and is sent once in range");
    answerAll();
    players[2].distance = 1000;
    offerSay(OllamaStarters::ANNOUNCE_MS - 500);
    OllamaChat_BridgeStarters();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    OllamaChat_BridgeStarters();
    Check(g_queue.empty() && starterRows == std::vector<std::string>{"unheard"},
          "GR23a: one that stays out of range is unheard");
    StarterMgr::Listening.clear();
    StarterMgr::Queue.clear();
    g_GlobalMessagesPerMinute = 40;
}

void SilentTests()
{
    using namespace OllamaBridge;
    // A silent answer stands only after an authorized attempt (Applied or Failed) on its own route: no line, no
    // outage, completed and consumed once, counted. Otherwise it is no answer: Empty, so the outage
    // line for an addressed human and silence otherwise. Each case uses its own bot (the 2 s command interval).
    struct Case
    {
        char const* label;
        std::optional<EffectResult> act;
        bool addressed;
        uint64_t bot;
        bool stands;
    };
    for (auto const& c :
         {Case{"applied", EffectResult::Applied, true, 12, true}, Case{"failed", EffectResult::Failed, false, 13, true},
          Case{"rejected", EffectResult::Rejected, true, 14, false},
          Case{"rejected, unaddressed", EffectResult::Rejected, false, 15, false},
          Case{"no command", std::nullopt, true, 16, false},
          Case{"no command, unaddressed", std::nullopt, false, 17, false}})
    {
        Reset();
        gameGuard.scope.botGuid = c.bot;
        gameGuard.audience = {c.bot, 22, 33};
        Check(g_bridgeWorld.ObserveScope(gameGuard.scope, Now()), "DS.14: silent fixture scope observed");
        OpenChannel();
        Check(Submit(c.addressed), "DS.14: silent fixture admitted");
        auto const ticket = g_queue.front().request.bridgeTicket;
        if (c.act)
            SendAct(ticket, *c.act);
        apiResult = {};
        apiResult.ok = true;
        apiResult.silent = true;
        auto done = Finish();
        Check(done.bridgeOutcome == WorldOutcome::Silent && done.text.empty(), "DS.14: the worker maps silent");
        g_EnableTypingSimulation = true;
        uint64_t const counted = g_bridgeSilent;
        bool const prepared = PrepareBridge(done);
        if (c.stands)
        {
            Check(prepared && done.bridgeOutcome == WorldOutcome::Silent && done.text.empty() &&
                      done.deliverAt <= std::chrono::steady_clock::now(),
                  "DS.14: a silent answer after an act stands, without outage text or typing delay");
            Check(!g_bridgeWorld.Complete(ticket, WorldOutcome::Success, Now()), "DS.14: the silent ticket completed");
            DeliverBridge(done, {});
            DeliverBridge(done, {});
            Check(!routeCalls && g_bridgeSilent == counted + 1, "DS.14: no line; counted once");
            Check(!g_bridgeWorld.Current(ticket, Now()) && !g_bridgeWorld.Pending(), "DS.14: the claim is disposed");
        }
        else if (c.addressed)
        {
            Check(prepared && done.bridgeOutcome == WorldOutcome::Empty && done.text == DispatchOutageText(),
                  "DS.14: silence without an act is no answer: the outage line for an addressed human");
            DeliverBridge(done, {});
            Check(routeCalls == 1 && routedText == DispatchOutageText() && g_bridgeSilent == counted,
                  "DS.14: the outage line is routed and not counted silent");
        }
        else
        {
            Check(!prepared && !routeCalls && g_bridgeSilent == counted,
                  "DS.14: silence without an act stays silent when not addressed");
            g_bridgeWorld.Cancel(ticket);
        }
        Check(!g_bridgeChannel.Close(ticket), "DS.14: the route was closed by the dispatcher");
    }
    Check(DispatchTerminal(WorldOutcome::Silent, true) == TerminalAction::Silence &&
              DispatchTerminal(WorldOutcome::Silent, false) == TerminalAction::Silence,
          "DS.14: a silent outcome never maps to the outage line");

    // The real adapter remembers the exchange as an answer without words, never as quoted speech.
    AdapterFixture();
    OpenChannel();
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Come here."), "DS.14: adapter silent fixture");
    auto const ticket = g_queue.front().request.bridgeTicket;
    SendAct(ticket, EffectResult::Applied);
    apiResult = {};
    apiResult.ok = true;
    apiResult.silent = true;
    auto done = Finish();
    Check(PrepareBridge(done), "DS.14: adapter silent answer prepared");
    DeliverBridge(done, {});
    Check(!routeCalls && g_bridgeBindings.size() == 1 &&
              g_bridgeBindings[0].memory == "Earlier the same speaker said: Come here.\nYou answered without words.",
          "DS.14: the memory records a wordless answer");
    done = {};
    g_bridgeChannel.Configure(false);
    Reset();
}

// WTR4a: what becomes of an answer whose people changed, at either of its two captures. It waits while somebody is only
// missing for the moment, is dropped at once and counted for what no waiting mends, and else is said.
void WaitTests()
{
    using namespace OllamaBridge;
    struct Row
    {
        char const* label;
        ChatChannelSourceLocal source;
        std::function<void()> change;
        std::string_view expected;  // "waits", "said" or the counted reason
    };
    static Group other;
    auto const moved = []
    {
        for (auto& player : players)
            player.map = 2;
    };
    Row const rows[] = {
        {"whisper: the bot loads", SRC_WHISPER_LOCAL, [] { players[0].inWorld = false; }, "waits"},
        {"whisper: the speaker loads", SRC_WHISPER_LOCAL, [] { players[2].inWorld = false; }, "waits"},
        {"whisper: a party member loads", SRC_WHISPER_LOCAL, [] { players[1].inWorld = false; }, "said"},
        {"whisper: the bot on another map", SRC_WHISPER_LOCAL, [] { players[0].map = 2; }, "said"},
        {"whisper: another instance", SRC_WHISPER_LOCAL, [] { players[0].instance = 2; }, "said"},
        {"whisper: another phase", SRC_WHISPER_LOCAL, [] { players[0].phase = 2; }, "said"},
        {"whisper: the speaker logs off", SRC_WHISPER_LOCAL, [] { players[2].online = false; }, "disabled_or_offline"},
        {"whisper: the bot logs off", SRC_WHISPER_LOCAL, [] { players[0].online = false; }, "disabled_or_offline"},
        {"whisper: switched off", SRC_WHISPER_LOCAL, [] { g_EnableWhisperReplies = false; }, "channel_off"},
        {"party: the bot loads", SRC_PARTY_LOCAL, [] { players[0].inWorld = false; }, "waits"},
        {"party: the speaker loads", SRC_PARTY_LOCAL, [] { players[2].inWorld = false; }, "waits"},
        {"party: a member loads", SRC_PARTY_LOCAL, [] { players[1].inWorld = false; }, "waits"},
        {"party: a member on another map", SRC_PARTY_LOCAL, [] { players[1].map = 2; }, "waits"},
        {"party: the speaker in another instance", SRC_PARTY_LOCAL, [] { players[2].instance = 2; }, "waits"},
        {"party: the speaker in another phase", SRC_PARTY_LOCAL, [] { players[2].phase = 2; }, "waits"},
        {"party: a member out of range", SRC_PARTY_LOCAL, [] { players[1].distance = 26; }, "waits"},
        {"party: the speaker out of sight", SRC_PARTY_LOCAL, [] { players[2].visible = false; }, "waits"},
        {"party: all on another map", SRC_PARTY_LOCAL, moved, "changed"},
        {"party: a member logs off", SRC_PARTY_LOCAL, [] { players[1].online = false; }, "audience"},
        {"party: another group", SRC_PARTY_LOCAL, [] { party.guid = 100; }, "changed"},
        {"party: a new member", SRC_PARTY_LOCAL, [] { party.members.push_back({ObjectGuid(44)}); }, "changed"},
        {"party: a new member while another loads", SRC_PARTY_LOCAL,
         []
         {
             players[1].inWorld = false;
             party.members.push_back({ObjectGuid(44)});
         },
         "changed"},
        {"party: the speaker leaves it", SRC_PARTY_LOCAL, [] { players[2].group = nullptr; }, "not_in_group"},
        {"party: the speaker leaves it and loads", SRC_PARTY_LOCAL,
         []
         {
             players[2].group = &other;
             players[2].inWorld = false;
         },
         "not_in_group"},
        {"party: a raid", SRC_PARTY_LOCAL, [] { party.raid = true; }, "raid"},
        {"say: the speaker loads", SRC_SAY_LOCAL, [] { players[2].inWorld = false; }, "waits"},
        {"say: the speaker out of range", SRC_SAY_LOCAL, [] { players[2].distance = 26; }, "waits"},
        {"say: both on another map", SRC_SAY_LOCAL, moved, "changed"}};

    auto const answer = []
    {
        Task task = std::move(g_queue.front());
        g_queue.pop_front();
        RunBridgeTask(task);
    };
    auto const tryNow = []
    {
        for (auto& done : g_done)
            done.deliverAt = {};
        OllamaBotRandomChatter::Tick();
    };
    using Lost = std::map<std::string_view, uint64_t>;
    for (Row const& row : rows)
        for (bool const due : {false, true})
        {
            std::string const label = std::string(due ? "due, " : "prepare, ") + row.label;
            AdapterFixture();
            g_lostAnswers.clear();
            Check(AdapterSubmit(row.source), (label + ": admitted").c_str());
            answer();
            if (due)
            {
                g_EnableTypingSimulation = true;
                OllamaBotRandomChatter::Tick();
                Check(g_done.size() == 1 && g_done.front().bridgePrepared, (label + ": typed").c_str());
            }
            auto const before = std::to_array(players);
            Group const company = party;
            row.change();
            tryNow();
            if (due)
                tryNow();
            if (row.expected == "waits")
            {
                // The refresh meets the same gap: it must keep the scope the answer needs.
                g_bridgeBindings.at(0).heartbeat.steadyMs = 1;
                tryNow();
                Check(!routeCalls && g_done.size() == 1 && g_bridgeBindings.size() == 1 && g_lostAnswers.empty(),
                      (label + ": waits").c_str());
                unsigned const captures = findCalls;
                OllamaBotRandomChatter::Tick();
                Check(findCalls == captures, (label + ": a wait costs no capture on every tick").c_str());
                std::copy(before.begin(), before.end(), players);
                party = company;
                g_EnableTypingSimulation = false;
                tryNow();
                Check(routeCalls == 1 && g_done.empty() && g_lostAnswers.empty() && !g_bridgeWorld.Pending(),
                      (label + ": said once they are back").c_str());
                continue;
            }
            if (row.expected == "said")
            {
                tryNow();
                Check(routeCalls == 1 && g_done.empty() && g_lostAnswers.empty(), (label + ": said").c_str());
                continue;
            }
            Check(!routeCalls && g_done.empty() && !g_bridgeWorld.Pending(), (label + ": dropped at once").c_str());
            Check(g_lostAnswers == Lost{{row.expected, 1}}, (label + ": counted by its reason").c_str());
        }

    // Away until the deadline: counted once, nothing left behind
    AdapterFixture();
    g_lostAnswers.clear();
    Check(AdapterSubmit(), "away: admitted");
    answer();
    players[1].inWorld = false;
    tryNow();
    Check(g_done.size() == 1, "away: waits");
    g_done.front().request.bridgeTicket.request.deadline = {1, 1};
    players[1].inWorld = true;
    tryNow();
    Check(!routeCalls && g_done.empty() && !g_bridgeWorld.Pending() && g_lostAnswers == Lost{{"away", 1}} &&
              OllamaDispatch_GetStats().lostAnswers == g_lostAnswers,
          "away: past the deadline it is dropped and counted");

    // A line the game refuses at the last step is counted too
    AdapterFixture();
    g_lostAnswers.clear();
    Check(AdapterSubmit(SRC_WHISPER_LOCAL), "refused: admitted");
    answer();
    routeFailAt = 1;
    tryNow();
    Check(g_done.empty() && g_lostAnswers == Lost{{"not_sent", 1}}, "refused: counted");

    // Nothing to say is nothing to wait for and no loss
    AdapterFixture();
    g_lostAnswers.clear();
    Check(BridgeSubmit(&players[0], &players[2], SRC_PARTY_LOCAL, "A question.", false, "party-99"),
          "nobody: admitted");
    answer();
    g_done.front().bridgeOutcome = WorldOutcome::Unavailable;
    players[1].inWorld = false;
    tryNow();
    Check(g_done.empty() && g_lostAnswers.empty() && !g_bridgeWorld.Pending(), "a failed answer nobody is owed ends");

    // DS.14: whether the bot acted is told once, by the first of three tries
    AdapterFixture();
    g_lostAnswers.clear();
    players[0].guid = 78;  // A bot no earlier test commanded
    party.members.front().guid = ObjectGuid(78);
    OpenChannel();
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Come here."), "acted: admitted");
    SendAct(g_queue.front().request.bridgeTicket, EffectResult::Applied);
    apiResult.silent = true;
    apiResult.text.clear();
    answer();
    uint64_t const silent = g_bridgeSilent;
    players[2].inWorld = false;
    tryNow();
    tryNow();
    Check(g_done.size() == 1 && g_bridgeSilent == silent, "acted: waits without words");
    players[2].inWorld = true;
    tryNow();
    Check(!routeCalls && g_done.empty() && g_bridgeSilent == silent + 1 && g_lostAnswers.empty(),
          "acted: the act still stands for the answer, no outage line");
    AdapterFixture();
}

void AdapterTests()
{
    using namespace OllamaBridge;
    AdapterFixture();
    Check(AdapterSubmit(), "real adapter admits a party line from a speaker who does not lead the bot");
    auto const& input = g_queue.front().request.bridgeTicket.request.input;
    Check(g_queue.front().request.bridgeTicket.scope.controllerGuid == 33 && input.speakerGuid == 33 &&
              !input.speakerControlsBot && input.memory.empty(),
          "DS.14: the speaker is the partner and does not control the bot");
    Check(input.party.size() == 3 && input.observations.size() == 2 && input.party[0].role.empty() &&
              input.party[0].healthPercent == -1 && !input.party[0].visibleTargetGuid,
          "restricted explicit context excludes legacy prompt, role, victim and private history");
    auto done = Finish();
    Check(PrepareBridge(done), "adapter completion prepared");
    DeliverBridge(done, {});
    Check(g_bridgeBindings[0].memory.find("A public question.") != std::string::npos, "successful exchange remembered");
    done = {};
    Check(AdapterSubmit(), "next same-audience request admitted");
    Check(!g_queue.front().request.bridgeTicket.request.input.memory.empty(), "same-scope memory carried");

    // Each mutation exercises the real adapter through preparation and delivery after a typing delay.
    std::vector<std::function<void()>> losses = {[] { players[2].human = false; },
                                                 [] { players[2].online = false; },
                                                 [] { gameAI.isBot = false; },
                                                 [] { party.guid = 100; },
                                                 [] { party.raid = true; },
                                                 [] { party.members.push_back({ObjectGuid(44)}); },
                                                 [] { players[2].group = nullptr; },
                                                 [] { players[1].group = nullptr; },
                                                 []
                                                 {
                                                     players[3].online = false;
                                                     party.members.push_back({ObjectGuid(44)});
                                                 },
                                                 [] { g_DisableForParty = true; },
                                                 [] { g_Enable = false; },
                                                 [] { g_bridgeBindings[0].idleUntil.unixMs = 1; },
                                                 [] { g_bridgeBindings[0].idleUntil.steadyMs = 1; }};
    for (auto const& lose : losses)
    {
        AdapterFixture();
        Check(AdapterSubmit(), "loss fixture admitted");
        done = Finish();
        g_EnableTypingSimulation = true;
        Check(PrepareBridge(done) && done.deliverAt > std::chrono::steady_clock::now(), "loss fixture typing delay");
        lose();
        DeliverBridge(done, {});
        Check(!routeCalls && g_bridgeBindings.empty(),
              "world loss invalidates before delivery, including scoped memory");
        done = {};
    }
    // LCB3c: a change that is neither the scope nor the audience keeps the in-flight reply. DS.14: who leads the bot
    // is no part of the capture's identity (a follow that makes the partner the bot's master, any other change of
    // master, another group leader); nor is a listener being a bot, or a phase the partner still shares.
    std::vector<std::function<void()>> const kept = {[] { gameAI.master = &players[3]; },
                                                     [] { gameAI.master = &players[2]; },
                                                     [] { gameAI.master = nullptr; },
                                                     []
                                                     {
                                                         gameAI.master = nullptr;
                                                         party.leader = 33;
                                                     },
                                                     [] { players[1].human = false; },
                                                     [] { players[2].phase = 3; }};
    for (auto const& keep : kept)
    {
        AdapterFixture();
        Check(AdapterSubmit(), "kept binding fixture admitted");
        done = Finish();
        Check(PrepareBridge(done), "kept binding fixture prepared");
        keep();
        DeliverBridge(done, {});
        Check(routeCalls == 1 && g_bridgeBindings.size() == 1,
              "LCB3c: a change outside the scope and audience keeps the in-flight reply");
        done = {};
    }
    // DS.14: the speaker is the bot's conversation partner whoever leads it; speakerControlsBot only describes the
    // master or, for a masterless bot, the group leader.
    AdapterFixture();
    Check(BridgeSubmit(&players[0], &players[1], SRC_PARTY_LOCAL, "A public question.", true, "party-99") &&
              g_queue.front().request.bridgeTicket.scope.controllerGuid == 22 &&
              g_queue.front().request.bridgeTicket.request.input.speakerControlsBot,
          "DS.14: the master speaking is the partner and controls the bot");
    AdapterFixture();
    gameAI.master = nullptr;
    Check(AdapterSubmit() && g_queue.front().request.bridgeTicket.scope.controllerGuid == 33 &&
              !g_queue.front().request.bridgeTicket.request.input.speakerControlsBot,
          "DS.14: a masterless bot's non-leader speaker is the partner without control");
    AdapterFixture();
    gameAI.master = nullptr;
    party.leader = 33;
    Check(AdapterSubmit() && g_queue.front().request.bridgeTicket.request.input.speakerControlsBot,
          "DS.14: the leader of a masterless bot controls it");
    for (bool const asked : {false, true})
    {
        AdapterFixture();
        gameAI.master = nullptr;
        party.leader = 33;
        randomBot = true;
        askedToFollow = asked ? 33 : 0;
        Check(AdapterSubmit() && g_queue.front().request.bridgeTicket.request.input.speakerControlsBot == asked,
              "GC4: a random bot follows the leader of its company only once it was asked to");
    }
    AdapterFixture();
    gameAI.master = &players[3];
    players[3].human = false;
    Check(AdapterSubmit() && g_queue.front().request.bridgeTicket.scope.controllerGuid == 33,
          "DS.14: a bot master does not keep the speaker from talking with the bot");
    AdapterFixture();
    players[2].human = false;
    Check(!AdapterSubmit(SRC_WHISPER_LOCAL), "DS.14: a bot speaker is no conversation partner yet (DS.11 later)");
    // DS.14: a far whisper keeps the bot's real group (group queries, marks, group verbs).
    AdapterFixture();
    gameAI.master = nullptr;
    players[2].visible = false;
    players[2].distance = 1000;
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Come here."), "DS.14: a far whisper to an unled bot is admitted");
    {
        auto const& ticket = g_queue.front().request.bridgeTicket;
        auto const& view = g_bridgeBindings.back().view;
        Check(ticket.scope.controllerGuid == 33 && ticket.scope.channel == "direct" && view.guard.groupGuid == 99 &&
                  view.guard.nonRaid && !ticket.request.input.speakerControlsBot &&
                  ticket.request.input.party.size() == 2,
              "DS.14: the far whisper keeps the bot's group");
    }
    done = Finish();
    Check(PrepareBridge(done), "DS.14: far whisper prepared");
    DeliverBridge(done, {});
    Check(routeCalls == 1, "DS.14: far whisper reply delivered");
    done = {};
    // DS.14: an ungrouped bot's whisper has no group; it may still stay on its own.
    AdapterFixture();
    gameAI.master = nullptr;
    players[0].group = nullptr;
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Wait here."), "DS.14: a whisper to an ungrouped bot is admitted");
    {
        auto const& ticket = g_queue.front().request.bridgeTicket;
        auto const& view = g_bridgeBindings.back().view;
        Check(ticket.scope.controllerGuid == 33 && !view.guard.groupGuid && !view.guard.nonRaid &&
                  ticket.request.input.party.size() == 2,
              "DS.14: an ungrouped bot's whisper carries no group");
    }
    // DS.14: an addressed say or yell reaches an unled bot within hearing; party still needs the bot's group.
    AdapterFixture();
    gameAI.master = nullptr;
    Check(AdapterSubmit(SRC_SAY_LOCAL), "DS.14: an addressed say to an unled bot within hearing is captured");
    AdapterFixture();
    gameAI.master = nullptr;
    Check(AdapterSubmit(SRC_YELL_LOCAL), "DS.14: an addressed yell to an unled bot within hearing is captured");
    AdapterFixture();
    players[0].group = nullptr;
    Check(AdapterSubmit(SRC_SAY_LOCAL), "DS.14: an ungrouped bot hears an addressed say");
    AdapterFixture();
    players[0].group = nullptr;
    Check(!AdapterSubmit(), "DS.14: party needs the bot's group");
    // DS.14: a kept binding sends the fresh speakerControlsBot (a follow made the partner the bot's master).
    AdapterFixture();
    gameAI.master = nullptr;
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Follow me.") &&
              !g_queue.front().request.bridgeTicket.request.input.speakerControlsBot,
          "DS.14: fresh control fixture");
    done = Finish();
    Check(PrepareBridge(done), "DS.14: fresh control prepared");
    DeliverBridge(done, {});
    done = {};
    gameAI.master = &players[2];
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Now stay."), "DS.14: the conversation goes on after the follow");
    Check(g_bridgeBindings.size() == 1 && !g_queue.front().request.bridgeTicket.request.input.memory.empty() &&
              g_queue.front().request.bridgeTicket.request.input.speakerControlsBot,
          "DS.14: the kept binding sends the fresh speakerControlsBot");
    AdapterFixture();
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Private whisper."), "direct admitted");
    done = Finish();
    Check(PrepareBridge(done), "private prepared");
    DeliverBridge(done, {});
    done = {};
    Check(AdapterSubmit(), "party after whisper admitted");
    Check(g_queue.back().request.bridgeTicket.request.input.memory.empty(), "private memory never crosses to party");
    g_queue.clear();
    Check(BridgeSubmit(&players[0], &players[1], SRC_WHISPER_LOCAL, "Other speaker", true, "scope"),
          "another direct speaker admitted");
    Check(g_queue.front().request.bridgeTicket.request.input.memory.empty(), "memory separated by speaker");
    AdapterFixture();
    Check(!AdapterSubmit(SRC_RAID_LOCAL), "unsupported raid rejected");
    Check(!BridgeSubmit(&players[0], &players[2], SRC_SAY_LOCAL, "ambient", false, "scope"),
          "unaddressed ambient skipped");
    Check(!AdapterSubmit(SRC_PARTY_LOCAL, std::string(4097, 'x')), "text bound fails closed");
    players[2].name.assign(129, 'x');
    Check(!AdapterSubmit(), "name bound fails closed");
    AdapterFixture();
    players[2].distance = 26;
    Check(!AdapterSubmit(SRC_SAY_LOCAL), "say hearing bound");
    Check(AdapterSubmit(SRC_YELL_LOCAL), "yell uses its own hearing radius");
    done = Finish();
    Check(PrepareBridge(done), "yell prepared");
    g_YellDistance = 20;
    DeliverBridge(done, {});
    Check(!routeCalls, "changed hearing invalidates delayed yell");
    done = {};
    // J5e: a whisper reaches the bot from any distance and out of sight; say and party keep the hearing bound and
    // name the drop.
    AdapterFixture();
    players[2].visible = false;
    players[2].distance = 1000;
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "From afar."), "J5e: an out-of-sight whisper is admitted");
    done = Finish();
    Check(PrepareBridge(done), "J5e: out-of-sight whisper prepared");
    DeliverBridge(done, {});
    Check(routeCalls == 1, "J5e: out-of-sight whisper reply delivered");
    done = {};
    OllamaChat_BridgeRefresh();
    Check(!g_bridgeBindings.empty(), "J5e: the out-of-sight whisper binding survives a refresh");
    for (auto const source : {DispatchSource::Say, DispatchSource::Party})
    {
        OllamaBridge::BindingCapture view;
        CaptureMiss miss;
        Check(!BridgeCapture(players[0].guid, players[2].guid, source, view, miss) && miss.away &&
                  std::string(miss.reason) == "out_of_range",
              "J5e: an out-of-sight say or party line is dropped as out_of_range");
    }
    Check(!AdapterSubmit(SRC_SAY_LOCAL) && !AdapterSubmit(), "J5e: out-of-sight say and party are refused");
    AdapterFixture();
    Check(AdapterSubmit(), "scope renewal fixture");
    done = Finish();
    auto const old = done.request.bridgeTicket;
    players[2].online = false;
    g_bridgeBindings[0].heartbeat.steadyMs = 1;  // LCB3c: the next capture is due.
    OllamaChat_BridgeRefresh();
    players[2].online = true;
    Check(AdapterSubmit(), "fresh eligibility permits new request");
    Check(!(g_queue.front().request.bridgeTicket.scope == old.scope) && !g_bridgeWorld.Current(old, Now()),
          "same values after loss cannot revive old tickets");
    done = {};
    AdapterFixture();
    Check(AdapterSubmit(), "outage memory fixture");
    done = Finish();
    done.bridgeOutcome = WorldOutcome::Unavailable;
    Check(PrepareBridge(done), "outage prepared");
    DeliverBridge(done, {});
    Check(g_bridgeBindings[0].memory.empty(), "outage is not an exchange memory");
    done = {};
    for (unsigned loss = 0; loss < 4; ++loss)
    {
        AdapterFixture();
        Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Private memory marker"), "memory invalidation fixture");
        done = Finish();
        Check(PrepareBridge(done), "memory invalidation prepared");
        DeliverBridge(done, {});
        done = {};
        Check(!g_bridgeBindings[0].memory.empty(), "memory exists before invalidation");
        if (loss == 0)
            players[2].inWorld = false;  // J5e: a whisper ignores distance and sight, not presence
        else if (loss == 1)
            g_bridgeBindings[0].idleUntil.unixMs = 1;
        else if (loss == 2)
            g_bridgeBindings[0].idleUntil.steadyMs = 1;
        else
        {
            g_bridgeWorld.Configured(true, config.bridge, "new-epoch");
            Check(g_bridgeWorld.ObserveDrain(true), "reload selected");
            g_bridgeGeneration = g_bridgeWorld.Generation();
            g_bridgeChannel.Configure(true);  // LCB6b: a reload reopens the channel on the new epoch, as production.
            Check(g_bridgeChannel.Activate(), "reload channel open");
        }
        g_bridgeBindings[0].heartbeat.steadyMs = 1;  // LCB3c: the next capture is due.
        OllamaChat_BridgeRefresh();
        Check(g_bridgeBindings.empty(), "loss or reload erases actual stored memory");
        players[2].inWorld = true;
        Check(AdapterSubmit(SRC_WHISPER_LOCAL), "fresh scope after memory invalidation");
        Check(g_queue.front().request.bridgeTicket.request.input.memory.empty(),
              "fresh scope cannot recover old memory");
    }
    AdapterFixture();
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, std::string(4096, 'x')), "maximum human statement admitted");
    apiResult.text.assign(4096, 'y');
    done = Finish();
    Check(PrepareBridge(done), "maximum exchange prepared");
    DeliverBridge(done, {});
    Check(g_bridgeBindings[0].memory.size() <= 8192 && g_bridgeBindings[0].memory.find('y') == std::string::npos,
          "oversized combined exchange retains bounded human statement only");
    done = {};
    AdapterFixture();
    g_MaxQueueDepth = 0;  // Unbounded here: the bindings are under test, not the queue or the line ceiling.

    g_GlobalMessagesPerMinute = 0;
    for (unsigned i = 1; i < std::size(players); ++i)
        Check(BridgeSubmit(&players[0], &players[i], SRC_WHISPER_LOCAL, "Question", true, "scope"),
              "LC.38: every distinct conversation admitted, no fixed count");
    g_queue.clear();
    Check(!DispatchSlot::Used() && g_bridgeBindings.size() == std::size(players) - 1,
          "LC.38: 69 bindings, more than the old 64, held independently of slots");
    for (auto& binding : g_bridgeBindings)
        binding.idleUntil.steadyMs = 1;
    OllamaChat_BridgeRefresh();
    Check(g_bridgeBindings.empty(), "idle bindings and memory retire within bounded lifetime");
    Check(BridgeSubmit(&players[0], &players[65], SRC_WHISPER_LOCAL, "Question", true, "scope"),
          "expired binding capacity reusable");
    Reset();
}

// J5f (DS.14 (d)): the bot state is read on world for every request, outside the capture. Two messages whose
// state differs only in health keep the same binding (BridgeSame, no renewal) and each request carries its own
// reading; a refresh reads no state; no state value reaches the binding.
void StateTests()
{
    AdapterFixture();
    stateFactsCalls = 0;
    factsCalls = 0;
    Check(AdapterSubmit(SRC_PARTY_LOCAL, "Come here."), "state: first message admitted");
    auto const first = g_queue.back().request.bridgeTicket;
    OllamaChat_BridgeRefresh();
    Check(stateFactsCalls == 1 && g_bridgeBindings.size() == 1, "state: a refresh reads no state");
    Check(AdapterSubmit(SRC_PARTY_LOCAL, "Where are you?"), "state: second message admitted");
    auto const second = g_queue.back().request.bridgeTicket;
    Check(stateFactsCalls == 2 && first.request.input.state && second.request.input.state &&
              first.request.input.state->healthPct == 90.0f && second.request.input.state->healthPct == 80.0f,
          "state: each request carries its own fresh reading");
    Check(second.scope == first.scope && g_bridgeBindings.size() == 1,
          "state: a health-only difference stays BridgeSame (no renewal)");
    auto const leaks = [](std::string const& text) { return text.find("MARKERZONE") != std::string::npos; };
    Check(!g_bridgeBindings[0].view.context.state || !leaks(g_bridgeBindings[0].view.context.state->zone),
          "state: no state value in the binding");
    Check(factsCalls == 2 && first.request.input.facts && second.request.input.facts &&
              second.request.input.facts->phrase == "MARKERFACT" && second.request.input.traits.words.size() == 1,
          "facts: each request reads the facts and traits at submit");
    Check(!g_bridgeBindings[0].view.context.facts && g_bridgeBindings[0].view.context.traits.words.empty(),
          "facts: no fact or trait in the binding");
    g_queue.clear();
}

// LCB3c: a binding is its scope and audience. For 100 world ticks the facts and traits of every request, the bot's
// place and phase, its master, its group's leader and members and the partner's distance change while the partner
// and the audience of a whisper stay: one binding, one scope, its memory kept, and the refresh captured only on the
// ticks whose heartbeat had lapsed (every tenth). Another listener on a party line then ends its binding once.
void BindingTests()
{
    AdapterFixture();
    gameAI.master = nullptr;
    Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Remember me."), "binding: whisper admitted");
    auto const firstTraits = g_queue.back().request.bridgeTicket.request.input.traits.words;
    Completion done = Finish();
    Check(PrepareBridge(done), "binding: whisper prepared");
    DeliverBridge(done, {});
    Check(g_bridgeBindings.size() == 1 && !g_bridgeBindings[0].memory.empty(), "binding: the exchange is remembered");
    auto const scope = g_bridgeBindings[0].view.guard.scope;
    std::vector<std::string> lastTraits;
    unsigned captures = 0;
    bool offBeat = false;
    for (unsigned tick = 1; tick <= 100; ++tick)
    {
        factsTick = tick;
        players[0].map = players[2].map = tick;
        players[0].phase = players[2].phase = 1u << (tick % 4);
        players[2].distance = 30.0f * static_cast<float>(tick);
        gameAI.master = tick % 3 == 0 ? &players[2] : tick % 3 == 1 ? &players[1] : nullptr;
        party.leader = tick % 2 ? 22 : 33;
        if (tick == 30)
            party.members.push_back({ObjectGuid(44)});
        if (tick == 60)
            party.members.pop_back();
        bool const due = tick % 10 == 0;
        if (due)
            g_bridgeBindings[0].heartbeat.steadyMs = 1;
        unsigned const before = findCalls;
        OllamaChat_BridgeRefresh();
        if (findCalls != before)
            ++captures;
        offBeat = offBeat || (findCalls != before && !due);
        if (tick % 25 == 0)
        {
            Check(AdapterSubmit(SRC_WHISPER_LOCAL, "Still there?"), "binding: a later line admitted");
            lastTraits = g_queue.back().request.bridgeTicket.request.input.traits.words;
            done = Finish();
            Check(PrepareBridge(done), "binding: a later line prepared");
            DeliverBridge(done, {});
        }
        Check(g_bridgeBindings.size() == 1 && g_bridgeBindings[0].view.guard.scope == scope,
              "binding: the binding survives facts, traits, place, master and group changes");
    }
    factsTick = 0;
    Check(captures == 10 && !offBeat, "binding: the refresh captured once per lapsed heartbeat, never between");
    Check(!g_bridgeBindings[0].memory.empty() && !lastTraits.empty() && lastTraits != firstTraits,
          "binding: the memory survives while each request carried its own traits");
    Check(g_bridgeBindings[0].view.guard.mapId == 100, "binding: a kept binding holds the fresh capture");
    g_queue.clear();
    done = {};

    AdapterFixture();
    Check(AdapterSubmit(), "binding: party line admitted");
    g_queue.clear();
    auto const partyScope = g_bridgeBindings[0].view.guard.scope;
    party.members.push_back({ObjectGuid(44)});  // players[3] joins the party: another listener.
    unsigned erased = 0;
    for (unsigned tick = 1; tick <= 20; ++tick)
    {
        bool const had = !g_bridgeBindings.empty();
        if (had && tick % 10 == 0)
            g_bridgeBindings[0].heartbeat.steadyMs = 1;
        OllamaChat_BridgeRefresh();
        erased += had && g_bridgeBindings.empty();
    }
    Check(erased == 1, "binding: another listener ends the party binding exactly once");
    Check(AdapterSubmit() && !(g_bridgeBindings[0].view.guard.scope == partyScope) &&
              g_bridgeBindings[0].view.guard.audience.size() == 4,
          "binding: the new audience opens a new binding");
    g_queue.clear();
}

// J6e-c (DS.14 (c)): one act on a route as the bridge sends it; the act's result.
nlohmann::json WakeAct(OllamaBridge::WorldTicket const& ticket, std::string const& id)
{
    executorResult = OllamaBridge::EffectResult::Applied;
    nlohmann::json const act = {
        {"version", 1},
        {"instance", ticket.scope.instance},
        {"provider", ticket.scope.provider},
        {"epoch", ticket.scope.epoch},
        {"requestId", ticket.request.requestId},
        {"deadlineUnixMs", ticket.request.deadline.unixMs},
        {"type", "command"},
        {"commandId", id},
        {"issuerGuid", std::to_string(ticket.scope.controllerGuid)},
        {"botGuid", std::to_string(ticket.scope.botGuid)},
        {"steps", nlohmann::json::array({{{"act", "follow"}, {"params", nlohmann::json::object()}}})}};
    auto const receipt = std::make_shared<OllamaBridge::ChannelAnswer>();
    Check(g_bridgeChannel.Receive(ticket.request.requestId, act.dump(), receipt) == OllamaBridge::ChannelError::None,
          "wake: the act was received on the wake route");
    OllamaBotRandomChatter::Tick();  // One world tick takes the act.
    std::unique_ptr<OllamaBridge::ChannelPacket> packet;
    Check(receipt->Wait(std::chrono::steady_clock::now(), packet) && packet &&
              packet->error == OllamaBridge::ChannelError::None,
          "wake: the act's result is published");
    executorResult = OllamaBridge::EffectResult::Rejected;
    return nlohmann::json::parse(packet->body);
}

// J6e-c (DS.14 (c)): a fired watch opens one unaddressed generation through BridgeSubmit on the partner's
// conversation, with fresh state and the chain's depth and origin; acts on it pass the same command path and rate.
void WakeTests()
{
    using namespace OllamaBridge;
    AdapterFixture();
    players[0].guid = 77;  // A bot no earlier test commanded: the 2 s command interval survives resets.
    party.members.front().guid = ObjectGuid(77);
    OpenChannel();
    stateFactsCalls = 0;
    int64_t const before = Now().unixMs;
    Check(AdapterSubmit(SRC_PARTY_LOCAL, "Come to me once this fight is over."), "wake: chat line admitted");
    auto const line = g_queue.back().request.bridgeTicket;
    Check(line.request.input.wakeCondition.empty() && line.request.input.wakeWatchId.empty() &&
              line.request.input.wakeDepth == 0 && line.request.input.originUnixMs >= before &&
              line.request.input.originUnixMs <= Now().unixMs,
          "wake: a chat line starts its chain now, at depth 0");
    OllamaChat_BridgeRemember(line, "I will.");
    std::string const remembered = g_bridgeBindings.size() == 1 ? g_bridgeBindings[0].memory : std::string();
    Check(remembered.find("Come to me once this fight is over.") != std::string::npos,
          "wake: the chat exchange is remembered");

    Watch watch;
    watch.id = "watch-77";
    watch.botGuid = 77;
    watch.partnerGuid = players[2].guid;
    watch.source = DispatchSource::Party;
    watch.channel = line.scope.channel;
    watch.contextId = line.scope.contextId;
    watch.condition = WatchCondition::CombatEnd;
    watch.depth = 2;
    watch.originUnixMs = line.request.input.originUnixMs - 1000;
    std::size_t queued = g_queue.size();
    Check(Wakes(watch) && g_queue.size() == queued + 1, "wake: a fired watch opens one generation");
    auto const wake = g_queue.back().request.bridgeTicket;
    bool const wakeAddressed = g_queue.back().request.directAddress;
    std::string const wakeScopeKey = g_queue.back().request.scopeKey;
    auto const& input = wake.request.input;
    Check(input.text == "Your fight is over." && input.wakeCondition == "combat_end" && input.wakeWatchId == "watch-77",
          "wake: the fixed in-world sentence and the watch's condition and id");
    Check(!input.directAddress && !wakeAddressed, "wake: never addressed, so a failure stays silent");
    Check(input.wakeDepth == 2 && input.originUnixMs == watch.originUnixMs, "wake: the chain's depth and origin");
    Check(stateFactsCalls == 2 && input.state, "wake: the bot's state is read again for the wake");
    Check(input.facts && input.facts->phrase == "MARKERFACT", "wake: the facts are read for the wake too");
    Check(!input.who.unstored, "wake: the game stores what this bot tells");
    Check(wakeScopeKey == "wake-scope" && wake.scope.botGuid == 77 && wake.scope.controllerGuid == players[2].guid &&
              wake.scope.contextId == line.scope.contextId,
          "wake: the partner's scope key and the same conversation");
    Check(wake.request.deadline.unixMs <= Now().unixMs + 30000, "wake: at most 30 s");

    OllamaChat_BridgeRemember(wake, "On my way.");
    Check(g_bridgeBindings.size() == 1 && g_bridgeBindings[0].memory == remembered,
          "wake: a wake reply is no exchange with the speaker; the earlier one stays remembered");

    Check(WakeAct(wake, "wake-act-1").at("outcome") == "applied",
          "wake: an act on the wake route passes the full command path");
    auto const second = WakeAct(wake, "wake-act-2");
    Check(second.at("outcome") == "rejected" && second.at("reason") == "too_soon",
          "wake: the bot's command interval holds on a wake route");

    auto other = watch;
    other.contextId = "another-conversation";
    queued = g_queue.size();
    Check(!Wakes(other) && g_queue.size() == queued, "wake: a watch of another conversation opens nothing");
    players[0].online = false;
    Check(!Wakes(watch) && g_queue.size() == queued, "wake: the bot gone, nothing opens");
    players[0].online = true;
    players[2].online = false;
    Check(!Wakes(watch) && g_queue.size() == queued, "wake: the partner gone, nothing opens");
    players[2].online = true;

    Check(BridgeSubmit(&players[0], &players[2], SRC_SAY_LOCAL, "Bot, wait for me.", true, "say-key"),
          "wake: an addressed say line admitted");
    storeKnown = false;
    Check(BridgeSubmit(&players[0], &players[2], SRC_SAY_LOCAL, "And now?", true, "say-key") &&
              g_queue.back().request.bridgeTicket.request.input.who.unstored,
          "WTR4b: a character outside the bot accounts says that nothing of it is stored");
    storeKnown = true;
    auto sayWatch = watch;
    sayWatch.id = "watch-say";
    sayWatch.source = DispatchSource::Say;
    sayWatch.contextId = g_queue.back().request.bridgeTicket.scope.contextId;
    sayWatch.condition = WatchCondition::Time;
    queued = g_queue.size();
    Check(Wakes(sayWatch) && g_queue.size() == queued + 1 && g_queue.back().request.source == SRC_SAY_LOCAL &&
              !g_queue.back().request.directAddress &&
              g_queue.back().request.bridgeTicket.request.input.text == "The time you meant to wait has passed.",
          "wake: a say conversation wakes too, unaddressed");

    // A wake failure is silence: no outage line.
    while (g_queue.size() > 1)
        g_queue.pop_front();
    auto const sayWake = g_queue.front().request.bridgeTicket;
    apiResult = {};
    apiResult.ok = false;
    apiResult.error = "bridge_unavailable";
    auto done = Finish();
    Check(!PrepareBridge(done) && !routeCalls, "wake: a failed wake stays silent");
    g_bridgeWorld.Cancel(sayWake);
    done = {};
    g_queue.clear();
    Reset();  // The channel stays open for SilentTests (it binds an epoch once per process).
}
}  // namespace

// GR28a (GR.20): a line with a cause is not paced, and the server-wide ceiling of lines a minute is asked before the
// model.
void CauseLineTests()
{
    using namespace OllamaBridge;
    auto const say = []
    {
        auto done = Finish();
        Check(PrepareBridge(done), "GR28a: line prepared");
        DeliverBridge(done, {});
    };

    AdapterFixture();
    OpenChannel();
    Check(AdapterSubmit(SRC_PARTY_LOCAL, "Come to me once this fight is over."), "GR28a: chat line admitted");
    auto const line = g_queue.back().request.bridgeTicket;
    say();
    Watch watch;
    watch.id = "watch-gr28a";
    watch.botGuid = players[0].guid;
    watch.partnerGuid = players[2].guid;
    watch.source = DispatchSource::Party;
    watch.channel = line.scope.channel;
    watch.contextId = line.scope.contextId;
    watch.condition = WatchCondition::CombatEnd;
    watch.originUnixMs = line.request.input.originUnixMs;
    Check(Wakes(watch), "GR28a: the wake opens");
    say();
    Check(routed.size() == 2, "GR28a: an answer and the wake after it are both said");

    AdapterFixture();
    for (char const* cause : {"I finished the quest.", "I reached a new level."})
    {
        Check(BridgeOpen(&players[0], &players[2], SRC_PARTY_LOCAL, {}, cause, false, "party-99", nullptr, nullptr),
              "GR28a: a cause turn opens");
        say();
    }
    Check(routed.size() == 2, "GR28a: two cause turns in one scope are both said");

    AdapterFixture();
    for (unsigned i = 0; i < g_GlobalMessagesPerMinute; ++i)
    {
        Check(AdapterSubmit(), "GR28a: a request under the ceiling is admitted");
        say();
    }
    Check(!AdapterSubmit() && g_queue.empty() && apiCalls == g_GlobalMessagesPerMinute,
          "GR28a: the request over the ceiling never reaches the model");
    Check(rateBlockedCalls == 1, "GR28a: the refusal is counted");
    unsigned const captures = factsCalls;
    Check(OllamaChat_BridgeWake(watch) == WakeOutcome::NoMinute && rateBlockedCalls == 2 && factsCalls == captures,
          "WTR4b: a wake at the ceiling reads nothing and may wait");
    watch.ceiled = true;
    Check(OllamaChat_BridgeWake(watch) == WakeOutcome::NoMinute && rateBlockedCalls == 2,
          "WTR4b: a watch that waits is counted once");
}

// LC10: a reply over one chat line is two messages in order, and the whole reply is
// remembered; a failed first message sends no second; one that would need three is refused (the outage line
// for an addressed human, silence otherwise) and counted once.
void SplitTests()
{
    using namespace OllamaBridge;
    std::string const first = std::string(199, 'a') + ".";
    std::string const second = std::string(198, 'b') + "!";
    std::string const reply = first + " " + second;
    Reset();
    apiResult.text = reply;
    Check(Submit(), "LC10: split fixture admitted");
    auto done = Finish();
    g_EnableTypingSimulation = true;
    g_TypingSimulationDelayPerChar = 1;
    g_TypingSimulationMaxDelay = 0;
    uint64_t const splits = g_bridgeSplit, refusals = g_bridgeRefusedLong;
    auto const before = std::chrono::steady_clock::now();
    Check(PrepareBridge(done) && done.text == first && done.secondText == second,
          "LC10: the bridge path is not clamped; the reply is split at its sentence end");
    Check(done.deliverAt >= before + std::chrono::milliseconds(100 + reply.size()),
          "LC10: the typing delay covers the whole reply");
    g_TypingSimulationDelayPerChar = 10;
    g_TypingSimulationMaxDelay = 1000;
    DeliverBridge(done, {});
    DeliverBridge(done, {});
    Check(routed == std::vector<std::string>{first, second} && g_bridgeSplit == splits + 1 &&
              g_bridgeRefusedLong == refusals,
          "LC10: two messages in order, once");

    for (unsigned failAt : {1u, 2u})
    {
        done = {};
        Reset();
        apiResult.text = reply;
        Check(Submit(), "LC10: route-failure fixture admitted");
        done = Finish();
        Check(PrepareBridge(done) && !done.secondText.empty(), "LC10: route-failure fixture split");
        routeFailAt = failAt;
        uint64_t const counted = g_bridgeSplit;
        DeliverBridge(done, {});
        DeliverBridge(done, {});
        if (failAt == 1)
            Check(routed.empty() && routeCalls == 1 && g_bridgeSplit == counted,
                  "LC10: a failed first message sends no second");
        else
            Check(routed == std::vector<std::string>{first} && routeCalls == 2 && g_bridgeSplit == counted,
                  "LC10: a failed second message is not counted as a split");
    }

    std::string const three = first + " " + std::string(199, 'c') + ". " + std::string(199, 'd') + ".";
    for (bool addressed : {true, false})
    {
        done = {};
        Reset();
        apiResult.text = three;
        Check(Submit(addressed), "LC10: three-message fixture admitted");
        done = Finish();
        auto const ticket = done.request.bridgeTicket;
        uint64_t const counted = g_bridgeRefusedLong, splitCount = g_bridgeSplit;
        bool const prepared = PrepareBridge(done);
        Check(g_bridgeRefusedLong == counted + 1 && g_bridgeSplit == splitCount,
              "LC10: a reply needing three messages is refused and counted once");
        if (addressed)
        {
            Check(prepared && done.bridgeOutcome == WorldOutcome::Filtered && done.text == DispatchOutageText() &&
                      done.secondText.empty(),
                  "LC10: refused whole; the outage line for an addressed human");
            DeliverBridge(done, {});
            DeliverBridge(done, {});
            Check(routed == std::vector<std::string>{DispatchOutageText()} && g_bridgeRefusedLong == counted + 1,
                  "LC10: only the outage line goes out, once");
        }
        else
        {
            Check(!prepared && !routeCalls, "LC10: refused in silence when not addressed");
            g_bridgeWorld.Cancel(ticket);
        }
    }

    // The real adapter remembers what the bot said: both messages, joined by a space.
    done = {};
    AdapterFixture();
    Check(AdapterSubmit(SRC_PARTY_LOCAL, "Tell me about the mill."), "LC10: adapter split fixture");
    apiResult.text = reply;
    done = Finish();
    Check(PrepareBridge(done), "LC10: adapter split prepared");
    DeliverBridge(done, {});
    Check(routed.size() == 2 && g_bridgeBindings.size() == 1 &&
              g_bridgeBindings[0].memory ==
                  "Earlier the same speaker said: Tell me about the mill.\nYou replied: " + reply,
          "LC10: the memory keeps both parts joined by a space");
    done = {};
    Reset();
}

// LC29c: another bot's line opens one unaddressed turn of speech only, with that bot as the partner, where a person
// of the bot's team hears it; without such a person, by whisper, or once they are gone, nothing is said.
void BotLineTests()
{
    using namespace OllamaBridge;
    auto const fixture = []
    {
        AdapterFixture();
        players[0].guid = 11;
        secondBot = true;
        players[3].human = false;
        party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}, {ObjectGuid(44)}};
    };
    auto const line = [](ChatChannelSourceLocal source, unsigned hearer = 2, unsigned speaker = 3)
    {
        uint64_t const nowMs = StarterNowMs();
        return BridgeBotLine(&players[0], &players[speaker], &players[hearer], source, "Fine weather for it.",
                             {1, "key", nowMs, nowMs, {{static_cast<uint32_t>(players[speaker].guid), 0}}});
    };
    for (auto const source : {SRC_SAY_LOCAL, SRC_YELL_LOCAL, SRC_PARTY_LOCAL})
    {
        fixture();
        Check(line(source), "bot line: admitted where a person hears it");
        auto const& request = g_queue.back().request;
        auto const& input = request.bridgeTicket.request.input;
        auto const& audience = request.bridgeGuard.audience;
        Check(input.speakerBot == "Person3" && input.speechOnly && input.text == "Fine weather for it." &&
                  !input.directAddress && !request.directAddress &&
                  request.bridgeTicket.scope.controllerGuid == players[3].guid,
              "bot line: the bot is the partner, speech only, never addressed");
        Check(!request.bridgeGuard.humanSpeaker && request.bridgeGuard.hearerGuid == players[2].guid &&
                  std::binary_search(audience.begin(), audience.end(), players[2].guid),
              "bot line: the person who hears it is in the audience");
        Check(!line(source), "bot line: a conversation that waits for an answer takes no second line");
        Completion done = Finish();
        Check(PrepareBridge(done), "bot line: the answer is prepared");
        DeliverBridge(done, {});
        Check(routeCalls == 1, "bot line: the answer goes out");
    }
    fixture();
    Check(!line(SRC_WHISPER_LOCAL), "bot line: bots never whisper to each other");
    players[5].human = false;
    Check(!line(SRC_SAY_LOCAL, 3) && !line(SRC_SAY_LOCAL, 5), "bot line: a bot is no hearer");
    Check(!line(SRC_SAY_LOCAL, 2, 1), "bot line: a person's line is not a bot's");
    Check(!BridgeSubmit(&players[0], &players[3], SRC_SAY_LOCAL, "Come here.", true, "key"),
          "bot line: a bot's line without a hearer opens nothing");
    players[2].team = 1;
    Check(!line(SRC_SAY_LOCAL), "bot line: a hearer of the other team does not count");
    players[2].team = 0;
    players[2].distance = 1000;
    Check(!line(SRC_SAY_LOCAL), "bot line: a hearer out of range does not count");
    players[2].distance = 0;
    party.members = {{ObjectGuid(11)}, {ObjectGuid(44)}};
    Check(!line(SRC_PARTY_LOCAL), "bot line: a hearer outside the party does not count");
    fixture();
    Check(line(SRC_SAY_LOCAL), "bot line: loss fixture");
    Completion done = Finish();
    Check(PrepareBridge(done), "bot line: loss prepared");
    players[2].online = false;
    DeliverBridge(done, {});
    Check(!routeCalls, "bot line: the person gone, the answer stays unsaid");
    done = {};
    fixture();
    Check(line(SRC_SAY_LOCAL), "bot line: guard fixture");
    auto const ticket = g_queue.back().request.bridgeTicket;
    auto const guard = g_queue.back().request.bridgeGuard;
    auto const now = Now();
    Check(DispatchGuardCurrent(ticket, guard, guard, now), "bot line: its guard holds");
    auto changed = guard;
    changed.hearerGuid = 0;
    Check(!DispatchGuardCurrent(ticket, guard, changed, now), "bot line: no hearer, no line");
    changed = guard;
    changed.hearerGuid = players[5].guid;
    Check(!DispatchGuardCurrent(ticket, guard, changed, now), "bot line: a hearer outside the audience");
    auto acting = ticket;
    acting.request.input.speechOnly = false;
    Check(!DispatchGuardCurrent(acting, guard, guard, now), "bot line: a turn that may act is refused");
    acting = ticket;
    acting.request.input.speakerBot.clear();
    Check(!DispatchGuardCurrent(acting, guard, guard, now), "bot line: a bot never passes as a person");
    AdapterFixture();
}

// LC29c: what follows a bot's line that went out: another bot may be asked for an answer to it
void ChainTests()
{
    std::string const line = "Hold the door, person3!";
    std::string const reply = "Ready when you are.";
    auto const fixture = []
    {
        AdapterFixture();
        OpenChannel();
        g_starterReader = {};
        g_causeTurns.clear();
        g_personLines.clear();
        g_routedLines.Clear();
        StarterMgr::Listening.clear();
        StarterMgr::Queue.clear();
        g_MaxChainDepth = 2;
        secondBot = true;
        players[3].human = players[4].human = false;
        party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}, {ObjectGuid(44)}, {ObjectGuid(55)}};
        routerAsked.clear();
        throwRouter = false;
        routerResult = {true, {{11, "overheard"}}, {}};
    };
    auto const heard = [&](ChatChannelSourceLocal source, std::string const& text)
    { BridgeHeard(&players[2], source, LANG_COMMON, text, {&players[0], &players[3], &players[4]}); };
    auto const deliver = []
    {
        Completion done = Finish();
        Check(PrepareBridge(done), "chain: the line is prepared");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));  // A chain begins after the person's line.
        DeliverBridge(done, {});
    };
    auto const routed = [] { return g_queue.size() == 1 && g_queue[0].route.has_value(); };
    auto const answer = []
    {
        Task task = std::move(g_queue.front());
        g_queue.pop_front();
        std::thread([&task] { RunBridgeTask(task); }).join();
        OllamaBotRandomChatter::Tick();
    };
    auto const turn = [](uint64_t bot, std::string const& speaker)
    {
        if (g_queue.size() != 1 || g_queue[0].route)
            return false;
        auto const& request = g_queue[0].request;
        auto const& input = request.bridgeTicket.request.input;
        return request.botGuid == bot && request.chain && input.speakerBot == speaker && input.speechOnly &&
               !input.directAddress && request.bridgeGuard.hearerGuid == 33;
    };

    for (auto const source : {SRC_PARTY_LOCAL, SRC_SAY_LOCAL, SRC_YELL_LOCAL})
        for (uint8_t const bound : {uint8_t(2), uint8_t(3)})
        {
            fixture();
            g_MaxChainDepth = bound;
            players[4].combat = true;
            heard(source, line);
            deliver();
            Check(routed() && routeCalls == 1 && routerAsked.empty(), "chain: a reply is asked about once it is said");
            {
                OllamaRouter::Ask const& ask = g_queue[0].route->request.ask;
                Check(ask.kind == OllamaRouter::EventKind::BotLine &&
                          ask.where ==
                              (source == SRC_PARTY_LOCAL ? OllamaRouter::Where::Party : OllamaRouter::Where::Nearby) &&
                          ask.controllerGuid == 33 && ask.speakerGuid == 44 && ask.speakerName == "Person3" &&
                          ask.text == reply,
                      "chain: the question holds the bot's line and the person who hears it");
                Check(ask.listeners.size() == 2 && ask.listeners[0].guid == 11 && ask.listeners[1].guid == 55 &&
                          ask.listeners[1].isBusy && !ask.listeners[0].isBusy,
                      "chain: the other bots are its listeners");
            }
            answer();
            Check(turn(11, "Person3") && g_queue[0].request.bridgeTicket.request.input.text == reply,
                  "chain: the bot it names answers the bot");
            deliver();
            Check(routeCalls == 2, "chain: the answer goes out");
            if (bound == 2)
                Check(g_queue.empty(), "chain: two lines and it ends");
            else
                Check(routed() && g_queue[0].route->request.ask.speakerGuid == 11 &&
                          g_queue[0].route->request.ask.controllerGuid == 33,
                      "chain: a longer one goes on for the same person");
        }

    fixture();
    routerResult.picks.clear();
    heard(SRC_PARTY_LOCAL, line);
    deliver();
    answer();
    Check(g_queue.empty() && routeCalls == 1, "chain: the router names nobody and nobody answers");

    // Lines that ask nobody
    auto const alone = [&](auto const& change, ChatChannelSourceLocal source, char const* what)
    {
        fixture();
        change();
        heard(source, line);
        deliver();
        Check(routeCalls == 1 && g_queue.empty(), what);
    };
    alone([] { g_MaxChainDepth = 1; }, SRC_SAY_LOCAL, "chain: bots that never answer bots ask nobody");
    alone([] { g_MaxChainDepth = 0; }, SRC_SAY_LOCAL, "chain: the same for none");
    alone([] { players[0].team = players[4].team = 1; }, SRC_SAY_LOCAL, "chain: no listener, no question");
    alone([] { apiResult.ok = false; }, SRC_PARTY_LOCAL, "chain: nobody answers the outage line");
    alone([] { players[2].guild = players[3].guild = players[0].guild = 7; }, SRC_WHISPER_LOCAL,
          "chain: a whisper stays private");
    rateBlockedCalls = 0;
    alone([] { g_GlobalMessagesPerMinute = 1; }, SRC_SAY_LOCAL, "chain: at the ceiling the router is not asked");
    Check(rateBlockedCalls == 1, "chain: and that is counted");
    fixture();
    players[0].guild = players[2].guild = players[3].guild = players[4].guild = 7;
    guildOnline = {&players[0], &players[2], &players[3], &players[4]};
    heard(SRC_GUILD_LOCAL, line);
    {
        Completion done = Finish();
        Check(PrepareBridge(done), "chain: guild line prepared");
        OllamaWorldSnapshot world;
        world.Build();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        DeliverBridge(done, world);
    }
    Check(routeCalls == 1 && g_queue.empty(), "chain: a guild reply asks nobody");

    // One other bot is still asked about: it owes the first nothing
    fixture();
    players[4].team = 1;
    heard(SRC_SAY_LOCAL, line);
    deliver();
    Check(routed() && g_queue[0].route->request.ask.listeners.size() == 1, "chain: a lone listener is no answer yet");

    // A reply in two messages is one line, as far as it went out
    std::string const first = std::string(199, 'a') + ".";
    std::string const second = std::string(198, 'b') + "!";
    for (unsigned const failAt : {0u, 2u})
    {
        fixture();
        apiResult.text = first + " " + second;
        routeFailAt = failAt;
        heard(SRC_SAY_LOCAL, line);
        deliver();
        Check(routed() && g_queue[0].route->request.ask.text == (failAt ? first : first + " " + second),
              "chain: the question holds what was said");
    }
    fixture();
    routeFailAt = 1;
    heard(SRC_SAY_LOCAL, line);
    deliver();
    Check(g_queue.empty(), "chain: a line that did not go out asks nobody");

    // Two bots answer the person: the first line waits for the second, whose line may be answered
    fixture();
    routerResult.picks = {{44, "asked_group"}, {55, "asked_group"}};
    heard(SRC_PARTY_LOCAL, "Can anyone hold the door?");
    answer();
    Check(g_queue.size() == 2, "chain: two bots answer the person");
    deliver();
    Check(g_queue.size() == 1 && !g_queue[0].route, "chain: nobody is asked while the person waits for an answer");
    deliver();
    Check(routed() && g_queue[0].route->request.ask.speakerGuid == 55, "chain: then the last reply is asked about");

    // What changed while the router thought, and while the answer was made
    auto const meanwhile = [&](bool answering, auto const& change, char const* what)
    {
        fixture();
        heard(SRC_SAY_LOCAL, line);
        deliver();
        Check(routed(), "chain: asked");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        if (answering)
        {
            answer();
            Check(turn(11, "Person3"), "chain: the answer is made");
            change();
            Completion done = Finish();
            if (PrepareBridge(done))
                DeliverBridge(done, {});
        }
        else
        {
            change();
            answer();
        }
        Check(routeCalls == 1 && g_queue.empty(), what);
    };
    for (bool const answering : {false, true})
    {
        meanwhile(
            answering, [&] { BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, "Wait.", {}); },
            "chain: a person's line ends it, also one no bot can answer");
        meanwhile(
            answering, [] { g_routedLines.Add(BridgeWakeScopeKey(&players[2], SRC_SAY_LOCAL)); },
            "chain: a person's waiting line ends it");
        meanwhile(answering, [] { players[2].online = false; }, "chain: the person gone, it ends");
        meanwhile(answering, [] { players[2].distance = 1000; }, "chain: out of the person's hearing it ends");
        meanwhile(answering, [] { players[0].online = false; }, "chain: the answering bot gone, it ends");
        meanwhile(answering, [] { players[3].online = false; }, "chain: the bot it would answer gone, it ends");
        g_routedLines.Clear();
    }
    meanwhile(false, [] { routerResult.picks = {{44, "overheard"}}; }, "chain: no bot answers itself");
    fixture();
    heard(SRC_SAY_LOCAL, line);
    deliver();
    RetireBridgeWork();
    OllamaBotRandomChatter::Tick();
    Check(routeCalls == 1 && g_queue.empty() && g_done.empty(), "chain: a reload drops the question");

    // A starter's line: chatter may be answered and its place counts from when it was said, an announcement neither
    for (auto const kind : {StarterRules::Kind::Kill, StarterRules::Kind::Ask})
        for (bool const whispered : {false, true})
        {
            fixture();
            bool const chatter = kind == StarterRules::Kind::Kill;
            StarterRules::Entry entry;
            entry.Seq = whispered ? 9002 : 9001;
            entry.Bot = 44;
            entry.StarterKind = kind;
            entry.Where = whispered ? StarterRules::Scope::Whisper : StarterRules::Scope::Party;
            entry.AtMs = StarterNowMs();
            StarterMgr::Listening = {players[2].GetGUID()};
            StarterMgr::Queue = {entry};
            std::string const key = BridgeWakeScopeKey(&players[2], SRC_PARTY_LOCAL);
            if (!chatter)  // A remark of the same bot that never got its line
                g_starterReader.Said().Opened(key, 44, {}, StarterNowMs());
            OllamaChat_BridgeStarters();
            uint64_t const openedMs = StarterNowMs();
            deliver();
            Check(routeCalls == 1 && (chatter && !whispered ? routed() : g_queue.empty()),
                  "chain: a remark may be answered, an announcement or a whisper not");
            Check(g_starterReader.Said().Count(key, openedMs + OllamaStarters::CHATTER_WINDOW_MS + 1) == chatter,
                  "chain: a remark's place counts from when it was said");
        }

    // The answers between bots spend the starters' minute
    fixture();
    std::string const key = BridgeWakeScopeKey(&players[2], SRC_SAY_LOCAL);
    heard(SRC_SAY_LOCAL, line);
    deliver();
    answer();
    uint64_t const openedMs = StarterNowMs();
    Check(g_starterReader.Said().Count(key, openedMs) == 1, "chain: an answer takes a place");
    deliver();
    Check(g_starterReader.Said().Count(key, openedMs + OllamaStarters::CHATTER_WINDOW_MS + 1) == 1,
          "chain: from when it was said");
    fixture();
    for (uint32_t bot = 1; bot <= OllamaStarters::CHATTER_PER_MINUTE; ++bot)
        g_starterReader.Said().Opened(key, bot, {}, StarterNowMs());
    heard(SRC_SAY_LOCAL, line);
    deliver();
    Check(routeCalls == 1 && g_queue.empty(), "chain: a spent minute asks nobody");

    fixture();
    players[2].group = nullptr;
    Check(!PersonHears(33, &players[0], SRC_PARTY_LOCAL) && PersonHears(33, &players[0], SRC_SAY_LOCAL),
          "chain: a party's lines are heard in the party");
    StarterMgr::Listening.clear();
    StarterMgr::Queue.clear();
    g_starterReader = {};
    AdapterFixture();
}

// LC25b: a party line's route. The world thread asks and answers; only a worker posts.
void RouteTests()
{
    using OllamaRouter::Pick;
    std::vector<Pick> picked;
    unsigned answers = 0;
    unsigned submitted = 0;
    std::string line;
    auto const fixture = [&](std::string text = "Can anyone hold the door?")
    {
        AdapterFixture();
        secondBot = true;
        players[3].human = players[4].human = false;
        party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}, {ObjectGuid(44)}, {ObjectGuid(55)}};
        routerAsked.clear();
        routerThreads.clear();
        routerResult = {};
        throwRouter = false;
        picked.clear();
        answers = submitted = 0;
        line = std::move(text);
    };
    auto const ask = [&]
    {
        OllamaRouter::Ask question;
        question.controllerGuid = question.speakerGuid = 33;
        question.speakerName = "Person2";
        question.text = line;
        for (unsigned const i : {0u, 3u, 4u})
            question.listeners.push_back(
                {players[i].guid, players[i].name, "Human", "Warrior", {}, false, true, static_cast<float>(i), 0});
        return OllamaDispatch_Route(std::move(question),
                                    [&](std::vector<Pick> const& picks)
                                    {
                                        ++answers;
                                        picked = picks;
                                        for (Pick const& pick : picks)
                                            submitted += BridgeSubmit(
                                                ObjectAccessor::FindConnectedPlayer(ObjectGuid(pick.guid)), &players[2],
                                                SRC_PARTY_LOCAL, line, pick.reason == OllamaRouter::Addressed,
                                                "party-99", nullptr, pick.reason);
                                    });
    };
    // The queued route on a worker thread of its own, as WorkerLoop runs it
    auto const work = []
    {
        Task task = std::move(g_queue.front());
        g_queue.pop_front();
        std::thread([&task] { RunBridgeTask(task); }).join();
    };

    fixture();
    routerResult = {true, {{44, "asked_group"}, {11, "addressed"}}, {}};
    Check(ask() && g_queue.size() == 1 && routerAsked.empty(), "route: asked, and not posted by the world thread");
    OllamaBotRandomChatter::Tick();
    Check(routerAsked.empty() && !answers, "route: a world tick neither posts nor waits");
    work();
    Check(routerAsked.size() == 1 && routerThreads[0] != std::this_thread::get_id(), "route: one post, by a worker");
    Check(routerAsked[0].ask.listeners.size() == 3 && !answers, "route: every listener asked, the answer still waits");
    OllamaBotRandomChatter::Tick();
    Check(answers == 1 && submitted == 2 && g_queue.size() == 2, "route: exactly the answer's bots are submitted");
    auto const& first = g_queue[0].request.bridgeTicket.request;
    auto const& second = g_queue[1].request.bridgeTicket.request;
    Check(first.botGuid == 44 && first.input.routeReason == "asked_group" && !first.input.directAddress &&
              second.botGuid == 11 && second.input.routeReason == "addressed" && second.input.directAddress,
          "route: each with its reason");
    Check(routerAsked[0].requestId.starts_with(routerAsked[0].epoch + "-r"),  // A generation's is <epoch>-<number>.
          "route: its id is no generation's");
    OllamaBotRandomChatter::Tick();
    Check(answers == 1, "route: answered once");

    fixture("What did Person3 say?");  // Even so: the name check is no second opinion.
    routerResult = {true, {}, {}};
    Check(ask(), "route: none fixture");
    work();
    OllamaBotRandomChatter::Tick();
    Check(answers == 1 && picked.empty() && g_queue.empty(), "route: none submits nobody");

    // Every kind of failure: the bot the line names, else nobody
    enum class Fault
    {
        Failure,
        Throw,
        Full,
        Queued
    };
    for (auto const fault : {Fault::Failure, Fault::Throw, Fault::Full, Fault::Queued})
        for (bool const named : {true, false})
        {
            fixture(named ? "Hold the door, person3!" : "Hold the door!");
            routerResult.error = "bridge_unavailable";
            throwRouter = fault == Fault::Throw;
            if (fault == Fault::Full)
            {
                g_MaxQueueDepth = 1;
                g_queue.emplace_back();
            }
            Check(ask(), "route: failure fixture");
            if (fault == Fault::Full)
            {
                Check(g_queue.size() == 1 && !answers, "route: a full queue takes no route");
                g_queue.clear();
            }
            else if (fault == Fault::Queued)
            {
                g_queue.front().route->request.deadline.steadyMs = 1;
                OllamaBotRandomChatter::Tick();
                Check(routerAsked.empty(), "route: no worker was free");
            }
            else
                work();
            OllamaBotRandomChatter::Tick();
            Check(answers == 1 && submitted == (named ? 1u : 0u) && picked.size() == submitted &&
                      (!named || picked[0] == Pick{44, "addressed"}),
                  "route: a failure leaves only the named bot");
        }

    // A retired bridge drops the question, queued or posted
    for (bool const posted : {false, true})
    {
        fixture();
        Check(ask(), "route: retirement fixture");
        if (posted)
            work();
        RetireBridgeWork();
        Check(g_queue.empty() && g_done.empty() && !OllamaBridge::DispatchSlot::Used(),
              "route: a retirement drops it with its slot");
        Check(!ask() && g_queue.empty() && g_done.empty(), "route: no bridge, no question");
        OllamaBotRandomChatter::Tick();
        Check(!answers, "route: nobody is asked for afterwards");
    }
    fixture();
    Check(ask(), "route: stale worker fixture");
    ++g_bridgeGeneration;
    work();
    Check(routerAsked.empty() && g_done.empty(), "route: a worker posts nothing for a retired bridge");
    AdapterFixture();
}

// LC28b: a cause several bots offer goes to the router as a starter; its pick speaks, and nobody else
void StarterRouteTests()
{
    using StarterRules::Scope;
    uint64_t seq = 5000;
    auto const offer = [&seq](std::vector<uint32_t> const& bots, uint64_t age, Scope where = Scope::Say)
    {
        StarterMgr::Queue.clear();
        for (uint32_t const bot : bots)
        {
            StarterRules::Entry entry;
            entry.Seq = ++seq;
            entry.Bot = bot;
            entry.StarterKind = StarterRules::Kind::Kill;
            entry.Where = where;
            entry.AtMs = StarterNowMs() - age;
            StarterMgr::Queue.push_back(entry);
        }
    };
    auto const fixture = []
    {
        AdapterFixture();
        OpenChannel();
        g_starterReader = {};
        g_causeTurns.clear();
        g_personLines.clear();
        secondBot = true;
        players[3].human = players[4].human = false;
        party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}, {ObjectGuid(44)}, {ObjectGuid(55)}};
        routerAsked.clear();
        throwRouter = false;
        routerResult = {true, {{44, "open_invitation"}}, {}};
        StarterMgr::Listening = {players[2].GetGUID()};
    };
    auto const routed = [] { return g_queue.size() == 1 && g_queue[0].route.has_value(); };
    auto const answer = []
    {
        Task task = std::move(g_queue.front());
        g_queue.pop_front();
        std::thread([&task] { RunBridgeTask(task); }).join();
        OllamaBotRandomChatter::Tick();
    };
    auto const speaks = [](uint64_t guid)
    {
        if (g_queue.size() != 1 || g_queue[0].route)
            return false;
        auto const& request = g_queue[0].request.bridgeTicket.request;
        return request.botGuid == guid &&
               request.input.cause == BridgeTexts::Starters::SENTENCES[static_cast<int>(StarterRules::Kind::Kill)] &&
               request.input.speechOnly && !request.input.directAddress && request.input.routeReason.empty();
    };
    constexpr uint64_t DUE = OllamaStarters::GATHER_MS;

    fixture();
    offer({11, 44, 55}, DUE - 200);
    OllamaChat_BridgeStarters();
    Check(g_queue.empty(), "starter: a cause said aloud gathers");
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    OllamaChat_BridgeStarters();
    Check(routed() && routerAsked.empty(), "starter: then one question, with no new entry");
    {
        OllamaRouter::Ask const& ask = g_queue[0].route->request.ask;
        Check(ask.kind == OllamaRouter::EventKind::Starter && ask.where == OllamaRouter::Where::Nearby &&
                  ask.controllerGuid == 33 && ask.speakerGuid == 33 && ask.speakerName == "Person2" &&
                  ask.text == BridgeTexts::Starters::SENTENCES[static_cast<int>(StarterRules::Kind::Kill)] &&
                  ask.listeners.size() == 3 && ask.listeners[0].people == "Human",
              "starter: it holds the cause and the bots that noticed it");
    }
    answer();
    Check(speaks(44) && g_causeTurns.size() == 1, "starter: the bot it names speaks");

    for (bool const failed : {false, true})
    {
        fixture();
        routerResult = {!failed, {}, failed ? "bridge_unavailable" : ""};
        offer({11, 44}, DUE);
        OllamaChat_BridgeStarters();
        Check(routed(), "starter: two are asked about");
        answer();
        OllamaChat_BridgeStarters();
        Check(g_queue.empty() && g_causeTurns.empty(), "starter: none and a failure are silence");
    }

    fixture();
    players[4].team = 1;
    offer({11, 44, 55}, DUE);
    OllamaChat_BridgeStarters();
    Check(routed() && g_queue[0].route->request.ask.listeners.size() == 2, "starter: only those who can speak");
    fixture();
    players[0].team = players[4].team = 1;
    offer({11, 44, 55}, DUE);
    OllamaChat_BridgeStarters();
    Check(speaks(44), "starter: the only one who can speaks at once");
    fixture();
    offer({11, 44}, 0, Scope::Party);
    OllamaChat_BridgeStarters();
    Check(speaks(11), "starter: a party's cause is not routed");

    fixture();
    g_GlobalMessagesPerMinute = 1;
    Check(g_lineCeiling.Take(OllamaBridge::Now().steadyMs, 1), "starter: the ceiling's last place");
    rateBlockedCalls = 0;
    offer({11, 44}, DUE);
    OllamaChat_BridgeStarters();
    Check(g_queue.empty() && rateBlockedCalls == 1, "starter: at the ceiling the router is not asked");

    // What changed while the router thought
    auto const meanwhile = [&](auto const& change, char const* what)
    {
        fixture();
        offer({11, 44}, DUE);
        OllamaChat_BridgeStarters();
        Check(routed(), "starter: asked");
        change();
        answer();
        Check(g_queue.empty() && g_causeTurns.empty(), what);
    };
    meanwhile([] { players[3].online = false; }, "starter: a named bot gone is silence");
    meanwhile([] { players[2].online = false; }, "starter: nobody speaks to a listener who left");
    meanwhile([] { g_routedLines.Add(BridgeWakeScopeKey(&players[2], SRC_SAY_LOCAL)); },
              "starter: a person's line since then comes first");
    meanwhile([] { g_starterReader.ForgetQuestions(); }, "starter: a forgotten question opens nothing");

    fixture();
    offer({11, 44}, DUE);
    OllamaChat_BridgeStarters();
    RetireBridgeWork();
    AdapterFixture();
    OpenChannel();
    secondBot = true;
    players[3].human = false;
    party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}, {ObjectGuid(44)}};
    offer({11, 44}, DUE);
    OllamaChat_BridgeStarters();
    Check(routed(), "starter: a reload lets its cause go");
    StarterMgr::Listening.clear();
    StarterMgr::Queue.clear();
    g_starterReader = {};
    g_routedLines.Clear();
    AdapterFixture();
}

// LC25b: what a person's line does from the chat hook on. A line meant for one bot asks nobody; the party's other
// lines ask the router once, and their scope waits until it answered.
void HeardTests()
{
    using OllamaRouter::Pick;
    std::vector<Player*> const three{&players[0], &players[3], &players[4]};
    std::string const text = "Can anyone hold the door?";
    auto const fixture = []
    {
        AdapterFixture();
        OpenChannel();
        secondBot = true;
        players[3].human = players[4].human = false;
        party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}, {ObjectGuid(44)}, {ObjectGuid(55)}};
        routerAsked.clear();
        routerThreads.clear();
        throwRouter = false;
        routerResult = {true, {}, {}};
    };
    auto const straight = [](uint64_t guid)
    {
        if (g_queue.size() != 1 || g_queue[0].route)
            return false;
        auto const& request = g_queue[0].request.bridgeTicket.request;
        return request.botGuid == guid && request.input.directAddress && request.input.routeReason.empty();
    };
    auto const routed = [] { return g_queue.size() == 1 && g_queue[0].route.has_value(); };
    auto const answer = []
    {
        Task task = std::move(g_queue.front());
        g_queue.pop_front();
        std::thread([&task] { RunBridgeTask(task); }).join();
        OllamaBotRandomChatter::Tick();
    };

    fixture();
    BridgeHeard(&players[2], SRC_WHISPER_LOCAL, LANG_COMMON, text, {&players[3]});
    Check(straight(44), "heard: a whisper goes to its receiver");
    fixture();
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, {&players[4]});
    Check(straight(55), "heard: the only listener gets the line");
    fixture();
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, "Hold the door, person3!", three);
    Check(straight(44), "heard: a named bot gets the line");
    fixture();
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, "Hold the door, Person4!", three);
    Check(straight(55), "heard: a bot named in say gets the line");
    fixture();
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, {});
    Check(g_queue.empty() && !g_routedLines.Has("party-99"), "heard: nobody is meant, nobody is asked");

    // A bot that could not answer here is no listener: two are left, then one
    fixture();
    players[4].team = 1;
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, "Hold the door, Person4!", three);
    Check(routed() && g_queue[0].route->request.ask.listeners.size() == 2,
          "heard: only those who can answer are asked");
    fixture();
    players[3].team = players[4].team = 1;
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    Check(straight(11), "heard: one left is the only listener");

    fixture();
    routerResult.picks = {{44, "asked_group"}, {11, "addressed"}};
    players[4].combat = true;
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    std::string const scopeKey = BridgeWakeScopeKey(&players[2], SRC_PARTY_LOCAL);
    Check(routed() && routerAsked.empty(), "heard: one question, and the world thread does not wait for it");
    {
        OllamaRouter::Ask const& ask = g_queue[0].route->request.ask;
        Check(ask.where == OllamaRouter::Where::Party && ask.controllerGuid == 33 && ask.speakerGuid == 33 &&
                  ask.speakerName == "Person2" && ask.text == text && ask.listeners.size() == 3,
              "heard: the question holds the line and its listeners");
        for (OllamaRouter::Listener const& listener : ask.listeners)
            Check(listener.people == "Human" && listener.calling == "Warrior" && listener.traits.size() == 1 &&
                      listener.isNear && listener.isBusy == (listener.guid == 55),
                  "heard: each listener as the router should see it");
    }
    StarterRules::Entry entry;
    entry.Seq = 1000;
    entry.Bot = 55;
    entry.StarterKind = StarterRules::Kind::Kill;
    entry.Where = StarterRules::Scope::Party;
    entry.AtMs = StarterNowMs();
    StarterMgr::Listening = {players[2].GetGUID()};
    StarterMgr::Queue = {entry};
    OllamaChat_BridgeStarters();
    Check(routed(), "heard: no chatter gets in before the router's answer");
    answer();
    Check(g_queue.size() == 2 && !g_routedLines.Has(scopeKey), "heard: the answer's bots are submitted");
    auto const& first = g_queue[0].request.bridgeTicket.request;
    auto const& second = g_queue[1].request.bridgeTicket.request;
    Check(first.botGuid == 44 && first.input.routeReason == "asked_group" && !first.input.directAddress &&
              second.botGuid == 11 && second.input.routeReason == "addressed" && second.input.directAddress &&
              first.input.text == text,
          "heard: each with its reason");
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    {
        OllamaRouter::Ask const& ask = g_queue.back().route->request.ask;
        Check(ask.listeners.size() == 3 && ask.listeners[2].guid == 55 && !ask.listeners[2].lastSpokenMs &&
                  ask.listeners[0].lastSpokenMs && ask.listeners[0].isBusy && ask.listeners[1].isBusy,
              "heard: those spoken with come first, busy while they owe an answer");
    }

    fixture();
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    Check(g_routedLines.Has(scopeKey), "heard: the scope waits");
    answer();
    Check(g_queue.empty() && !g_routedLines.Has(scopeKey), "heard: none submits nobody and ends the wait");
    ++entry.Seq;
    entry.AtMs = StarterNowMs();
    StarterMgr::Queue = {entry};
    OllamaChat_BridgeStarters();
    Check(g_queue.size() == 1 && !g_queue[0].request.bridgeTicket.request.input.cause.empty(),
          "heard: chatter is free again");
    StarterMgr::Listening.clear();
    StarterMgr::Queue.clear();

    fixture();
    routerResult = {false, {}, "bridge_unavailable"};
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    answer();
    Check(routerAsked.size() == 1 && g_queue.empty() && !g_routedLines.Has(scopeKey),
          "heard: a failure submits nobody the line does not name");

    fixture();
    g_GlobalMessagesPerMinute = 1;
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    Check(routed() && g_routedLines.Has(scopeKey) && !rateBlockedCalls, "heard: a question takes no place");
    routerResult.picks = {{44, "asked_group"}};
    answer();
    Check(g_queue.size() == 1 && !g_queue[0].route, "heard: its bot takes the last place");
    g_queue.clear();
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    Check(g_queue.empty() && !g_routedLines.Has(scopeKey) && rateBlockedCalls == 1,
          "heard: at the ceiling the router is not asked, and nothing waits");

    fixture();
    routerResult.picks = {{44, "asked_group"}, {11, "asked_group"}};
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    players[3].online = false;  // It logged out and left the group
    party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}, {ObjectGuid(55)}};
    answer();
    Check(g_queue.size() == 1 && g_queue[0].request.bridgeTicket.request.botGuid == 11,
          "heard: a bot gone meanwhile is passed over");
    fixture();
    routerResult.picks = {{44, "asked_group"}};
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    players[2].online = false;
    answer();
    Check(g_queue.empty() && !g_routedLines.Has(scopeKey), "heard: nobody answers a speaker who left");

    fixture();
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    RetireBridgeWork();
    Check(!g_routedLines.Has(scopeKey), "heard: a reload ends the wait it drops the question of");
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    Check(g_queue.empty() && !g_routedLines.Has(scopeKey), "heard: without a bridge nothing waits");
    fixture();
    uint64_t const generation = g_bridgeGeneration.exchange(0);
    BridgeHeard(&players[2], SRC_PARTY_LOCAL, LANG_COMMON, text, three);
    Check(g_queue.empty() && !g_routedLines.Has(scopeKey), "heard: nor when the question is refused");
    g_bridgeGeneration = generation;
    AdapterFixture();
}

// LC27: a say or yell that names nobody. Every bot that hears and understands it is asked about, at most twelve, and
// the router's picks answer where it was said.
void OpenLineTests()
{
    std::vector<Player*> const three{&players[0], &players[3], &players[4]};
    std::string const text = "Nice weather today.";
    auto const fixture = []
    {
        AdapterFixture();
        OpenChannel();
        secondBot = true;
        for (std::size_t i = 3; i < std::size(players); ++i)
        {
            players[i].human = false;
            players[i].group = nullptr;
        }
        party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}};
        routerAsked.clear();
        routerThreads.clear();
        throwRouter = false;
        routerResult = {true, {}, {}};
    };
    auto const asked = []
    {
        std::vector<uint64_t> guids;
        if (g_queue.size() == 1 && g_queue[0].route)
            for (OllamaRouter::Listener const& listener : g_queue[0].route->request.ask.listeners)
                guids.push_back(listener.guid);
        return guids;
    };
    auto const answer = []
    {
        Task task = std::move(g_queue.front());
        g_queue.pop_front();
        std::thread([&task] { RunBridgeTask(task); }).join();
        OllamaBotRandomChatter::Tick();
    };
    using Guids = std::vector<uint64_t>;

    for (auto const source : {SRC_SAY_LOCAL, SRC_YELL_LOCAL})
    {
        fixture();
        routerResult.picks = {{55, "overheard"}, {44, "open_invitation"}};
        BridgeHeard(&players[2], source, LANG_COMMON, text, three);
        std::string const scopeKey = BridgeWakeScopeKey(&players[2], source);
        Check(asked() == Guids{11, 44, 55} && g_queue[0].route->request.ask.where == OllamaRouter::Where::Nearby &&
                  g_queue[0].route->request.ask.text == text,
              "open: one question lists the three who hear it");
        Check(routerAsked.empty() && g_routedLines.Has(scopeKey),
              "open: the world thread does not wait, the scope does");
        answer();
        Check(routerAsked.size() == 1 && g_queue.size() == 2 && !g_routedLines.Has(scopeKey),
              "open: exactly the picks are submitted");
        for (std::size_t i = 0; i < 2; ++i)
        {
            auto const& request = g_queue[i].request;
            auto const& input = request.bridgeTicket.request.input;
            Check(request.botGuid == (i ? 44u : 55u) && request.source == source && !input.directAddress &&
                      !request.directAddress && input.text == text &&
                      input.routeReason == (i ? "open_invitation" : "overheard"),
                  "open: each where the line was said, with its reason and not as addressed");
        }
    }

    // Who hears it: say and yell each have their distance, the other side and an unknown language hear nothing
    fixture();
    players[4].distance = 26;
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, three);
    Check(asked() == Guids{11, 44}, "open: out of say range is no listener");
    fixture();
    players[3].distance = 60;
    players[4].distance = 101;
    BridgeHeard(&players[2], SRC_YELL_LOCAL, LANG_COMMON, text, three);
    Check(asked() == Guids{11, 44}, "open: a yell carries further, and ends too");
    fixture();
    players[4].team = 1;
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, three);
    Check(asked() == Guids{11, 44}, "open: the other side is no listener");
    fixture();
    players[0].tongue = players[4].tongue = 111;
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_DWARVISH, text, three);
    Check(asked() == Guids{11, 55}, "open: who does not understand the language is no listener");
    fixture();
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_UNIVERSAL, text, three);
    Check(asked().size() == 3, "open: everyone understands the universal language");
    fixture();
    for (Player* bot : three)
        bot->team = 1;
    players[2].team = 1;
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_ORCISH, text, three);
    Check(asked().size() == 3, "open: each side understands its own language without a skill");
    fixture();
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_DWARVISH, "Person3, come here!", three);
    Check(g_queue.empty(), "open: nor does a name reach who does not understand");

    // One listener needs no router, and none is nobody
    fixture();
    players[3].distance = players[4].distance = 30;
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, three);
    Check(g_queue.size() == 1 && !g_queue[0].route && g_queue[0].request.botGuid == 11 && !g_routedLines.Has("Say"),
          "open: the only listener gets the line");
    fixture();
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, {});
    Check(g_queue.empty(), "open: nobody near, nobody asked");
    fixture();
    g_DisableForSayYell = true;
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, three);
    Check(g_queue.empty(), "open: the switch for say and yell still silences them");

    // A crowd of twenty: the later in the array the nearer, listed from the furthest
    std::vector<Player*> crowd;
    for (std::size_t i = 3; i < 23; ++i)
        crowd.push_back(&players[i]);
    auto const spread = [&]
    {
        fixture();
        for (std::size_t i = 3; i < 23; ++i)
            players[i].distance = static_cast<float>(25 - i);
    };
    spread();
    listenersRead = 0;
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, crowd);
    Guids nearest;
    for (std::size_t i = 22; i > 10; --i)
        nearest.push_back(players[i].guid);
    Check(asked() == nearest && listenersRead == OllamaRouter::MaxListeners,
          "open: a crowd is asked about and read up to the bound, the nearest");
    spread();
    players[22].visible = players[21].visible = false;
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, crowd);
    Check(asked().size() == OllamaRouter::MaxListeners && asked().front() == players[20].guid &&
              asked().back() == players[9].guid,
          "open: one that cannot answer takes no place");
    spread();
    Check(BridgeSubmit(&players[3], &players[2], SRC_WHISPER_LOCAL, "Hello.", true, "scope"), "open: talk fixture");
    g_queue.clear();
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, crowd);
    Check(asked().size() == OllamaRouter::MaxListeners && asked().front() == players[3].guid,
          "open: whom the speaker talked with is kept, however far");
    spread();
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, "Is that you, person4?", crowd);
    Check(g_queue.size() == 1 && !g_queue[0].route && g_queue[0].request.botGuid == players[4].guid &&
              g_queue[0].request.directAddress,
          "open: a named bot at the edge of a crowd is found");

    // Without the router's answer nobody reacts
    fixture();
    routerResult = {false, {}, "bridge_unavailable"};
    BridgeHeard(&players[2], SRC_SAY_LOCAL, LANG_COMMON, text, three);
    answer();
    Check(routerAsked.size() == 1 && g_queue.empty(), "open: a failure submits nobody");
    AdapterFixture();
}

// Groups-3 GC20: the note that the bot's question waits stands only in a line of a person of its group, while it waits
void OpenQuestionTests()
{
    using namespace CompanyRules;
    CompanyWishes::Board& board = CompanyWishes::Board::Instance();
    WishNow const start{WishKind::StartRun, 1, 0};
    auto const wish = [&board](WishNow const& now, uint32_t at)
    {
        board.NotePlan(11, 99, now, {}, false);
        board.Tick(11, 99, at, false, {5, 10});
    };
    auto const noted = []
    {
        return !g_queue.empty() && std::ranges::count(g_queue.back().request.bridgeTicket.request.input.observations,
                                                      BridgeTexts::Asked::OPEN) == 1;
    };
    auto const line = [&noted](ChatChannelSourceLocal source = SRC_PARTY_LOCAL)
    {
        g_queue.clear();
        Check(AdapterSubmit(source), "open question: the line is taken");
        return noted();
    };

    board.Forget(11);
    AdapterFixture();
    Check(!line(), "open question: no wish, no note");
    wish(start, 1000);
    Check(line() && line(SRC_WHISPER_LOCAL), "open question: a person of the group is told of it");
    board.Answer(11, Word::Hold);
    wish(start, 2000);
    Check(line(), "open question: it still waits after a wait");
    board.Answer(11, Word::Go);
    wish(start, 3000);
    Check(!line(), "open question: answered, no note");
    board.Forget(11);
    wish({WishKind::Errand, 0, 0}, 4000);
    Check(!line(), "open question: a need of its own waits for no word");

    board.Forget(11);
    wish(start, 5000);
    players[2].group = nullptr;
    Check(!line(SRC_WHISPER_LOCAL), "open question: a person outside the group hears nothing of it");
    AdapterFixture();
    secondBot = true;
    players[3].human = false;
    g_queue.clear();
    Check(BridgeSubmit(&players[3], &players[2], SRC_WHISPER_LOCAL, "Hello.", true, "scope") && !noted(),
          "open question: another bot has no such question");
    board.Forget(11);
    AdapterFixture();
}

// LC27: guild chat and the built-in channels. The bots around and those the speaker talked with lately are asked about,
// if they are in that guild or channel, and the answer goes there.
void PlaceLineTests()
{
    using OllamaBridge::ChannelPlace;
    using Guids = std::vector<uint64_t>;
    std::string const text = "Anyone up for the mines?";
    ChannelPlace const westfall{GENERAL_CHANNEL, "General - Westfall"};
    std::vector<Player*> const three{&players[0], &players[3], &players[4]};
    auto const fixture = []
    {
        AdapterFixture();
        OpenChannel();
        secondBot = true;
        for (std::size_t i = 3; i < std::size(players); ++i)
        {
            players[i].human = false;
            players[i].group = nullptr;
        }
        party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}};
        channels[0] = {"General - Westfall", {}, {}};
        channels[1] = {"General - Duskwood", {}, {}};
        for (Player& player : players)
        {
            player.guild = 5;
            player.guildRights = GR_RIGHT_GCHATLISTEN | GR_RIGHT_GCHATSPEAK;
            channels[0].members.push_back(player.guid);
        }
        guildCalls = 0;
        guildFar.clear();
        routerAsked.clear();
        routerThreads.clear();
        throwRouter = false;
        routerResult = {true, {}, {}};
    };
    // Those around are the guild's online members too, beside the ones far away.
    auto const hears = [](Player* speaker, ChatChannelSourceLocal source, uint32_t language, std::string const& line,
                          std::vector<Player*> const& around, ChannelPlace const& place = {})
    {
        guildOnline = around;
        guildOnline.push_back(speaker);
        guildOnline.insert(guildOnline.end(), guildFar.begin(), guildFar.end());
        BridgeHeard(speaker, source, language, line, around, place);
    };
    auto const asked = []
    {
        Guids guids;
        if (g_queue.size() == 1 && g_queue[0].route &&
            g_queue[0].route->request.ask.where == OllamaRouter::Where::Channel)
            for (OllamaRouter::Listener const& listener : g_queue[0].route->request.ask.listeners)
                guids.push_back(listener.guid);
        return guids;
    };
    auto const run = []
    {
        Task task = std::move(g_queue.front());
        g_queue.pop_front();
        std::thread([&task] { RunBridgeTask(task); }).join();
    };
    auto const leaves = [](Channel& channel, uint64_t guid) { std::erase(channel.members, guid); };

    struct Case
    {
        ChatChannelSourceLocal source;
        ChannelPlace place;
        char const* line;
    };
    Case const cases[] = {
        {SRC_GUILD_LOCAL, {}, "It was said in guild chat."},
        {SRC_GENERAL_LOCAL, westfall, "It was said in the General channel."},
        {SRC_GENERAL_LOCAL, {TRADE_CHANNEL, "General - Westfall"}, "It was said in the Trade channel."},
        {SRC_GENERAL_LOCAL, {LOCAL_DEFENSE_CHANNEL, "General - Westfall"}, "It was said in the LocalDefense channel."}};
    for (Case const& at : cases)
    {
        bool const guild = at.source == SRC_GUILD_LOCAL;
        fixture();
        players[4].distance = 90;  // Far beyond a say: no matter here.
        routerResult.picks = {{55, "open_invitation"}};
        hears(&players[2], at.source, LANG_COMMON, text, three, at.place);
        Check(asked() == Guids{11, 44, 55}, "place: one question lists those around who are in it");
        std::string const key = BridgeWakeScopeKey(&players[2], at.source, at.place);
        Check(key == (guild ? "g5" : at.place.name + ':' + std::to_string(at.place.id)) && g_routedLines.Has(key),
              "place: the guild or the channel waits, not the zone");
        run();
        OllamaBotRandomChatter::Tick();
        Check(g_queue.size() == 1 && !g_queue[0].route, "place: the pick is submitted");
        {
            OllamaChatRequest const& request = g_queue[0].request;
            auto const& input = request.bridgeTicket.request.input;
            Check(request.botGuid == 55 && request.source == at.source && !request.directAddress &&
                      input.routeReason == "open_invitation" && input.channel == "direct" && input.text == text,
                  "place: with its reason, not as addressed");
            Check(request.channelName == at.place.name && request.channelId == at.place.id && request.scopeKey == key,
                  "place: the queued request keeps its channel");
            Check(std::ranges::count(input.observations, at.line) == 1, "place: the bot is told where it was said");
        }
        apiResult = {};
        apiResult.ok = true;
        apiResult.text = "I would go.";
        run();
        OllamaBotRandomChatter::Tick();
        Check(routeCalls == 1 && routedText == "I would go." &&
                  (guild ? guildCalls == 1 && channels[0].said.empty()
                         : !guildCalls && channels[0].said == Guids{55} && channels[1].said.empty()),
              "place: the answer goes where the line was said");

        // Who left it is no listener, by name neither; the only one left needs no router
        fixture();
        players[3].guild = 6;
        leaves(channels[0], 44);
        hears(&players[2], at.source, LANG_COMMON, text, three, at.place);
        Check(asked() == Guids{11, 55}, "place: a bot of another guild or off the channel is no listener");
        fixture();
        players[3].team = 1;
        hears(&players[2], at.source, LANG_COMMON, text, three, at.place);
        Check(asked() == Guids{11, 55}, "place: nor is the other side");
        fixture();
        players[0].guild = players[3].guild = 0;
        leaves(channels[0], 11);
        leaves(channels[0], 44);
        hears(&players[2], at.source, LANG_COMMON, "Hello, Person3.", three, at.place);
        Check(g_queue.size() == 1 && !g_queue[0].route && g_queue[0].request.botGuid == 55 &&
                  g_queue[0].request.channelName == at.place.name,
              "place: the only listener gets the line, with its channel");
        fixture();
        players[2].guild = 0;
        leaves(channels[0], 33);
        hears(&players[2], at.source, LANG_COMMON, text, three, at.place);
        Check(g_queue.empty(), "place: a speaker outside it reaches nobody");

        // Whom the speaker talked with lately, or an online guild member, is asked about wherever it is, once
        fixture();
        players[5].map = 0;
        guildFar = {&players[5]};
        Check(BridgeSubmit(&players[5], &players[2], SRC_WHISPER_LOCAL, "Hello.", true, "scope") &&
                  BridgeSubmit(&players[3], &players[2], SRC_WHISPER_LOCAL, "Hello.", true, "scope") &&
                  BridgeSubmit(&players[6], &players[1], SRC_WHISPER_LOCAL, "Hello.", true, "scope"),
              "place: talk fixture");
        g_queue.clear();
        hears(&players[2], at.source, LANG_COMMON, text, three, at.place);
        Guids listed = asked();
        std::ranges::sort(listed);
        Check(listed == Guids{11, 44, 55, 66}, "place: who talked with the speaker is listed from afar, once");
        g_queue.clear();
        players[5].guild = 0;
        leaves(channels[0], 66);
        hears(&players[2], at.source, LANG_COMMON, text, three, at.place);
        Check(asked().size() == 3, "place: unless it is not in it");

        // The bound
        fixture();
        std::vector<Player*> crowd;
        for (std::size_t i = 3; i < 43; ++i)
            crowd.push_back(&players[i]);
        listenersRead = 0;
        hears(&players[2], at.source, LANG_COMMON, text, crowd, at.place);
        Check(asked().size() == OllamaRouter::MaxListeners && listenersRead == OllamaRouter::MaxListeners,
              "place: at most twelve of a crowd are listed and read");
        fixture();
        for (Player* bot : crowd)
        {
            bot->guild = 6;
            leaves(channels[0], bot->guid);
        }
        findCalls = 0;
        hears(&players[2], at.source, LANG_COMMON, text, crowd, at.place);
        Check(g_queue.empty() && !findCalls, "place: who is not in it costs no capture");

        // Who leaves while the model thinks does not answer
        for (uint64_t const gone : {uint64_t(11), uint64_t(33)})
        {
            fixture();
            hears(&players[2], at.source, LANG_COMMON, text, {&players[0]}, at.place);
            Check(g_queue.size() == 1, "place: late fixture");
            players[gone / 11 - 1].guild = 6;
            leaves(channels[0], gone);
            run();
            OllamaBotRandomChatter::Tick();
            Check(!routeCalls && !guildCalls, "place: nothing is said to a place one of the two has left");
        }

        // A watch armed there wakes there
        fixture();
        hears(&players[2], at.source, LANG_COMMON, text, {&players[0]}, at.place);
        OllamaBridge::Watch watch;
        watch.id = "watch-place";
        watch.botGuid = 11;
        watch.partnerGuid = players[2].guid;
        watch.source = OriginOf(at.source);
        watch.place = at.place;
        watch.contextId = g_queue.back().request.bridgeTicket.scope.contextId;
        watch.condition = OllamaBridge::WatchCondition::Time;
        watch.depth = 1;
        watch.originUnixMs = OllamaBridge::Now().unixMs;
        Check(Wakes(watch) && g_queue.back().request.source == at.source &&
                  g_queue.back().request.channelName == at.place.name && g_queue.back().request.scopeKey == key &&
                  !std::ranges::count(g_queue.back().request.bridgeTicket.request.input.observations, at.line),
              "place: a wake speaks where the talk was, and nobody spoke");
    }

    // Guild chat reaches whom the guild's ranks let listen, from whom they let speak
    fixture();
    players[3].guildRights = GR_RIGHT_GCHATSPEAK;
    players[4].guildRights = GR_RIGHT_GCHATLISTEN;
    hears(&players[2], SRC_GUILD_LOCAL, LANG_COMMON, text, three);
    Check(asked() == Guids{11, 55}, "place: a bot whose rank may not listen to guild chat is no listener");
    fixture();
    players[2].guildRights = GR_RIGHT_GCHATLISTEN;
    hears(&players[2], SRC_GUILD_LOCAL, LANG_COMMON, text, three);
    Check(g_queue.empty(), "place: a speaker whose rank may not speak there reaches nobody");

    // A failed answer: the outage line is for whoever the line names, by itself or by the router, never for an only
    // listener's sake
    auto const failed = [&](ChatChannelSourceLocal source, ChannelPlace const& place)
    {
        apiResult = {};
        run();
        OllamaBotRandomChatter::Tick();
        Check(g_queue.empty() && g_done.empty(), "outage: the turn is over");
        return routeCalls == 1 && routedText == OllamaBridge::DispatchOutageText() &&
               (source != SRC_GUILD_LOCAL || guildCalls == 1) && (!place.id || channels[0].said.size() == 1);
    };
    for (auto const& [source, place] : {std::pair<ChatChannelSourceLocal, ChannelPlace>{SRC_SAY_LOCAL, {}},
                                        {SRC_YELL_LOCAL, {}},
                                        {SRC_GUILD_LOCAL, {}},
                                        {SRC_GENERAL_LOCAL, westfall}})
    {
        fixture();
        hears(&players[2], source, LANG_COMMON, text, {&players[3]}, place);
        Check(g_queue.size() == 1 && g_queue[0].request.directAddress && !failed(source, place) && !routeCalls,
              "outage: the only listener of an open line stays silent");
        fixture();
        std::string const named = "Well, " + players[3].GetName() + "?";
        hears(&players[2], source, LANG_COMMON, named, {&players[3]}, place);
        Check(g_queue.size() == 1 && failed(source, place), "outage: a named bot says it");
        fixture();
        routerResult.picks = {{44, "addressed"}};
        hears(&players[2], source, LANG_COMMON, text, three, place);
        run();
        OllamaBotRandomChatter::Tick();
        Check(g_queue.size() == 1 && failed(source, place), "outage: a bot the router found addressed says it");
    }

    // Languages: a channel line has one, guild chat none
    fixture();
    players[4].tongue = 111;
    hears(&players[2], SRC_GENERAL_LOCAL, LANG_DWARVISH, text, three, westfall);
    Check(g_queue.size() == 1 && !g_queue[0].route && g_queue[0].request.botGuid == 55,
          "place: who does not understand a channel line is no listener");
    fixture();
    hears(&players[2], SRC_GUILD_LOCAL, LANG_DWARVISH, text, three);
    Check(asked().size() == 3, "place: everyone understands guild chat");
    fixture();
    for (Player& player : players)
        player.guild = 0;
    hears(&players[2], SRC_GUILD_LOCAL, LANG_COMMON, text, three);
    Check(g_queue.empty(), "place: to have no guild is no common guild");

    // The switch, the channel of the same id in another zone, and a line without its channel or its reason
    fixture();
    g_DisableForGuild = true;
    hears(&players[2], SRC_GUILD_LOCAL, LANG_COMMON, text, three);
    Check(g_queue.empty(), "place: the switch for guild chat silences it");
    hears(&players[2], SRC_GENERAL_LOCAL, LANG_COMMON, text, three, westfall);
    Check(asked().size() == 3, "place: and no channel");
    fixture();
    hears(&players[2], SRC_GENERAL_LOCAL, LANG_COMMON, text, {&players[0]}, westfall);
    std::string const revision = g_bridgeBindings.at(0).view.guard.scope.contextRevision;
    channels[1].members = channels[0].members;
    hears(&players[2], SRC_GENERAL_LOCAL, LANG_COMMON, text, {&players[0]},
                {GENERAL_CHANNEL, "General - Duskwood"});
    Check(g_bridgeBindings.size() == 1 && g_bridgeBindings[0].view.guard.scope.contextRevision != revision &&
              g_queue.back().request.channelName == "General - Duskwood",
          "place: another zone's channel is another talk");
    hears(&players[2], SRC_GENERAL_LOCAL, LANG_COMMON, text, {&players[0]},
                {TRADE_CHANNEL, "General - Duskwood"});
    Check(g_bridgeBindings.size() == 2, "place: another channel stands beside it");
    fixture();
    Check(!BridgeSubmit(&players[0], &players[2], SRC_GENERAL_LOCAL, text, true, "key"),
          "place: a channel line without its channel is refused");
    Check(!BridgeSubmit(&players[0], &players[2], SRC_GUILD_LOCAL, text, false, "key") &&
              !BridgeSubmit(&players[0], &players[2], SRC_GENERAL_LOCAL, text, false, "key", nullptr, {}, westfall),
          "place: unaddressed and without a reason nobody answers");
    AdapterFixture();
}

// VB20b: battleground chat. One bot of the side answers a person's line, in battleground chat; a whisper to a bot of the
// side is heard too, and every other raid stays shut.
void SideLineTests()
{
    std::string const text = "Two of you to the mill, please.";
    std::vector<Player*> const three{&players[0], &players[3], &players[4]};
    auto const fixture = []
    {
        AdapterFixture();
        OpenChannel();
        secondBot = true;
        for (std::size_t i = 3; i < std::size(players); ++i)
            players[i].human = false;
        party.members = {{ObjectGuid(11)}, {ObjectGuid(33)}, {ObjectGuid(44)}, {ObjectGuid(55)}};
        party.raid = party.battleground = true;
        // Far beyond a say, the last the nearest
        players[0].distance = 300;
        players[3].distance = 200;
        players[4].distance = 100;
        saidToSide.clear();
        routerAsked.clear();
    };
    auto const heard = [&three](std::string const& line, ChatChannelSourceLocal source = SRC_BATTLEGROUND_LOCAL)
    {
        BridgeHeard(&players[2], source, LANG_COMMON, line,
                    source == SRC_WHISPER_LOCAL ? std::vector<Player*>{&players[3]} : three);
        return g_queue.size() == 1 && !g_queue[0].route ? g_queue[0].request.botGuid : 0;
    };

    Check(BridgeTakes(SRC_BATTLEGROUND_LOCAL, 0) && !BridgeTakes(SRC_RAID_LOCAL, 0) &&
              BridgeCommandLine(SRC_BATTLEGROUND_LOCAL, "#follow"),
          "side: battleground chat is taken, a raid's not, a command line is a command");
    fixture();
    Check(heard(text) == 55, "side: the nearest answers, however far, and no router is asked");
    {
        OllamaChatRequest const& request = g_queue[0].request;
        auto const& input = request.bridgeTicket.request.input;
        Check(request.source == SRC_BATTLEGROUND_LOCAL && request.directAddress && input.text == text &&
                  input.channel == "direct" && std::ranges::count(input.observations, "It was said in battleground chat.") == 1,
              "side: the bot is told where it was said");
    }
    apiResult = {};
    apiResult.ok = true;
    apiResult.text = "On our way.";
    Task task = std::move(g_queue.front());
    g_queue.pop_front();
    std::thread([&task] { RunBridgeTask(task); }).join();
    OllamaBotRandomChatter::Tick();
    Check(routeCalls == 1 && routedText == "On our way." && saidToSide == std::vector<uint64_t>{55} &&
              routerAsked.empty() && g_queue.empty(),
          "side: the answer goes to battleground chat, once");

    fixture();
    Check(heard("Person3, to the mill!") == 44, "side: a named bot answers");
    fixture();
    players[4].alive = false;
    Check(heard(text) == 44, "side: a dead one does not while another lives");
    fixture();
    players[4].combat = players[3].combat = true;
    Check(heard(text) == 11, "side: nor one that fights while another is free");
    fixture();
    for (Player* bot : three)
        bot->combat = true;
    Check(heard(text) == 55, "side: with all in a fight the nearest");
    fixture();
    Check(heard(text) == 55 && (heard("And one to the farm."), g_queue.size() == 2) &&
              g_queue[1].request.botGuid == 44,
          "side: one that still owes an answer is not free");
    fixture();
    Check(heard(text, SRC_WHISPER_LOCAL) == 44, "side: a whisper reaches a bot of the side");

    fixture();
    Check(!BridgeOpen(&players[3], &players[2], SRC_WHISPER_LOCAL, {}, "You just asked a player to join.", false, "key",
                      nullptr, nullptr) &&
              g_queue.empty(),
          "side: a bot in a battleground starts no talk");

    // Who is not spoken to
    fixture();
    party.battleground = false;
    Check(!heard(text) && !heard(text, SRC_WHISPER_LOCAL), "side: a plain raid stays shut");
    fixture();
    for (Player* bot : three)
        bot->arena = true;
    Check(!heard(text) && !heard(text, SRC_WHISPER_LOCAL), "side: so does an arena team");
    fixture();
    Check(!heard(text, SRC_PARTY_LOCAL) && !heard(text, SRC_SAY_LOCAL),
          "side: party chat and say in a battleground stay shut");
    fixture();
    Group other = party;
    other.guid = 100;
    players[2].group = &other;
    Check(!heard(text), "side: a line of another group");
    players[2].group = nullptr;
    Check(!heard(text), "side: of nobody's group");
    fixture();
    players[2].human = false;
    Check(!heard(text), "side: a bot's call opens nothing");
    fixture();
    g_DisableForParty = true;
    Check(!heard(text), "side: the switch for party chat silences it");

    // Another battleground is another conversation, and an answer on its way does not reach it
    fixture();
    Check(heard(text) == 55, "side: line for the group change");
    party.guid = 101;
    Task late = std::move(g_queue.front());
    g_queue.pop_front();
    std::thread([&late] { RunBridgeTask(late); }).join();
    OllamaBotRandomChatter::Tick();
    Check(saidToSide.empty(), "side: an answer does not follow into the next battleground");
    AdapterFixture();
}

int main()
{
    if (!InstallTestAbilities())  // LC3: the verbs and topics are the installed index's.
    {
        std::cerr << "FAIL: the ability double was refused\n";
        return 1;
    }
    try
    {
        GuardTests();
        GroupChangeTests();
        AdmissionTests();
        CapacityTests();
        PublicationTest();
        ClaimedScopeTests();
        TerminalTests();
        CauseLineTests();
        WakeTests();
        SilentTests();
        WaitTests();
        SplitTests();
        DrainTest();
        AdapterTests();
        AnnounceTests();
        StateTests();
        BindingTests();
        BotLineTests();
        RouteTests();
        HeardTests();
        StarterRouteTests();
        ChainTests();
        OpenLineTests();
        PlaceLineTests();
        OpenQuestionTests();
        SideLineTests();
        g_queue.clear();
        g_done.clear();
        OllamaDispatch_Stop();
        Check(g_OllamaHttpStop, "WTR4b: a stop ends the workers' waits");
        Check(!OllamaBridge::DispatchSlot::Used(), "final no leaked slots");
        std::cout << checks << " dispatch bridge checks passed (production dispatcher and adapter; game/API doubles)\n";
        return 0;
    }
    catch (std::exception const& error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
