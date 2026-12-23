#include "mod-ollama-chat_bridge_channel.h"

#include <algorithm>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

#include "mod-ollama-chat_bridge_json.h"

namespace OllamaBridge
{
namespace
{
using Json = nlohmann::json;

bool ValidDeadline(Deadline deadline, Clock now)
{
    return now.unixMs >= 0 && now.unixMs <= MaxSafeInteger && now.steadyMs >= 0 && deadline.unixMs > now.unixMs &&
           deadline.unixMs <= MaxSafeInteger && deadline.unixMs - now.unixMs <= MaxLifetimeMs &&
           deadline.steadyMs > now.steadyMs && deadline.steadyMs - now.steadyMs <= deadline.unixMs - now.unixMs;
}

bool Alive(Deadline deadline, Clock now)
{
    return now.unixMs >= 0 && now.steadyMs >= 0 && now.unixMs < deadline.unixMs && now.steadyMs < deadline.steadyMs;
}

// WT18b: a place name (route query, go_to, meet_at): text of 1..64 bytes, not blank, no control characters (the
// parser already refused invalid UTF-8). It is a value the planner looks up, never command syntax.
std::string Place(Json const& value)
{
    auto const text = String(value);
    if (!UsableName(text, ChannelMaxPlaceName))
        throw std::runtime_error("invalid");
    return text;
}

// LC3: the installed ability index and its encoded catalogue (null while none is installed).
struct InstalledAbilities
{
    AbilityIndex index;
    Json catalogue;
};

InstalledAbilities& Installed()
{
    static InstalledAbilities installed;
    return installed;
}

// LC3: a choice parameter's value, one of the act's choice words, as its index.
uint8_t Choice(Json const& value, AbilityParam const& param)
{
    auto const word = String(value);
    auto const found = std::find(param.choices.begin(), param.choices.end(), word);
    if (found == param.choices.end() || found - param.choices.begin() > UINT8_MAX)
        throw std::runtime_error("invalid");
    return static_cast<uint8_t>(found - param.choices.begin());
}

// LC3: the steps of a stepped command, 1..maxSteps acts of the installed catalogue. Each is {act, params} with exactly
// the act's parameters by their catalogue names: a unit as `name` (its name) or `nameGuid`, a quest as `name` (its
// title) or `nameId`, exactly one of the two; names and places have Place's text rules. LC16c: an item or a spell as
// its name (Place's rules), a choice as one of its words, a count 1..ChannelMaxCount. A topic and an unknown word are
// no act.
std::vector<PlayerbotBridge::Order> Steps(Json const& value)
{
    auto const& index = Installed().index;
    if (!value.is_array() || value.empty() || value.size() > index.maxSteps)
        throw std::runtime_error("invalid");
    std::vector<PlayerbotBridge::Order> steps;
    for (auto const& entry : value)
    {
        if (!Exact(entry, {"act", "params"}) || !entry.at("params").is_object())
            throw std::runtime_error("invalid");
        auto const act = String(entry.at("act"));
        auto const row = std::find_if(index.rows.begin(), index.rows.end(), [&act](AbilityRow const& candidate)
                                      { return !candidate.topic && candidate.name == act; });
        if (row == index.rows.end())
            throw std::runtime_error("invalid");
        auto const& params = entry.at("params");
        PlayerbotBridge::Order step;
        step.Operation = static_cast<PlayerbotBridge::Intent>(row->code);
        for (auto const& param : row->params)
        {
            std::string const id = param.field == PlayerbotBridge::OrderField::Target    ? param.name + "Guid"
                                   : param.field == PlayerbotBridge::OrderField::QuestId ? param.name + "Id"
                                                                          : std::string();
            bool const named = params.contains(param.name);
            if (named == (!id.empty() && params.contains(id)))
                throw std::runtime_error("invalid");  // Neither form given, or both.
            auto const& given = params.at(named ? param.name : id);
            switch (param.field)
            {
                case PlayerbotBridge::OrderField::Target:
                    if (named)
                        step.TargetName = Place(given);
                    else
                        step.Target = Guid(given);
                    break;
                case PlayerbotBridge::OrderField::QuestId:
                    if (named)
                        step.QuestName = Place(given);
                    else if (!(step.QuestId = static_cast<uint32_t>(Integer(given, UINT32_MAX))))
                        throw std::runtime_error("invalid");
                    break;
                case PlayerbotBridge::OrderField::PlaceName:
                    step.PlaceName = Place(given);
                    break;
                case PlayerbotBridge::OrderField::Icon:
                    step.Icon = Choice(given, param);
                    break;
                case PlayerbotBridge::OrderField::Shape:
                    step.Shape = static_cast<PlayerbotBridge::FormationShape>(Choice(given, param) + 1);
                    break;
                case PlayerbotBridge::OrderField::ItemName:
                    step.ItemName = Place(given);
                    break;
                case PlayerbotBridge::OrderField::SpellName:
                    step.SpellName = Place(given);
                    break;
                case PlayerbotBridge::OrderField::Choice:
                    step.Choice = Choice(given, param);
                    break;
                case PlayerbotBridge::OrderField::Count:
                    if (!(step.Count = static_cast<uint32_t>(Integer(given, ChannelMaxCount))))
                        throw std::runtime_error("invalid");
                    break;
            }
        }
        if (params.size() != row->params.size())
            throw std::runtime_error("invalid");  // A key the act does not take.
        steps.push_back(std::move(step));
    }
    return steps;
}

ChannelCommand Command(Json const& body)
{
    // LCB2: one command form, its acts as `steps`; a body with any other key (the old `intent` and `params`) is
    // invalid.
    if (!Exact(body, {"version", "instance", "provider", "epoch", "requestId", "deadlineUnixMs", "type", "commandId",
                      "issuerGuid", "botGuid", "steps"}))
        throw std::runtime_error("invalid");
    ChannelCommand command;
    command.commandId = String(body.at("commandId"));
    command.issuerGuid = Guid(body.at("issuerGuid"));
    command.botGuid = Guid(body.at("botGuid"));
    if (!ValidIdentifier(command.commandId))
        throw std::runtime_error("invalid");
    command.steps = Steps(body.at("steps"));
    return command;
}

// J6e-c: a watch on the route's own bot; condition one of four names, untilUnixMs an absolute UTC time in ms.
ChannelWatch WatchMessage(Json const& body)
{
    if (!Exact(body, {"version", "instance", "provider", "epoch", "requestId", "deadlineUnixMs", "type", "commandId",
                      "botGuid", "condition", "untilUnixMs"}))
        throw std::runtime_error("invalid");
    ChannelWatch watch;
    watch.commandId = String(body.at("commandId"));
    watch.botGuid = Guid(body.at("botGuid"));
    watch.untilUnixMs = static_cast<int64_t>(Integer(body.at("untilUnixMs"), MaxSafeInteger));
    if (!ValidIdentifier(watch.commandId) || !ParseWatchCondition(String(body.at("condition")), watch.condition))
        throw std::runtime_error("invalid");
    return watch;
}

// LC20b: one write of bots' past, each op with its own keys and one row per bot (and ordinal). A text over its bound
// is not a parse error: ApplyStore refuses it as bound, so the bridge hears why.
ChannelStore StoreMessage(Json const& body)
{
    ChannelStore store;
    auto const op = String(body.at("op"));
    if (op == "background.set")
        store.op = StoreOp::BackgroundSet;
    else if (op == "background.revise")
        store.op = StoreOp::BackgroundRevise;
    else if (op == "colour.set")
        store.op = StoreOp::ColourSet;
    else
        throw std::runtime_error("invalid");
    bool const colour = store.op == StoreOp::ColourSet;
    bool const set = store.op == StoreOp::BackgroundSet;
    if (colour ? !Exact(body, {"version", "instance", "provider", "epoch", "requestId", "deadlineUnixMs", "type",
                               "storeId", "botGuid", "controllerGuid", "op", "eventId", "lines"})
               : !Exact(body, {"version", "instance", "provider", "epoch", "requestId", "deadlineUnixMs", "type",
                               "storeId", "botGuid", "controllerGuid", "op", "statements"}))
        throw std::runtime_error("invalid");
    store.storeId = String(body.at("storeId"));
    store.botGuid = Guid(body.at("botGuid"));
    store.controllerGuid = Guid(body.at("controllerGuid"));
    if (!ValidIdentifier(store.storeId))
        throw std::runtime_error("invalid");
    if (colour)
        store.eventId = static_cast<uint32_t>(Integer(body.at("eventId"), UINT32_MAX));
    if (colour && !store.eventId)
        throw std::runtime_error("invalid");
    auto const& rows = body.at(colour ? "lines" : "statements");
    if (!rows.is_array() || rows.empty() || rows.size() > ChannelMaxStoreRows)
        throw std::runtime_error("invalid");
    std::set<std::pair<uint64_t, uint8_t>> seen;
    for (auto const& value : rows)
    {
        if (colour ? !Exact(value, {"botGuid", "text", "version"})
            : set  ? !Exact(value, {"botGuid", "ordinal", "text", "version", "sharedId", "source"})
                   : !Exact(value, {"botGuid", "ordinal", "text", "version"}))
            throw std::runtime_error("invalid");
        StoreRow row;
        row.botGuid = Guid(value.at("botGuid"));
        row.text = String(value.at("text"));
        row.version = static_cast<uint8_t>(Integer(value.at("version"), UINT8_MAX));
        if (!colour)
            row.ordinal = static_cast<uint8_t>(Integer(value.at("ordinal"), UINT8_MAX));
        if (set)
        {
            row.sharedId = static_cast<uint32_t>(Integer(value.at("sharedId"), UINT32_MAX));
            auto const source = PastRules::SourceOf(std::string_view(String(value.at("source"))));
            if (!source)
                throw std::runtime_error("invalid");
            row.source = *source;
        }
        if (!row.version || !seen.insert({row.botGuid, row.ordinal}).second)
            throw std::runtime_error("invalid");
        store.rows.push_back(std::move(row));
    }
    return store;
}

Json EnvelopeJson(ChannelEnvelope const& envelope, char const* type)
{
    return Envelope(envelope.instance, envelope.provider, envelope.epoch, envelope.requestId, envelope.deadlineUnixMs,
                    type);
}

// J5f-b: a topic text on the wire; empty when unusable.
// A topic's name or sentence on one line: dropped whole when it holds a control character (stripping would join
// its words), else as the wire sends text.
std::string TopicText(std::string const& text, std::size_t max)
{
    if (std::any_of(text.begin(), text.end(), [](unsigned char c) { return c < 0x20 || c == 0x7F; }))
        return {};
    return WireText(text, max).value_or(std::string());
}
// Gameplay strategies the bot can talk about; every other playerbots strategy name is dropped.
bool StrategyAllowed(std::string const& name)
{
    static constexpr char const* allowed[] = {"tank",
                                              "tank assist",
                                              "heal",
                                              "dps",
                                              "dps assist",
                                              "dps aoe",
                                              "aoe",
                                              "cure",
                                              "buff",
                                              "boost",
                                              "cc",
                                              "threat",
                                              "potions",
                                              "food",
                                              "loot",
                                              "gather",
                                              "passive",
                                              "aggressive",
                                              "save mana",
                                              "close",
                                              "ranged",
                                              "behind",
                                              "avoid aoe",
                                              "kite",
                                              "mount",
                                              "quest",
                                              "grind",
                                              "rpg",
                                              "new rpg",
                                              "travel",
                                              "explore",
                                              "attack tagged",
                                              "follow",
                                              "stay",
                                              "guard",
                                              "runaway",
                                              "focus heal targets",
                                              "sit"};
    return std::any_of(std::begin(allowed), std::end(allowed), [&](char const* item) { return name == item; });
}

// LC3: the installed index's row of a topic; null for a topic it does not list.
AbilityRow const* TopicRowOf(PlayerbotBridge::BotStateTopic topic)
{
    for (auto const& row : Installed().index.rows)
        if (row.topic && row.code == static_cast<uint8_t>(topic))
            return &row;
    return nullptr;
}

// A wire word: 1..64 lower-case letters and underscores.
bool Word(std::string const& name)
{
    return !name.empty() && name.size() <= 64 &&
           std::all_of(name.begin(), name.end(), [](unsigned char c) { return (c >= 'a' && c <= 'z') || c == '_'; });
}

// LC3: any topic the installed catalogue lists. LC16c: one past the fourteen is answered in the lines form.
bool ParseTopic(std::string const& name, PlayerbotBridge::BotStateTopic& topic)
{
    for (auto const& row : Installed().index.rows)
        if (row.topic && row.name == name)
        {
            topic = static_cast<PlayerbotBridge::BotStateTopic>(row.code);
            return true;
        }
    return false;
}

// One entry with its topic's fixed keys, or false when the entry is unusable (dropped, never rejected whole).
bool TopicEntry(PlayerbotBridge::BotStateTopic topic, StateEntry const& entry, Json& value)
{
    auto const name = TopicText(entry.name, ChannelMaxTopicName);
    if (name.empty())
        return false;
    if (static_cast<std::size_t>(topic) >= StateTopicCount)
    {
        // LC16c: an open topic's entry, the record topics' shape; its row word any wire word.
        auto const text = TopicText(entry.text, ChannelMaxTopicText);
        if (!Word(entry.kind) || text.empty())
            return false;
        value = {{"row", entry.kind},
                 {"name", name},
                 {"text", text},
                 {"value", std::clamp<int64_t>(entry.first, 0, UINT32_MAX)},
                 {"extra", std::clamp<int64_t>(entry.second, 0, UINT32_MAX)}};
        // LC18g: a place's side word, only when the game sent one of the three (LC.23: an absent key stays absent).
        if (entry.side == "alliance" || entry.side == "horde" || entry.side == "neutral")
            value["side"] = entry.side;
        return true;
    }
    switch (topic)
    {
        case PlayerbotBridge::BotStateTopic::Inventory:
        {
            static constexpr char const* qualities[] = {"poor", "common",    "uncommon", "rare",
                                                        "epic", "legendary", "artifact", "heirloom"};
            if ((entry.kind != "equipped" && entry.kind != "bag") || entry.first < 0 || entry.first > 7)
                return false;
            value = {{"where", entry.kind},
                     {"name", name},
                     {"quality", qualities[entry.first]},
                     {"count", std::clamp<int64_t>(entry.second, 1, 1000)}};
            return true;
        }
        case PlayerbotBridge::BotStateTopic::Quests:
        {
            if (entry.kind != "active" && entry.kind != "complete" && entry.kind != "failed" && entry.kind != "given_up")
                return false;
            auto const needed = std::clamp<int64_t>(entry.second, 0, 10000);
            value = {{"title", name},
                     {"status", entry.kind},
                     {"done", std::clamp<int64_t>(entry.first, 0, needed)},
                     {"needed", needed}};
            // LC32b: a given-up quest's reason word; the game sends none for a cause it cannot put plainly.
            if (entry.kind == "given_up" &&
                (entry.text == "no_time" || entry.text == "nothing_found" || entry.text == "no_ender" ||
                 entry.text == "too_hard"))
                value["reason"] = entry.text;
            return true;
        }
        case PlayerbotBridge::BotStateTopic::Cooldowns:
            if (entry.first <= 0)
                return false;
            value = {{"name", name}, {"seconds", std::min<int64_t>(entry.first, 604800)}};
            return true;
        case PlayerbotBridge::BotStateTopic::Strategies:
            if (!StrategyAllowed(entry.name) || (entry.kind != "combat" && entry.kind != "non_combat"))
                return false;
            value = {{"name", entry.name}, {"kind", entry.kind}};
            return true;
        case PlayerbotBridge::BotStateTopic::Spells:
            value = {{"name", name}, {"rank", std::clamp<int64_t>(entry.first, 0, 99)}};
            return true;
        // WT18b: one shape for the planner's topics; the row word says what a row is.
        case PlayerbotBridge::BotStateTopic::Plan:
        case PlayerbotBridge::BotStateTopic::Options:
        case PlayerbotBridge::BotStateTopic::Route:
        case PlayerbotBridge::BotStateTopic::QuestPlan:
        case PlayerbotBridge::BotStateTopic::Bags:
        case PlayerbotBridge::BotStateTopic::Places:
        {
            // LCB1e: the game's row word, whichever it is, and its sentence when it sends one.
            if (!Word(entry.kind))
                return false;
            value = {{"row", entry.kind},
                     {"name", name},
                     {"value", std::clamp<int64_t>(entry.first, 0, UINT32_MAX)},
                     {"extra", std::clamp<int64_t>(entry.second, 0, UINT32_MAX)}};
            auto text = TopicText(entry.text, ChannelMaxTopicText);
            if (!text.empty())
                value["text"] = std::move(text);
            return true;
        }
        // LC7: the planner shape and the entry's sentence in its own field.
        case PlayerbotBridge::BotStateTopic::History:
        case PlayerbotBridge::BotStateTopic::Lately:
        case PlayerbotBridge::BotStateTopic::Known:
        {
            auto const text = TopicText(entry.text, ChannelMaxTopicText);
            if (!Word(entry.kind) || text.empty())
                return false;
            value = {{"row", entry.kind},
                     {"name", name},
                     {"text", text},
                     {"value", std::clamp<int64_t>(entry.first, 0, UINT32_MAX)},
                     {"extra", std::clamp<int64_t>(entry.second, 0, UINT32_MAX)}};
            // LC20c: history alone names a permanent event, with its colour line or that it has none yet.
            if (topic == PlayerbotBridge::BotStateTopic::History && entry.event)
            {
                value["event"] = entry.event;
                auto const colour = TopicText(entry.colour, PastRules::MAX_COLOUR_BYTES);
                if (colour.empty())
                    value["coloured"] = false;
                else
                    value["colour"] = colour;
            }
            return true;
        }
        default:  // From Needs on: the lines form above.
            break;
    }
    return false;
}

// LC20c: one participant of a past event with its fixed keys; false when its name or guid is unusable.
bool PastPerson(PlayerbotBridge::PastParticipant const& who, Json& value)
{
    auto const name = TopicText(who.name, ChannelMaxTopicName);
    if (!who.guid || name.empty())
        return false;
    Json traits = Json::array();
    for (auto const& trait : who.traits)
    {
        if (traits.size() >= MaxTraitWords)
            break;
        if (auto word = WireText(trait, MaxTraitBytes))
            traits.push_back(std::move(*word));
    }
    value = {{"guid", std::to_string(who.guid)}, {"name", name}, {"traits", std::move(traits)}};
    if (auto const colour = TopicText(who.colour, PastRules::MAX_COLOUR_BYTES); !colour.empty())
        value["colour"] = colour;
    return true;
}

// LC3: what this channel takes beyond the old wire, listed in its catalogue answer (not part of the hash). LC10:
// `facts`, the module sends input.facts, input.traits and the new state keys (around, servant, mount, deeds). LC20b:
// `past`, the channel takes the store packet (background.set, background.revise, colour.set). LC25b: `route`, the
// module asks who reacts to a line. LC20c: `past_read`, the module sends facts.before and the history's event keys and
// answers past_event.
constexpr char const* ChannelAbilities[] = {"catalogue", "names", "steps", "facts", "past", "route", "past_read"};
static_assert(MaxStateDeedBytes == ChannelMaxTopicText, "a deed on the wire is a whole record topic sentence");

std::string Hex16(uint64_t value)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string text(16, '0');
    for (std::size_t i = text.size(); i-- > 0; value >>= 4)
        text[i] = digits[value & 0xF];
    return text;
}

// One row's parts field for field, as PlayerbotBridge::CatalogueText lists them.
Json CatalogueRow(AbilityRow const& row)
{
    Json params = Json::array();
    for (auto const& param : row.params)
    {
        Json value = {
            {"name", param.name}, {"kind", param.kind}, {"sentence", param.sentence}, {"choices", param.choices}};
        params.push_back(std::move(value));
    }
    Json refusals = Json::array();
    for (auto const& refusal : row.refusals)
    {
        Json value = {{"word", refusal.word}, {"sentence", refusal.sentence}};
        refusals.push_back(std::move(value));
    }
    return {{"kind", row.topic ? "topic" : "act"},
            {"name", row.name},
            {"sentence", row.sentence},
            {"params", std::move(params)},
            {"refusals", std::move(refusals)},
            {"effect", row.effect},
            {"done", row.done},
            {"state", row.state},
            {"event", row.event},
            {"limit", row.limit}};
}

Json CatalogueJson(AbilityIndex const& index)
{
    Json abilities = Json::array();
    for (char const* ability : ChannelAbilities)
        abilities.push_back(ability);
    Json rows = Json::array();
    for (auto const& row : index.rows)
        rows.push_back(CatalogueRow(row));
    return {{"hash", Hex16(index.hash)},
            {"version", index.version},
            {"abilities", std::move(abilities)},
            {"maxSteps", index.maxSteps},
            {"rows", std::move(rows)}};
}

static_assert(ChannelMaxCatalogueBytes + 4096 < MaxCatalogueResponseBytes, "the catalogue answer's envelope fits");

// Every row a word of its own. LC16c: an act's code is its playerbots Intent value, one act each, and each parameter
// fills a field the channel knows. A topic's code is its BotStateTopic value, one topic each, with at most one
// parameter (its argument).
bool ValidIndex(AbilityIndex const& index)
{
    if (!index.version || !index.maxSteps || index.rows.empty())
        return false;
    std::set<std::string> names;
    std::set<uint8_t> acts;
    std::set<uint8_t> topics;
    for (auto const& row : index.rows)
    {
        bool const fields = std::all_of(row.params.begin(), row.params.end(),
                                        [](AbilityParam const& param)
                                        { return param.field <= PlayerbotBridge::OrderField::Count; });
        if (!Word(row.name) || !names.insert(row.name).second ||
            (row.topic ? row.params.size() > 1 || !topics.insert(row.code).second
                       : !fields || !acts.insert(row.code).second))
            return false;
    }
    return true;
}
}  // namespace

