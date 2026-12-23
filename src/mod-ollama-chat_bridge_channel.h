#ifndef MOD_OLLAMA_CHAT_BRIDGE_CHANNEL_H
#define MOD_OLLAMA_CHAT_BRIDGE_CHANNEL_H

#include <span>
#include <unordered_map>
#include <variant>

#include "BridgeAbilities.h"
#include "PastRules.h"
#include "mod-ollama-chat_bridge.h"
#include "mod-ollama-chat_bridge_intent.h"
#include "mod-ollama-chat_bridge_watch.h"

namespace OllamaBridge
{
// LC.35: the query and command ids one route may open; one more is refused as overload (LC.38). A route lives at most
// 120 s and the ledger holds live routes only, so it holds no more routes than the world has tickets.
constexpr std::size_t ChannelMaxRouteIds = 64;
constexpr std::size_t ChannelMaxUnits = 40;
constexpr std::size_t ChannelMaxTopicBytes = 16384;  // DS.14 (d): one bot_state topic's entries, encoded.
constexpr std::size_t ChannelMaxTopicName = 64;     // Bytes of one entry's name, cut on a character boundary.
constexpr std::size_t ChannelMaxTopicText = 200;    // LC7: bytes of a record topic entry's sentence, cut the same.

enum class ChannelError : uint8_t
{
    None,
    Unauthorized,
    Inactive,
    Invalid,
    TooLarge,
    Stale,
    Duplicate,
    Capacity,
    Closed,
    Unknown
};

char const* ChannelErrorName(ChannelError error);

enum class ChannelWork : uint8_t
{
    Generation,
    Query
};

struct ChannelEnvelope
{
    std::string instance;
    std::string provider;
    std::string epoch;
    std::string requestId;
    int64_t deadlineUnixMs = 0;
};

// The game's own failure answer (FinishFailure); the channel takes no failure inbound (LCB6a).
enum class ChannelFailure : uint8_t
{
    Unavailable,
    Timeout,
    InvalidInput,
    Cancelled
};
enum class ChannelOutcome : uint8_t
{
    Applied,
    Rejected,
    Failed
};

// LC3: what one step of a stepped command came to, worded by the executor: a refusal of playerbots' table in its word
// and sentence (the catalogue's), any other reason in DescribeRefusal's. Applied leaves both empty.
struct ChannelStepResult
{
    ChannelOutcome outcome = ChannelOutcome::Rejected;
    std::string reason;
    std::string reasonText;
};

enum class QueryKind : uint8_t
{
    ObservableGroup,
    BotState,   // DS.14 (d), J5f-b: one topic of the bot's own state.
    Catalogue,  // LC3: the ability catalogue; plain data, it names no unit.
    PastEvent   // LC20c: one permanent event of the bot's record with the bots that took part.
};

// The topics before Needs have an entry shape of their own. LC16c: a topic row of the installed index from Needs on is
// answered in the lines form.
constexpr std::size_t StateTopicCount = static_cast<std::size_t>(PlayerbotBridge::BotStateTopic::Needs);

// The installed catalogue's word for a topic. LCB1e: a result carries at most its catalogue row's limit of entries.
char const* StateTopicName(PlayerbotBridge::BotStateTopic topic);

// LC3: the ability catalogue as plain data, mod-playerbots' one table of acts and topics (PlayerbotBridge::Catalogue)
// with its hash. The game adapter installs it once on the world thread before the channel takes requests; a selftest
// installs a double. Commands and bot_state queries read their acts and topic names from it and query: catalogue
// answers with it, so the channel keeps no word list of its own.
struct AbilityParam
{
    std::string name;
    std::string kind;  // unit, place, item, spell, quest, choice or count
    std::string sentence;
    std::vector<std::string> choices;
    // An act's; a topic's argument leaves it unread.
    PlayerbotBridge::OrderField field = PlayerbotBridge::OrderField::Target;
};

struct AbilityRefusal
{
    std::string word;
    std::string sentence;
};

// One catalogue row, its parts in PlayerbotBridge::AbilityData's order.
struct AbilityRow
{
    bool topic = false;
    uint8_t code = 0;  // An act's playerbots Intent value, a topic's BotStateTopic value.
    std::string name;
    std::string sentence;
    std::vector<AbilityParam> params;
    std::vector<AbilityRefusal> refusals;
    std::string effect;  // PlayerbotBridge::EffectWord: the bridge keeps no part an act changes (LC.36).
    std::string done;    // The word of when it is done.
    std::string state;
    std::string event;
    std::size_t limit = 0;
};

struct AbilityIndex
{
    uint64_t hash = 0;             // The catalogue text's FNV-1a 64; the wire sends it as 16 lowercase hex digits.
    uint32_t version = 0;          // The catalogue text's format.
    std::size_t maxSteps = 0;      // The most steps one order takes.
    std::vector<AbilityRow> rows;  // The acts, then the topics, in the table's order.
};

// The bytes the encoded catalogue may take (the hub's MAX_CATALOGUE_BYTES); the bridge reads it whole, its answer
// within MaxCatalogueResponseBytes.
constexpr std::size_t ChannelMaxCatalogueBytes = 49152;

// Installs the index and returns the bytes its catalogue encodes to (0 when the index is refused or its text is not
// UTF-8). An index with a duplicate row word, act code or topic code, a parameter field the channel does not fill or
// a topic with more than one parameter is refused: the channel then holds an empty index (every act and topic
// unknown, no catalogue). A catalogue that is not UTF-8 or over ChannelMaxCatalogueBytes drops only the catalogue
// answer: the acts and topics stand (LC.23). World thread only, once at startup.
std::size_t SetAbilityIndex(AbilityIndex index);
AbilityIndex const& Abilities();
bool CatalogueInstalled();  // Whether a catalogue query has an answer.

// One raw entry of a bot_state topic, as the game read it; FinishTopic filters, bounds and names the keys.
//   inventory:  name, kind "equipped"/"bag", first = item quality 0..7, second = stack count
//   quests:     name = title, kind "active"/"complete"/"failed", first = objectives done, second = needed
//   cooldowns:  name, first = seconds left
//   strategies: name (whitelisted), kind "combat"/"non_combat"
//   spells:     name, first = rank (0 = none)
//   plan, options, route, quest_plan, bags, places (WT18b): kind = the game's row word (LCB1e: any wire word, the
//               bridge decides what it shows), name (words, or a quest title or bind area), first = value, second =
//               extra (0..4294967295 each), text = the game's sentence when it sends one
//   history, lately, known (LC7): the planner shape and text = one sentence (1..ChannelMaxTopicText bytes)
//   any other topic of the index (LC16c): history's shape, kind = the game's row word
struct StateEntry
{
    std::string name;
    std::string kind;
    int64_t first = 0;
    int64_t second = 0;
    std::string text = {};  // A default, so older brace inits stay complete.
    std::string side = {};  // LC18g: a place row's side (alliance, horde, neutral); sent only when one of them.
    uint32_t event = 0;     // LC20c: a permanent history row's record event id; 0: none.
    std::string colour = {};  // LC20c: that event's colour line; empty: not coloured yet.
};

struct ChannelQuery
{
    uint64_t controllerGuid = 0;
    uint64_t botGuid = 0;
    QueryKind kind = QueryKind::ObservableGroup;
    PlayerbotBridge::BotStateTopic topic = PlayerbotBridge::BotStateTopic::Inventory;  // Only for QueryKind::BotState.
    std::string place;                         // WT18b: route only, the place the route goes to.
    uint32_t eventId = 0;                      // LC20c: only for QueryKind::PastEvent, never 0 there.
};
// J6e-c: arm, replace or clear the route bot's watch; its id shares the command replay namespace.
struct ChannelWatch
{
    std::string commandId;
    uint64_t botGuid = 0;
    WatchCondition condition = WatchCondition::None;
    int64_t untilUnixMs = 0;
};
// LC20b: the `store` packet, the bridge's write of bots' past (playerbots PastRules.h and BotPastMgr, LC20a). Its id
// shares the command replay namespace. Its rows name the bots it writes: the route's own bot, and other bots only
// inside the same write (the holders of a shared id the route bot's rows carry, or participants of an event the route
// bot took part in). The bounds are PastRules' own.
enum class StoreOp : uint8_t
{
    BackgroundSet,     // statements: botGuid, ordinal, text, version, sharedId, source
    BackgroundRevise,  // statements: botGuid, ordinal, text, version
    ColourSet          // eventId, lines: botGuid, text, version
};
struct StoreRow
{
    uint64_t botGuid = 0;
    uint8_t ordinal = 0;  // Background rows only.
    std::string text;
    uint8_t version = 0;
    uint32_t sharedId = 0;  // background.set: 0 = the bot's own statement.
    PastRules::Source source = PastRules::Source::Writer;
};
struct ChannelStore
{
    std::string storeId;
    uint64_t botGuid = 0;
    uint64_t controllerGuid = 0;
    StoreOp op = StoreOp::BackgroundSet;
    uint32_t eventId = 0;  // colour.set only.
    std::vector<StoreRow> rows;
};
constexpr std::size_t ChannelMaxStoreRows = 64;  // One write's rows: a raid's colour lines, a family's background.

// What the store's authority rule asks of the world, and its write; the game adapter on the world thread, a double in
// the selftests. Reads are copies of the in-memory past and record; no call queries the database.
class StoreWorld
{
public:
    virtual ~StoreWorld() = default;
    virtual bool Known(uint64_t botGuid) = 0;                          // A bot of this realm, never a real player.
    virtual uint32_t SharedId(uint64_t botGuid, uint8_t ordinal) = 0;  // Its statement's shared id; 0: none or own.
    virtual bool InEvent(uint64_t botGuid, uint32_t eventId) = 0;      // It has a record row of that event id.
    virtual PastRules::Refusal Check(StoreOp op, uint32_t eventId, StoreRow const& row) = 0;  // Apply's, unwritten.
    virtual PastRules::Refusal Apply(StoreOp op, uint32_t eventId, StoreRow const& row) = 0;
};

// Checks every row (known bot, PastRules' bounds, authority, the store's own refusals), then, only when every row
// passes, writes each through world.Apply. One reason per row in order: empty when applied, skipped when another row
// refused the write, else unknown_bot, bound, not_participant, missing or minor.
std::vector<std::string> ApplyStore(ChannelStore const& store, StoreWorld& world);

// LCB6a: the channel's only inbound types; a generation's reply returns in its HTTP response. LC20b: store.
using ChannelPayload = std::variant<ChannelQuery, ChannelCommand, ChannelWatch, ChannelStore>;

// Owned values only. Successful decode is staging, never an effect-execution grant.
struct ChannelMessage
{
    ChannelEnvelope envelope;
    ChannelPayload payload;
};

// World-thread owner; no mutex, game objects, transport, queue or activation acknowledgement.
// LCB6b: the replay ledger only (route ids, their query, command and watch ids, deadlines, terminals). Whether a
// conversation is current is WorldPolicy's, which WorldChannel asks; the ledger keeps no scope table.
class ChannelPolicy
{
public:
    explicit ChannelPolicy(std::size_t maxRouteIds = ChannelMaxRouteIds);
    ChannelPolicy(ChannelPolicy const&) = delete;
    ChannelPolicy& operator=(ChannelPolicy const&) = delete;