std::size_t SetAbilityIndex(AbilityIndex index)
{
    auto& installed = Installed();
    installed = {};
    if (!ValidIndex(index))
        return 0;
    // Only the catalogue query needs the encoded answer: one it cannot send leaves the acts and topics standing.
    std::size_t bytes = 0;
    Json catalogue;
    try
    {
        Json encoded = CatalogueJson(index);
        bytes = encoded.dump().size();  // Throws on text that is not UTF-8.
        if (bytes <= ChannelMaxCatalogueBytes)
            catalogue = std::move(encoded);
    }
    catch (std::exception const&)
    {
        bytes = 0;
    }
    installed = {std::move(index), std::move(catalogue)};
    return bytes;
}

AbilityIndex const& Abilities() { return Installed().index; }

bool CatalogueInstalled() { return Installed().catalogue.is_object(); }

// LC3: the installed catalogue's word for the topic.
char const* StateTopicName(PlayerbotBridge::BotStateTopic topic)
{
    auto const* row = TopicRowOf(topic);
    return row ? row->name.c_str() : "";
}

char const* ChannelErrorName(ChannelError error)
{
    switch (error)
    {
        case ChannelError::None:
            return "ok";
        case ChannelError::Unauthorized:
            return "unauthorized";
        case ChannelError::Inactive:
            return "inactive";
        case ChannelError::Invalid:
            return "invalid_input";
        case ChannelError::TooLarge:
            return "too_large";
        case ChannelError::Stale:
            return "stale";
        case ChannelError::Duplicate:
            return "duplicate";
        case ChannelError::Capacity:
            return "overload";  // LC.38: a bound left for a real resource; the bridge reads the status (429).
        case ChannelError::Closed:
            return "closed";
        case ChannelError::Unknown:
            return "unknown_request";
    }
    return "invalid_input";
}

ChannelPolicy::ChannelPolicy(std::size_t maxRouteIds)
    : _validLimits(maxRouteIds > 0 && maxRouteIds <= ChannelMaxRouteIds), _maxRouteIds(maxRouteIds)
{
}

void ChannelPolicy::Retire()
{
    _identity = {};
    _observed = {};
    _requests.clear();
    _commands.clear();
}

bool ChannelPolicy::Bind(Identity identity)
{
    Retire();
    if (!_validLimits || !ValidIdentifier(identity.instance) || !ValidIdentifier(identity.provider) ||
        !ValidIdentifier(identity.epoch) || identity.epoch == _previous)
        return false;
    _previous = identity.epoch;
    _identity = std::move(identity);
    return true;
}

void ChannelPolicy::Expire(Clock now)
{
    _observed = {std::max(_observed.unixMs, now.unixMs), std::max(_observed.steadyMs, now.steadyMs)};
    // LC.35: a generation route past its deadline is forgotten with its queries and commands. The ledger holds live
    // routes only, so this scan is bounded by them, not by the epoch's history.
    std::vector<std::string> expired;
    for (auto& [id, entry] : _requests)
        if (!Alive(entry.until, now) || !Alive(entry.until, _observed))
        {
            entry.invalid = true;
            if (entry.work == ChannelWork::Generation)
                expired.push_back(id);
        }
    for (auto const& route : expired)
        Drop(route);
}