    bool Bind(Identity identity);
    void Retire();
    void Expire(Clock now);
    ChannelError OpenGeneration(WorldScope const& scope, std::string requestId, Deadline deadline, Clock now);
    // LC.35: forgets a route, its own id and the query and command ids opened under it; a late message of any of them
    // then finds no route (Unknown). A generation's terminal, its expiry and WorldChannel::Close drop it.
    void Drop(std::string const& route);

    // Unbound, it parses nothing (Inactive); the listener checked the bearer before the body was read (LCB6a).
    // current and expectedRequestId come from the trusted game route, NEVER from this body.
    // Non-query ids must match that route before state changes; queries carry independent ids, opened under the
    // route (an unknown route refuses them as Unknown) and dropped with it. Current checks the ledger entry (open,
    // identity, deadline) and that it is the same bot, controller and context; it never says whether that
    // conversation is still current (WorldPolicy does).
    ChannelError Receive(std::string const& body, WorldScope const& current, Clock now, ChannelMessage& message,
                         std::string const& expectedRequestId);
    bool Current(ChannelEnvelope const& envelope, WorldScope const& current, Clock now, bool requireOpen = true) const;
    ChannelError FinishQuery(ChannelEnvelope const& envelope, WorldScope const& current,
                             std::vector<Participant> const& observedUnits, Clock now, std::string& body);
    // J5f-b: a bot_state result (`topic`, `entries`); a query id still never authorizes a command.
    ChannelError FinishTopic(ChannelEnvelope const& envelope, WorldScope const& current,
                             PlayerbotBridge::BotStateTopic topic,
                             std::vector<StateEntry> const& entries, Clock now, std::string& body);
    // LC3: a catalogue result (`catalogue`: hash, version, abilities, maxSteps, rows), the installed index's.
    ChannelError FinishCatalogue(ChannelEnvelope const& envelope, WorldScope const& current, Clock now,
                                 std::string& body);
    // LC20c: a past_event result (`event`: eventId, kind, text, daysAgo, participants), the asking bot first. A
    // participant without a usable name or guid, or one named twice, is left out; those that no longer fit
    // MaxResponseBytes are dropped from the end. Answers the failure `unavailable` when the asking bot, the kind or the
    // text is unusable.
    ChannelError FinishPastEvent(ChannelEnvelope const& envelope, WorldScope const& current,
                                 PlayerbotBridge::PastEvent const& event, Clock now, std::string& body);
    ChannelError FinishFailure(ChannelEnvelope const& envelope, ChannelFailure failure, WorldScope const& current,
                               Clock now, std::string& body);
    // J5e: a rejected or failed outcome carries `reason` and `reasonText` (None words as cannot_now or failed).
    // LC3: a stepped command (steps, as submitted) also carries `steps`, one entry per step: the ones that ran (ran,
    // each but the last applied) with their outcome, the others skipped. Its outcome is applied only when every step
    // applied, and a step that ran and ended the order gives the order its reason.
    ChannelError FinishCommand(ChannelEnvelope const& envelope, std::string const& commandId, ChannelOutcome outcome,
                               WorldScope const& current, Clock now, std::string& body,
                               CommandRefusal refusal = CommandRefusal::None,
                               std::span<PlayerbotBridge::Order const> steps = {},
                               std::span<ChannelStepResult const> ran = {});
    // J6e-c: `watch.result` with outcome armed, cleared or rejected (rejected also `reason` and `reasonText`).
    ChannelError FinishWatch(ChannelEnvelope const& envelope, std::string const& commandId, WatchOutcome outcome,
                             WorldScope const& current, Clock now, std::string& body,
                             CommandRefusal refusal = CommandRefusal::None);
    // LC20b: `store.result`, outcome applied when every row applied, else refused with the first refused row's
    // reason; `rows` gives each row's botGuid, outcome and reason. reasons: ApplyStore's, one per row.
    ChannelError FinishStore(ChannelEnvelope const& envelope, ChannelStore const& store,
                             std::vector<std::string> const& reasons, WorldScope const& current, Clock now,
                             std::string& body);
    std::size_t RequestReservations() const { return _requests.size(); }
    std::size_t CommandReservations() const { return _commands.size(); }
    std::size_t Pending() const;

private:
    struct RequestEntry
    {
        ChannelEnvelope envelope;
        WorldScope scope;
        Deadline until;
        ChannelWork work = ChannelWork::Generation;
        bool terminal = false;
        bool invalid = false;
        std::vector<std::string> queries;   // A generation route's query ids, dropped with it.
        std::vector<std::string> commands;  // Its command and watch ids, dropped with it.
    };
    struct CommandEntry
    {
        std::string requestId;
        bool terminal = false;
    };
    ChannelError Open(WorldScope const& scope, std::string requestId, Deadline deadline, ChannelWork work, Clock now,
                      std::string const& route = {});
    bool const _validLimits;
    std::size_t const _maxRouteIds;
    Identity _identity;
    Clock _observed;  // Trusted clock high-water marks: heartbeat expiry cannot be undone by clock rollback.
    // The previous binding's epoch: a reconnect with it is refused. Epochs are fresh 128-bit random values, so no
    // longer history is kept (LC.35).
    std::string _previous;
    std::unordered_map<std::string, RequestEntry> _requests;  // Live routes and their queries only.
    std::unordered_map<std::string, CommandEntry> _commands;  // The live routes' command and watch ids.
};
}  // namespace OllamaBridge

#endif