void ChannelPolicy::Drop(std::string const& route)
{
    auto const found = _requests.find(route);
    if (found == _requests.end() || found->second.work != ChannelWork::Generation)
        return;
    for (auto const& id : found->second.queries)
        _requests.erase(id);
    for (auto const& id : found->second.commands)
        _commands.erase(id);
    _requests.erase(found);
}

std::size_t ChannelPolicy::Pending() const
{
    return std::count_if(
        _requests.begin(), _requests.end(), [&](auto const& pair)
        { return !pair.second.terminal && !pair.second.invalid && Alive(pair.second.until, _observed); });
}

ChannelError ChannelPolicy::Open(WorldScope const& scope, std::string requestId, Deadline deadline, ChannelWork work,
                                 Clock now, std::string const& route)
{
    Expire(now);
    // The scope is the trusted ticket's; whether it is still current is WorldPolicy's question (LCB6b).
    if (_identity.epoch.empty() || scope.instance != _identity.instance || scope.provider != _identity.provider ||
        scope.epoch != _identity.epoch || !scope.botGuid || !scope.controllerGuid)
        return ChannelError::Stale;
    if (!ValidIdentifier(requestId) || !ValidDeadline(deadline, now))
        return ChannelError::Invalid;
    if (_requests.contains(requestId))
        return ChannelError::Duplicate;
    RequestEntry* parent = nullptr;
    if (work == ChannelWork::Query)
    {
        auto const found = _requests.find(route);
        if (found == _requests.end() || found->second.work != ChannelWork::Generation)
            return ChannelError::Unknown;  // LC.35: a query opens under a live generation route only.
        parent = &found->second;
    }
    if (!Alive(deadline, _observed))
        return ChannelError::Stale;
    if (parent && parent->queries.size() + parent->commands.size() >= _maxRouteIds)
        return ChannelError::Capacity;
    ChannelEnvelope envelope{_identity.instance, _identity.provider, _identity.epoch, requestId, deadline.unixMs};
    if (parent)
        parent->queries.push_back(requestId);  // Element references survive the rehash below.
    _requests.emplace(std::move(requestId),
                      RequestEntry{std::move(envelope), scope, deadline, work, false, false, {}, {}});
    return ChannelError::None;
}

ChannelError ChannelPolicy::OpenGeneration(WorldScope const& scope, std::string requestId, Deadline deadline, Clock now)
{
    return Open(scope, std::move(requestId), deadline, ChannelWork::Generation, now);
}

bool ChannelPolicy::Current(ChannelEnvelope const& envelope, WorldScope const& current, Clock now,
                            bool requireOpen) const
{
    auto const found = _requests.find(envelope.requestId);
    if (found == _requests.end())
        return false;
    auto const& entry = found->second;
    return !entry.invalid && (!requireOpen || !entry.terminal) && envelope.instance == _identity.instance &&
           envelope.provider == _identity.provider && envelope.epoch == _identity.epoch &&
           envelope.deadlineUnixMs == entry.envelope.deadlineUnixMs && entry.scope.botGuid == current.botGuid &&
           entry.scope.controllerGuid == current.controllerGuid && entry.scope.contextId == current.contextId &&
           Alive(entry.until, now) && Alive(entry.until, _observed);
}

ChannelError ChannelPolicy::Receive(std::string const& body, WorldScope const& current, Clock now,
                                    ChannelMessage& message, std::string const& expectedRequestId)
{
    message = {};
    if (_identity.epoch.empty())
        return ChannelError::Inactive;
    if (body.size() > MaxRequestBytes)
        return ChannelError::TooLarge;
    try
    {
        auto const json = StrictParse(body);
        if (!json.is_object() || Integer(json.at("version"), 1) != 1)
            return ChannelError::Invalid;
        ChannelEnvelope envelope{String(json.at("instance")), String(json.at("provider")), String(json.at("epoch")),
                                 String(json.at("requestId")),
                                 static_cast<int64_t>(Integer(json.at("deadlineUnixMs"), MaxSafeInteger))};
        if (!ValidIdentifier(envelope.requestId))
            return ChannelError::Invalid;
        if (envelope.instance != _identity.instance || envelope.provider != _identity.provider ||
            envelope.epoch != _identity.epoch)
            return ChannelError::Stale;
        auto const type = String(json.at("type"));
        ChannelPayload payload;
        if (type == "query")
        {
            auto const kind = String(json.at("query"));
            ChannelQuery query;
            if (kind == "bot_state")
            {
                // J5f-b: one topic of the bot's own state; an unknown topic is invalid_input. LC16c: a topic with
                // a parameter (route's place, an open topic's name) takes it under its catalogue name, and only it.
                if (!ParseTopic(String(json.at("topic")), query.topic))
                    return ChannelError::Invalid;
                auto const& argument = TopicRowOf(query.topic)->params;
                if (argument.empty()
                        ? !Exact(json, {"version", "instance", "provider", "epoch", "requestId", "deadlineUnixMs",
                                        "type", "controllerGuid", "botGuid", "query", "topic"})
                        : !Exact(json,
                                 {"version", "instance", "provider", "epoch", "requestId", "deadlineUnixMs", "type",
                                  "controllerGuid", "botGuid", "query", "topic", argument.front().name.c_str()}))
                    return ChannelError::Invalid;
                if (!argument.empty())
                    query.place = Place(json.at(argument.front().name));
                query.kind = QueryKind::BotState;
            }
            else if (kind == "past_event")
            {
                if (!Exact(json, {"version", "instance", "provider", "epoch", "requestId", "deadlineUnixMs", "type",
                                  "controllerGuid", "botGuid", "query", "eventId"}))
                    return ChannelError::Invalid;
                query.kind = QueryKind::PastEvent;
                query.eventId = static_cast<uint32_t>(Integer(json.at("eventId"), UINT32_MAX));
                if (!query.eventId)
                    return ChannelError::Invalid;
            }
            else
            {
                // LC3: the catalogue takes observable_group's keys; it is plain data and names no unit.
                if ((kind != "observable_group" && kind != "catalogue") ||
                    !Exact(json, {"version", "instance", "provider", "epoch", "requestId", "deadlineUnixMs", "type",
                                  "controllerGuid", "botGuid", "query"}))
                    return ChannelError::Invalid;
                if (kind == "catalogue")
                    query.kind = QueryKind::Catalogue;
            }
            query.controllerGuid = Guid(json.at("controllerGuid"));
            query.botGuid = Guid(json.at("botGuid"));
            if (query.controllerGuid != current.controllerGuid || query.botGuid != current.botGuid)
                return ChannelError::Stale;
            if (now.unixMs < 0 || now.steadyMs < 0 || envelope.deadlineUnixMs <= now.unixMs ||
                envelope.deadlineUnixMs - now.unixMs > MaxLifetimeMs ||
                now.steadyMs > std::numeric_limits<int64_t>::max() - (envelope.deadlineUnixMs - now.unixMs))
                return ChannelError::Stale;
            Deadline const deadline{envelope.deadlineUnixMs, now.steadyMs + (envelope.deadlineUnixMs - now.unixMs)};
            auto const result = Open(current, envelope.requestId, deadline, ChannelWork::Query, now, expectedRequestId);
            if (result != ChannelError::None)
                return result;
            message = {std::move(envelope), query};
            return ChannelError::None;
        }
        if (envelope.requestId != expectedRequestId)
            return ChannelError::Invalid;
        // Fully validate syntax before reserving any replay id. LCB6a: query, command and watch are the only inbound
        // types; a generation's reply returns in its HTTP response, and its route ends here only by the game.
        if (type == "command")
            payload = Command(json);
        else if (type == "watch")
            payload = WatchMessage(json);
        else if (type == "store")
            payload = StoreMessage(json);  // LC20b
        else
            return ChannelError::Invalid;
        Expire(now);
        auto found = _requests.find(envelope.requestId);
        if (found == _requests.end())
            return ChannelError::Unknown;
        auto& entry = found->second;
        if (!Current(envelope, current, now, false))
            return ChannelError::Stale;
        if (entry.terminal)
            return ChannelError::Closed;
        if (auto const* command = std::get_if<ChannelCommand>(&payload))
        {
            if (entry.work == ChannelWork::Query || command->issuerGuid != entry.scope.controllerGuid ||
                command->botGuid != entry.scope.botGuid)
                return ChannelError::Invalid;
            if (_commands.contains(command->commandId))
                return ChannelError::Duplicate;
            if (entry.queries.size() + entry.commands.size() >= _maxRouteIds)
                return ChannelError::Capacity;
            _commands.emplace(command->commandId, CommandEntry{envelope.requestId});
            entry.commands.push_back(command->commandId);
        }
        else if (auto const* watch = std::get_if<ChannelWatch>(&payload))
        {
            // J6e-c: only on an open generation (or wake) route and for its own bot; the id is a command id.
            if (entry.work != ChannelWork::Generation || watch->botGuid != entry.scope.botGuid)
                return ChannelError::Invalid;
            if (_commands.contains(watch->commandId))
                return ChannelError::Duplicate;
            if (entry.queries.size() + entry.commands.size() >= _maxRouteIds)
                return ChannelError::Capacity;
            _commands.emplace(watch->commandId, CommandEntry{envelope.requestId});
            entry.commands.push_back(watch->commandId);
        }
        else
        {
            // LC20b: only on an open generation route, for its own bot and controller (the current talk); other bots
            // only inside the write (ApplyStore). The id is a command id: a replay is a duplicate and stores nothing.
            auto const& store = std::get<ChannelStore>(payload);
            if (entry.work != ChannelWork::Generation || store.botGuid != entry.scope.botGuid ||
                store.controllerGuid != entry.scope.controllerGuid)
                return ChannelError::Invalid;
            if (_commands.contains(store.storeId))
                return ChannelError::Duplicate;
            if (entry.queries.size() + entry.commands.size() >= _maxRouteIds)
                return ChannelError::Capacity;
            _commands.emplace(store.storeId, CommandEntry{envelope.requestId});
            entry.commands.push_back(store.storeId);
        }
        message = {std::move(envelope), std::move(payload)};
        return ChannelError::None;
    }
    catch (std::exception const&)
    {
        return ChannelError::Invalid;
    }
}

ChannelError ChannelPolicy::FinishQuery(ChannelEnvelope const& envelope, WorldScope const& current,
                                        std::vector<Participant> const& observedUnits, Clock now, std::string& body)
{
    body.clear();
    if (!Current(envelope, current, now) || _requests.at(envelope.requestId).work != ChannelWork::Query)
        return ChannelError::Stale;
    if (observedUnits.size() > ChannelMaxUnits)
        return ChannelError::TooLarge;
    Json units = Json::array();
    std::set<uint64_t> seen;
    for (auto const& unit : observedUnits)
    {
        if (!unit.guid || !seen.insert(unit.guid).second || !UsableText(unit.name, 128) || unit.healthPercent < -1 ||
            unit.healthPercent > 100 ||
            (!unit.role.empty() && unit.role != "tank" && unit.role != "healer" && unit.role != "damage"))
            return ChannelError::Invalid;
        Json value = {{"guid", std::to_string(unit.guid)}, {"name", unit.name}};
        if (unit.healthPercent >= 0)
            value["healthPercent"] = unit.healthPercent;
        if (!unit.role.empty())
            value["role"] = unit.role;
        if (unit.visibleTargetGuid)
            value["visibleTargetGuid"] = std::to_string(unit.visibleTargetGuid);
        units.push_back(std::move(value));
    }
    try
    {
        auto json = EnvelopeJson(envelope, "query.result");
        json["units"] = std::move(units);
        auto encoded = json.dump();
        if (encoded.size() > MaxResponseBytes)
            return ChannelError::TooLarge;
        _requests.at(envelope.requestId).terminal = true;
        body = std::move(encoded);
        return ChannelError::None;
    }
    catch (std::exception const&)
    {
        return ChannelError::Invalid;
    }
}

ChannelError ChannelPolicy::FinishTopic(ChannelEnvelope const& envelope, WorldScope const& current,
                                        PlayerbotBridge::BotStateTopic topic,
                                        std::vector<StateEntry> const& entries, Clock now, std::string& body)
{
    body.clear();
    AbilityRow const* const row = TopicRowOf(topic);
    if (!row)
        return ChannelError::Invalid;  // LC16c: a topic the installed index lists, any of its values.
    if (!Current(envelope, current, now) || _requests.at(envelope.requestId).work != ChannelWork::Query)
        return ChannelError::Stale;
    try
    {
        // Entries in the game's order, unusable and repeated ones dropped, cut at the catalogue row's limit (LCB1e) and
        // the byte bound.
        Json list = Json::array();
        std::set<std::string> seen;
        std::size_t bytes = 2;  // The enclosing brackets.
        for (auto const& entry : entries)
        {
            if (list.size() >= row->limit)
                break;
            Json value;
            if (!TopicEntry(topic, entry, value))
                continue;
            auto encoded = value.dump();
            auto const size = encoded.size() + (list.empty() ? 0 : 1);
            if (topic != PlayerbotBridge::BotStateTopic::Inventory && !seen.insert(std::move(encoded)).second)
                continue;
            if (bytes + size > ChannelMaxTopicBytes)
                break;
            bytes += size;
            list.push_back(std::move(value));
        }
        auto json = EnvelopeJson(envelope, "query.result");
        json["topic"] = StateTopicName(topic);
        json["entries"] = std::move(list);
        auto encoded = json.dump();
        if (encoded.size() > MaxResponseBytes)
            return ChannelError::TooLarge;
        _requests.at(envelope.requestId).terminal = true;
        body = std::move(encoded);
        return ChannelError::None;
    }
    catch (std::exception const&)
    {
        return ChannelError::Invalid;
    }
}

ChannelError ChannelPolicy::FinishPastEvent(ChannelEnvelope const& envelope, WorldScope const& current,
                                            PlayerbotBridge::PastEvent const& event, Clock now, std::string& body)
{
    body.clear();
    if (!Current(envelope, current, now) || _requests.at(envelope.requestId).work != ChannelWork::Query)
        return ChannelError::Stale;
    try
    {
        auto const text = TopicText(event.text, ChannelMaxTopicText);
        if (!event.eventId || !Word(event.kind) || text.empty())
            return FinishFailure(envelope, ChannelFailure::Unavailable, current, now, body);
        auto json = EnvelopeJson(envelope, "query.result");
        json["event"] = {{"eventId", event.eventId},
                         {"kind", event.kind},
                         {"text", text},
                         {"daysAgo", event.daysAgo},
                         {"participants", Json::array()}};
        std::size_t bytes = json.dump().size();
        Json people = Json::array();
        std::set<uint64_t> guids;
        std::set<std::string> names;
        for (auto const& who : event.participants)
        {
            if (people.size() >= ChannelMaxStoreRows)  // One colour.set row each.
                break;
            Json value;
            bool const usable = PastPerson(who, value);
            // The asking bot comes first; without it the event is not this bot's to tell.
            if (people.empty() && (!usable || who.guid != current.botGuid))
                break;
            if (!usable || guids.contains(who.guid) || names.contains(value.at("name").get<std::string>()))
                continue;
            bytes += value.dump().size() + (people.empty() ? 0 : 1);
            if (bytes > MaxResponseBytes)
                break;
            guids.insert(who.guid);
            names.insert(value.at("name").get<std::string>());
            people.push_back(std::move(value));
        }
        if (people.empty())
            return FinishFailure(envelope, ChannelFailure::Unavailable, current, now, body);
        json["event"]["participants"] = std::move(people);
        auto encoded = json.dump();
        _requests.at(envelope.requestId).terminal = true;
        body = std::move(encoded);
        return ChannelError::None;
    }
    catch (std::exception const&)
    {
        return ChannelError::Invalid;
    }
}

ChannelError ChannelPolicy::FinishCatalogue(ChannelEnvelope const& envelope, WorldScope const& current, Clock now,
                                            std::string& body)
{
    body.clear();
    if (!Current(envelope, current, now) || _requests.at(envelope.requestId).work != ChannelWork::Query)
        return ChannelError::Stale;
    auto const& catalogue = Installed().catalogue;
    if (!catalogue.is_object())
        return ChannelError::Invalid;  // No index installed: the world answers unavailable before this.
    try
    {
        auto json = EnvelopeJson(envelope, "query.result");
        json["catalogue"] = catalogue;
        auto encoded = json.dump();
        if (encoded.size() > MaxCatalogueResponseBytes)
            return ChannelError::TooLarge;
        _requests.at(envelope.requestId).terminal = true;
        body = std::move(encoded);
        return ChannelError::None;
    }
    catch (std::exception const&)
    {
        return ChannelError::Invalid;
    }
}

ChannelError ChannelPolicy::FinishFailure(ChannelEnvelope const& envelope, ChannelFailure failure,
                                          WorldScope const& current, Clock now, std::string& body)
{
    body.clear();
    if (!Current(envelope, current, now))
        return ChannelError::Stale;
    char const* code = nullptr;
    switch (failure)
    {
        case ChannelFailure::Unavailable:
            code = "unavailable";
            break;
        case ChannelFailure::Timeout:
            code = "timeout";
            break;
        case ChannelFailure::InvalidInput:
            code = "invalid_input";
            break;
        case ChannelFailure::Cancelled:
            code = "cancelled";
            break;
    }
    if (!code)
        return ChannelError::Invalid;
    auto json = EnvelopeJson(envelope, "failure");
    json["code"] = code;
    body = json.dump();
    if (_requests.at(envelope.requestId).work == ChannelWork::Generation)
        Drop(envelope.requestId);  // LC.35: the route's terminal; its ids go with it.
    else
        _requests.at(envelope.requestId).terminal = true;
    return ChannelError::None;
}

ChannelError ChannelPolicy::FinishCommand(ChannelEnvelope const& envelope, std::string const& commandId,
                                          ChannelOutcome outcome, WorldScope const& current, Clock now,
                                          std::string& body, CommandRefusal refusal,
                                          std::span<PlayerbotBridge::Order const> steps,
                                          std::span<ChannelStepResult const> ran)
{
    body.clear();
    if (!Current(envelope, current, now, false))
        return ChannelError::Stale;
    auto found = _commands.find(commandId);
    if (found == _commands.end() || found->second.requestId != envelope.requestId)
        return ChannelError::Unknown;
    if (found->second.terminal)
        return ChannelError::Duplicate;
    if (outcome != ChannelOutcome::Applied && outcome != ChannelOutcome::Rejected && outcome != ChannelOutcome::Failed)
        return ChannelError::Invalid;
    // LC3: the steps that ran come first, each but the last applied; the order applied exactly when all of them did.
    auto const applied = [](ChannelStepResult const& step) { return step.outcome == ChannelOutcome::Applied; };
    if (!steps.empty() &&
        (ran.size() > steps.size() || !std::all_of(ran.begin(), ran.end() - (ran.empty() ? 0 : 1), applied) ||
         (outcome == ChannelOutcome::Applied) !=
             (ran.size() == steps.size() && std::all_of(ran.begin(), ran.end(), applied))))
        return ChannelError::Invalid;
    auto const word = [](ChannelOutcome value)
    {
        return value == ChannelOutcome::Applied ? "applied" : value == ChannelOutcome::Rejected ? "rejected" : "failed";
    };
    // A step's reason as the executor worded it; one it left unworded reads as cannot_now or failed.
    auto const reason = [](Json& json, ChannelStepResult const& step)
    {
        auto const words = DescribeRefusal(step.outcome == ChannelOutcome::Failed ? CommandRefusal::Failed
                                                                                  : CommandRefusal::CannotNow);
        json["reason"] = step.reason.empty() ? std::string(words.code) : step.reason;
        json["reasonText"] = step.reason.empty() ? std::string(words.text) : step.reasonText;
    };
    auto json = EnvelopeJson(envelope, "command.result");
    json["commandId"] = commandId;
    json["outcome"] = word(outcome);
    if (outcome != ChannelOutcome::Applied && !steps.empty() && !ran.empty() && !applied(ran.back()))
        reason(json, ran.back());  // The step that ended the order gives it its reason.
    else if (outcome != ChannelOutcome::Applied)
    {
        if (refusal == CommandRefusal::None)
            refusal = outcome == ChannelOutcome::Failed ? CommandRefusal::Failed : CommandRefusal::CannotNow;
        auto const words = DescribeRefusal(refusal);
        json["reason"] = words.code;
        json["reasonText"] = words.text;
    }
    if (!steps.empty())
    {
        Json list = Json::array();
        auto const& rows = Installed().index.rows;  // LC16c: the act's row.
        for (std::size_t index = 0; index < steps.size(); ++index)
        {
            auto const code = static_cast<uint8_t>(steps[index].Operation);
            auto const row = std::find_if(rows.begin(), rows.end(), [code](AbilityRow const& entry)
                                          { return !entry.topic && entry.code == code; });
            Json step = {{"act", row == rows.end() ? std::string() : row->name}};
            if (index >= ran.size())
                step["outcome"] = "skipped";  // After the ending step, or the order was refused before any ran.
            else
            {
                step["outcome"] = word(ran[index].outcome);
                if (!applied(ran[index]))
                    reason(step, ran[index]);
            }
            list.push_back(std::move(step));
        }
        json["steps"] = std::move(list);
    }
    try
    {
        body = json.dump();
    }
    catch (std::exception const&)
    {
        return ChannelError::Invalid;  // Executor words that are not UTF-8: the command stays unanswered.
    }
    found->second.terminal = true;
    return ChannelError::None;
}

ChannelError ChannelPolicy::FinishWatch(ChannelEnvelope const& envelope, std::string const& commandId,
                                        WatchOutcome outcome, WorldScope const& current, Clock now, std::string& body,
                                        CommandRefusal refusal)
{
    body.clear();
    if (!Current(envelope, current, now, false))
        return ChannelError::Stale;
    auto found = _commands.find(commandId);
    if (found == _commands.end() || found->second.requestId != envelope.requestId)
        return ChannelError::Unknown;
    if (found->second.terminal)
        return ChannelError::Duplicate;
    if ((outcome == WatchOutcome::Rejected) != (refusal != CommandRefusal::None))
        return ChannelError::Invalid;
    auto json = EnvelopeJson(envelope, "watch.result");
    json["commandId"] = commandId;
    json["outcome"] = outcome == WatchOutcome::Armed     ? "armed"
                      : outcome == WatchOutcome::Cleared ? "cleared"
                                                         : "rejected";
    if (outcome == WatchOutcome::Rejected)
    {
        auto const words = DescribeRefusal(refusal);
        json["reason"] = words.code;
        json["reasonText"] = words.text;
    }
    body = json.dump();
    found->second.terminal = true;
    return ChannelError::None;
}

namespace
{
char const* StoreWord(PastRules::Refusal refusal)
{
    switch (refusal)
    {
        case PastRules::Refusal::None:
            return "";
        case PastRules::Refusal::Missing:
            return "missing";
        case PastRules::Refusal::Minor:
            return "minor";
        default:
            return "bound";
    }
}
}  // namespace

std::vector<std::string> ApplyStore(ChannelStore const& store, StoreWorld& world)
{
    bool const colour = store.op == StoreOp::ColourSet;
    bool const set = store.op == StoreOp::BackgroundSet;
    std::size_t const limit = colour ? PastRules::MAX_COLOUR_BYTES : PastRules::MAX_STATEMENT_BYTES;
    // A shared id is the route bot's when one of its own rows carries it (set) or holds it at its ordinal (revise).
    auto const sharedOf = [&](StoreRow const& row)
    { return set ? row.sharedId : world.SharedId(row.botGuid, row.ordinal); };
    std::set<uint32_t> shared;
    for (auto const& row : store.rows)
        if (!colour && row.botGuid == store.botGuid)
            if (uint32_t const id = sharedOf(row))
                shared.insert(id);
    bool const tookPart = colour && world.InEvent(store.botGuid, store.eventId);
    std::vector<std::string> reasons;
    reasons.reserve(store.rows.size());
    bool admitted = true;
    for (auto const& row : store.rows)
    {
        bool const own = row.botGuid == store.botGuid;
        bool const allowed = colour ? tookPart && (own || world.InEvent(row.botGuid, store.eventId))
                                    : own || shared.contains(sharedOf(row));
        bool const bounded = (colour || (row.ordinal >= 1 && row.ordinal <= PastRules::MAX_STATEMENTS)) &&
                             PastRules::TextRefusal(row.text, limit) == PastRules::Refusal::None;
        reasons.emplace_back(!world.Known(row.botGuid) ? "unknown_bot"
                             : !bounded                ? "bound"
                             : !allowed                ? "not_participant"
                                                       : StoreWord(world.Check(store.op, store.eventId, row)));
        admitted = admitted && reasons.back().empty();
    }
    // One write: a refused row stores none of it.
    for (std::size_t i = 0; i < store.rows.size(); ++i)
    {
        if (!admitted)
        {
            if (reasons[i].empty())
                reasons[i] = "skipped";
            continue;
        }
        reasons[i] = StoreWord(world.Apply(store.op, store.eventId, store.rows[i]));
    }
    return reasons;
}

ChannelError ChannelPolicy::FinishStore(ChannelEnvelope const& envelope, ChannelStore const& store,
                                        std::vector<std::string> const& reasons, WorldScope const& current, Clock now,
                                        std::string& body)
{
    body.clear();
    if (!Current(envelope, current, now, false))
        return ChannelError::Stale;
    auto found = _commands.find(store.storeId);
    if (found == _commands.end() || found->second.requestId != envelope.requestId)
        return ChannelError::Unknown;
    if (found->second.terminal)
        return ChannelError::Duplicate;
    if (reasons.size() != store.rows.size())
        return ChannelError::Invalid;
    auto json = EnvelopeJson(envelope, "store.result");
    json["storeId"] = store.storeId;
    Json rows = Json::array();
    std::string reason;
    for (std::size_t i = 0; i < reasons.size(); ++i)
    {
        Json value = {{"botGuid", std::to_string(store.rows[i].botGuid)}};
        if (reasons[i].empty() || reasons[i] == "skipped")
            value["outcome"] = reasons[i].empty() ? "applied" : "skipped";
        else
        {
            value["outcome"] = "refused";
            value["reason"] = reasons[i];
            if (reason.empty())
                reason = reasons[i];
        }
        rows.push_back(std::move(value));
    }
    json["outcome"] = reason.empty() ? "applied" : "refused";
    if (!reason.empty())
        json["reason"] = reason;
    json["rows"] = std::move(rows);
    body = json.dump();
    found->second.terminal = true;
    return ChannelError::None;
}
}  // namespace OllamaBridge
