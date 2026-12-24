#include "mod-ollama-chat_bridge.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include "PastRules.h"
#include "mod-ollama-chat_bridge_json.h"

namespace OllamaBridge
{
namespace
{
constexpr std::size_t MaxNameBytes = 128;
constexpr std::size_t MaxRouteTraits = 2;

bool ValidContext(Context const& input)
{
    if (!input.speakerGuid || input.channel.empty() || input.channel.size() > 128 ||
        input.text.empty() == input.cause.empty() || input.text.size() > MaxTextBytes ||
        input.cause.size() > MaxTextBytes || (!input.cause.empty() && !input.wakeCondition.empty()) ||
        input.speakerBot.size() > 128 ||
        (!input.speakerBot.empty() && (!input.cause.empty() || !input.wakeCondition.empty() || !input.speechOnly)) ||
        (!input.routeReason.empty() && (!OllamaRouter::IsReason(input.routeReason) || !input.wakeCondition.empty())) ||
        input.memory.size() > 8192 || input.groupScope.size() > 128 || input.observations.size() > 32 ||
        input.party.size() > 40)
        return false;

    for (auto const& observation : input.observations)
        if (observation.size() > 1024)
            return false;

    std::set<uint64_t> participants;
    for (auto const& participant : input.party)
        if (!participant.guid || !participants.insert(participant.guid).second || participant.name.size() > 128 ||
            participant.healthPercent < -1 || participant.healthPercent > 100 ||
            (!participant.role.empty() && participant.role != "tank" && participant.role != "healer" &&
             participant.role != "damage"))
            return false;

    return true;
}

bool ValidRequest(Settings const& settings, Request const& request, Clock now)
{
    return ValidSettings(settings) && ValidIdentifier(request.epoch) && ValidIdentifier(request.requestId) &&
           request.controllerGuid && request.botGuid && ValidContext(request.input) &&
           RemainingMs(request.deadline, now) > 0;
}

bool ValidRoute(Settings const& settings, RouteRequest const& request, Clock now)
{
    OllamaRouter::Ask const& ask = request.ask;
    return ValidSettings(settings) && ValidIdentifier(request.epoch) && ValidIdentifier(request.requestId) &&
           RemainingMs(request.deadline, now) > 0 && ask.controllerGuid && ask.speakerGuid &&
           ask.where != OllamaRouter::Where::Whisper && UsableText(ask.speakerName, MaxNameBytes) &&
           UsableText(ask.text, MaxTextBytes) && !ask.listeners.empty() &&
           ask.listeners.size() <= OllamaRouter::MaxListeners &&
           std::all_of(ask.listeners.begin(), ask.listeners.end(),
                       [](OllamaRouter::Listener const& listener)
                       {
                           return listener.guid && UsableText(listener.name, MaxNameBytes) &&
                                  UsableText(listener.people, MaxFactBytes) &&
                                  UsableText(listener.calling, MaxFactBytes);
                       });
}

// The eight fields every answer has, those of the request's identity as the request sent them.
bool Answers(nlohmann::json const& parsed, Settings const& settings, std::string const& epoch,
             std::string const& requestId, Deadline deadline)
{
    return parsed.is_object() && parsed.size() == 8u && parsed.contains("version") &&
           parsed["version"].is_number_integer() && parsed["version"] == 1 &&
           MatchesString(parsed, "instance", settings.instance) &&
           MatchesString(parsed, "provider", settings.provider) && MatchesString(parsed, "epoch", epoch) &&
           MatchesString(parsed, "requestId", requestId) && parsed.contains("deadlineUnixMs") &&
           parsed["deadlineUnixMs"].is_number_integer() && parsed["deadlineUnixMs"] == deadline.unixMs;
}

bool TerminalFailure(nlohmann::json const& parsed)
{
    return MatchesString(parsed, "code", "unavailable") || MatchesString(parsed, "code", "timeout") ||
           MatchesString(parsed, "code", "invalid_input") || MatchesString(parsed, "code", "cancelled");
}

// A text under its key, left out when WireText gives none.
void PutText(nlohmann::json& json, char const* key, std::string const& value, std::size_t maxBytes)
{
    if (auto text = WireText(value, maxBytes))
        json[key] = std::move(*text);
}

// One fact on the wire: the text rule at MaxFactBytes.
void PutFact(nlohmann::json& context, char const* key, std::string const& value)
{
    PutText(context, key, value, MaxFactBytes);
}

// LC10: a list of texts in the given order, an entry without a text dropped, at most cap entries; left out when empty.
void PutTextList(nlohmann::json& json, char const* key, std::vector<std::string> const& values, std::size_t cap,
                 std::size_t maxBytes)
{
    nlohmann::json list = nlohmann::json::array();
    for (std::string const& value : values)
    {
        if (list.size() == cap)
            break;
        if (auto text = WireText(value, maxBytes))
            list.push_back(std::move(*text));
    }
    if (!list.empty())
        json[key] = std::move(list);
}

// LC15c: `traits.words` and, beside them, `traits.areas`: one area per word, a word dropped (no text) takes its area
// with it so the two stay as long as each other; no areas key unless the game gave one area per word.
void PutTraitWords(nlohmann::json& json, BotTraits const& traits)
{
    bool const withAreas = traits.areas.size() == traits.words.size();
    nlohmann::json words = nlohmann::json::array();
    nlohmann::json areas = nlohmann::json::array();
    for (std::size_t i = 0; i < traits.words.size() && words.size() < MaxTraitWords; ++i)
    {
        auto word = WireText(traits.words[i], MaxTraitBytes);
        if (!word)
            continue;
        words.push_back(std::move(*word));
        if (withAreas)
            if (auto area = WireText(traits.areas[i], MaxTraitBytes))
                areas.push_back(std::move(*area));
    }
    if (words.empty())
        return;
    bool const allAreas = withAreas && areas.size() == words.size();
    json["words"] = std::move(words);
    if (allAreas)
        json["areas"] = std::move(areas);
}

// LC10: a list of {first: fact, second: word} pairs, the same rule; a pair missing either text is dropped.
void PutPairList(nlohmann::json& json, char const* key, std::vector<std::pair<std::string, std::string>> const& values,
                 std::size_t cap, char const* firstKey, char const* secondKey)
{
    nlohmann::json list = nlohmann::json::array();
    for (auto const& [first, second] : values)
    {
        if (list.size() == cap)
            break;
        auto name = WireText(first, MaxFactBytes);
        auto word = WireText(second, MaxFactWordBytes);
        if (name && word)
            list.push_back({{firstKey, std::move(*name)}, {secondKey, std::move(*word)}});
    }
    if (!list.empty())
        json[key] = std::move(list);
}

constexpr std::size_t MaxFactCrafts = 8;
constexpr std::size_t MaxFactMakes = 8;
constexpr std::size_t MaxFactMakeItems = 4;
constexpr std::size_t MaxFactServants = 8;
constexpr std::size_t MaxFactStanding = 6;
constexpr std::size_t MaxFactCircleOthers = 2;
constexpr std::size_t MaxFactVisits = 24;

// LC18e `facts.visits`: where the bot has been, newest first: {name, kind, land, ago}; an entry missing its name or
// kind is dropped, land is absent when the game gave none, ago is in seconds.
void PutVisitList(nlohmann::json& json, std::vector<PlayerbotBridge::BotVisit> const& visits)
{
    nlohmann::json list = nlohmann::json::array();
    for (PlayerbotBridge::BotVisit const& visit : visits)
    {
        if (list.size() == MaxFactVisits)
            break;
        auto name = WireText(visit.name, MaxFactBytes);
        auto kind = WireText(visit.kind, MaxFactWordBytes);
        if (!name || !kind)
            continue;
        nlohmann::json entry = {{"name", std::move(*name)}, {"kind", std::move(*kind)}, {"ago", visit.ago}};
        if (auto land = WireText(visit.land, MaxFactBytes))
            entry["land"] = std::move(*land);
        list.push_back(std::move(entry));
    }
    if (!list.empty())
        json["visits"] = std::move(list);
}

// LC18f `facts.makes`: what the bot's recipes make that is useful, by craft: {craft, items} with at most
// MaxFactMakeItems item names; a craft without a name or without a surviving item is dropped.
void PutMakesList(nlohmann::json& json, std::vector<PlayerbotBridge::BotMake> const& makes)
{
    nlohmann::json list = nlohmann::json::array();
    for (PlayerbotBridge::BotMake const& make : makes)
    {
        if (list.size() == MaxFactMakes)
            break;
        auto craft = WireText(make.craft, MaxFactBytes);
        nlohmann::json items = nlohmann::json::array();
        for (std::string const& item : make.items)
        {
            if (items.size() == MaxFactMakeItems)
                break;
            if (auto text = WireText(item, MaxFactBytes))
                items.push_back(std::move(*text));
        }
        if (craft && !items.empty())
            list.push_back({{"craft", std::move(*craft)}, {"items", std::move(items)}});
    }
    if (!list.empty())
        json["makes"] = std::move(list);
}

// LC20f `facts.circle` (the bridge's contract, LC21b): {id, kind, shared, members}. A member without all its texts is
// left out; the circle stays, its members possibly empty.
void PutCircle(nlohmann::json& json, std::optional<PlayerbotBridge::BotCircle> const& circle)
{
    if (!circle || !circle->id)
        return;
    auto kind = WireText(circle->kind, MaxFactWordBytes);
    if (!kind)
        return;
    nlohmann::json members = nlohmann::json::array();
    for (PlayerbotBridge::BotCircleMember const& member : circle->members)
    {
        if (members.size() == MaxFactCircleOthers)
            break;
        auto name = WireText(member.name, MaxFactBytes);
        auto race = WireText(member.race, MaxFactBytes);
        auto className = WireText(member.className, MaxFactBytes);
        if (!member.guid || !name || !race || !className || (member.gender != "male" && member.gender != "female"))
            continue;
        members.push_back({{"guid", std::to_string(member.guid)},
                           {"name", std::move(*name)},
                           {"race", std::move(*race)},
                           {"class", std::move(*className)},
                           {"gender", member.gender}});
    }
    json["circle"] = {{"id", circle->id},
                      {"kind", std::move(*kind)},
                      {"shared", std::min<std::size_t>(circle->shared, PastRules::MAX_SHARED_TOLD)},
                      {"members", std::move(members)}};
}

// LC10 `input.facts`: who the bot is (the fact rule), how it fights, its crafts, standing and kin. False when who
// or the phrase does not survive the bounds; the module then leaves the whole object out.
bool FactsJson(BotWho const& bot, PlayerbotBridge::BotFacts const& facts, nlohmann::json& json)
{
    nlohmann::json who = nlohmann::json::object();
    PutFact(who, "name", bot.name);
    PutFact(who, "race", bot.race);
    PutFact(who, "class", bot.className);
    if (bot.gender == "male" || bot.gender == "female")
        who["gender"] = bot.gender;
    if (bot.level)
        who["level"] = std::min<uint32_t>(bot.level, 255);
    if (bot.team <= 1)
        who["side"] = bot.team ? "Horde" : "Alliance";
    auto phrase = WireText(facts.phrase, MaxPhraseBytes);
    if (who.size() != 6 || !phrase)
        return false;
    json = {{"who", std::move(who)}, {"phrase", std::move(*phrase)}};
    PutPairList(json, "crafts", facts.crafts, MaxFactCrafts, "name", "rank");
    PutMakesList(json, facts.makes);
    PutTextList(json, "servants", facts.servants, MaxFactServants, MaxFactBytes);
    PutPairList(json, "standing", facts.standing, MaxFactStanding, "faction", "word");
    PutFact(json, "guild", facts.guild);
    PutCircle(json, facts.circle);
    PutTextList(json, "before", facts.before, PastRules::MAX_STATEMENTS, PastRules::MAX_STATEMENT_BYTES);
    PutVisitList(json, facts.visits);
    if (bot.unstored)
        json["unstored"] = true;

    return true;
}

// LCB4: whether an open row's key may go to the wire: [a-z][a-z_]{0,23} and not a key the envelope writes itself.
bool OpenKey(std::string const& key, std::span<std::string_view const> shaped)
{
    return !key.empty() && key.size() <= 24 && key.front() >= 'a' && key.front() <= 'z' &&
           std::all_of(key.begin(), key.end(), [](char c) { return (c >= 'a' && c <= 'z') || c == '_'; }) &&
           std::find(shaped.begin(), shaped.end(), key) == shaped.end();
}

// LCB4: playerbots' open rows of one object, in their order, under the open-key rule (bridge.h); a bad row, a key
// already written and every row past MaxOpenKeys are dropped alone.
void PutOpenKeys(nlohmann::json& json, std::vector<PlayerbotBridge::StateKey> const& rows,
                 std::span<std::string_view const> shaped)
{
    std::size_t kept = 0;
    for (PlayerbotBridge::StateKey const& row : rows)
    {
        if (kept == MaxOpenKeys)
            break;
        if (!OpenKey(row.key, shaped) || json.contains(row.key))
            continue;
        if (bool const* flag = std::get_if<bool>(&row.value))
            json[row.key] = *flag;
        else if (int64_t const* number = std::get_if<int64_t>(&row.value))
            json[row.key] = std::clamp(*number, -MaxOpenNumber, MaxOpenNumber);
        else if (auto text = WireText(std::get<std::string>(row.value), MaxFactBytes))
            json[row.key] = std::move(*text);
        else
            continue;
        ++kept;
    }
}

constexpr std::string_view AroundKeys[] = {"name", "kind", "detail", "count"};
// "plans" names the lasting settings in force, read from the bot (LCB7b; the module keeps no plans, LC.36).
constexpr std::string_view StateKeys[] = {"health",  "power",   "level",    "alive", "combat",   "activity", "where",
                                          "partner", "mounted", "swimming", "group", "movement", "plans",    "bags",
                                          "money",   "around",  "servant",  "mount", "deeds"};

// LC10 `input.state.around`: nearest first, one entry per name (after the bounds), a known kind, count 1-255; LCB4:
// each entry's open rows beside its keys.
nlohmann::json AroundJson(std::vector<PlayerbotBridge::AroundEntry> const& entries)
{
    nlohmann::json around = nlohmann::json::array();
    for (PlayerbotBridge::AroundEntry const& entry : entries)
    {
        if (around.size() == MaxStateAround)
            break;
        auto name = WireText(entry.Name, MaxFactBytes);
        if (!name || entry.Kind > PlayerbotBridge::AroundKind::Object ||
            std::any_of(around.begin(), around.end(),
                        [&name](nlohmann::json const& listed) { return listed.at("name") == *name; }))
            continue;
        nlohmann::json item = {{"name", std::move(*name)}, {"kind", PlayerbotBridge::AroundKindWord(entry.Kind)}};
        PutFact(item, "detail", entry.Detail);
        item["count"] = std::clamp<uint32_t>(entry.Count, 1, 255);
        PutOpenKeys(item, entry.open, AroundKeys);
        around.push_back(std::move(item));
    }
    return around;
}

uint32_t StatePercent(float value)
{
    if (!(value > 0.0f))
        return 0;
    return value >= 100.0f ? 100 : static_cast<uint32_t>(value + 0.5f);
}

// Whole yards; a value that is not finite or beyond any map reads as 0.
int64_t StateYards(float value)
{
    return std::isfinite(value) && std::fabs(value) <= 100000.0f ? std::llround(value) : 0;
}

char const* StatePower(uint8_t type)
{
    switch (type)
    {
        case 0:
            return "mana";
        case 1:
            return "rage";
        case 2:
            return "focus";
        case 3:
            return "energy";
        case 6:
            return "runic";
        default:
            return nullptr;
    }
}

// The most absorbing thing the bot is doing.
char const* StateActivity(PlayerbotBridge::BotStateFacts const& state)
{
    if (!state.alive)
        return "idle";
    if (state.flying)
        return "flying";
    if (state.inCombat)
        return "fighting";
    if (state.casting)
        return "casting";
    if (state.looting)
        return "looting";
    if (state.resting)
        return "resting";
    if ((state.travelling || state.working) && !state.questTitle.empty())
        return "questing";
    if (state.travelling)
        return "travelling";
    return "idle";
}

char const* StateMovement(PlayerbotBridge::BotStateFacts const& state)
{
    return state.stay      ? "stay"
           : state.follow  ? "follow"
           : state.guard   ? "guard"
           : state.grind   ? "grind"
           : state.passive ? "passive"
                           : "none";
}

// DS.14/J5f `input.state`: what the bot itself knows about its condition, place and doings; LCB4: playerbots' open
// rows last.
nlohmann::json StateJson(PlayerbotBridge::BotStateFacts const& state)
{
    nlohmann::json json = nlohmann::json::object();
    json["health"] = StatePercent(state.healthPct);
    if (char const* kind = StatePower(state.powerType); kind && state.powerMax)
        json["power"] = {{"kind", kind},
                         {"pct", StatePercent(100.0f * std::min(state.powerCurrent, state.powerMax) / state.powerMax)}};
    if (state.level)
        json["level"] = std::min<uint32_t>(state.level, 255);
    json["alive"] = state.alive ? "alive" : state.ghost ? "ghost" : "dead";
    // Only the bot's own victim, and only while the bot can see it.
    if (state.alive && state.inCombat && state.victim && state.victimVisible)
    {
        nlohmann::json target = nlohmann::json::object();
        PutFact(target, "name", state.victimName);
        PutFact(target, "type", state.victimType);
        if (state.victimLevel)
            target["level"] = std::min<uint32_t>(state.victimLevel, 255);
        target["health"] = StatePercent(state.victimHealthPct);
        json["combat"] = {{"target", std::move(target)}};
    }
    char const* activity = StateActivity(state);
    nlohmann::json doing = {{"kind", activity}};
    if (std::string_view(activity) == "questing")
        PutFact(doing, "detail", state.questTitle);
    json["activity"] = std::move(doing);
    nlohmann::json where = nlohmann::json::object();
    PutFact(where, "zone", state.zone);
    if (state.area != state.zone)
        PutFact(where, "area", state.area);
    where["mapId"] = state.mapId;
    where["x"] = StateYards(state.x);
    where["y"] = StateYards(state.y);
    where["z"] = StateYards(state.z);
    json["where"] = std::move(where);
    // The partner only while in the bot's group or in its sight; distance and position only on the same map.
    if (state.partnerOnline && (state.partnerInGroup || state.partnerVisible))
    {
        nlohmann::json partner = nlohmann::json::object();
        PutFact(partner, "zone", state.partnerZone);
        if (state.partnerSameMap)
        {
            partner["yards"] = std::max<int64_t>(StateYards(state.partnerYards), 0);
            partner["x"] = StateYards(state.partnerX);
            partner["y"] = StateYards(state.partnerY);
            partner["z"] = StateYards(state.partnerZ);
        }
        json["partner"] = std::move(partner);
    }
    if (state.mounted)
        json["mounted"] = true;
    if (state.swimming)
        json["swimming"] = true;
    if (state.groupSize)
    {
        nlohmann::json group = {{"size", std::min<uint32_t>(state.groupSize, 40)}, {"leads", state.leads}};
        if (state.follow)
            PutFact(group, "follows", state.masterName);
        json["group"] = std::move(group);
    }
    json["movement"] = StateMovement(state);
    // LC.36: a bot can revert only what it sees, so each lasting setting in force is named while it holds, in the
    // hub's plan order (envelope.mjs PLAN_KINDS); follow and stay are the movement above.
    nlohmann::json plans = nlohmann::json::array();
    if (state.formation)
        plans.push_back("formation");
    if (state.focusHeal)
        plans.push_back("focus_healing");
    if (!plans.empty())
        json["plans"] = std::move(plans);
    json["bags"] = std::min<uint32_t>(state.freeBagSlots, 255);
    json["money"] = state.money;
    if (nlohmann::json around = AroundJson(state.around); !around.empty())
        json["around"] = std::move(around);
    PutFact(json, "servant", state.servantName);
    PutFact(json, "mount", state.mountName);
    // Whole record sentences (LC7's cap), never the 64-byte fact rule.
    PutTextList(json, "deeds", state.deeds, MaxStateDeeds, MaxStateDeedBytes);
    PutOpenKeys(json, state.open, StateKeys);
    return json;
}
}  // namespace

bool Identity::operator==(Identity const& other) const
{
    return instance == other.instance && provider == other.provider && endpoint == other.endpoint &&
           epoch == other.epoch;
}

bool ValidEndpoint(std::string const& value)
{
    std::string const prefix = "http://127.0.0.1";
    if (value == prefix)
        return true;
    if (value.size() <= prefix.size() + 1 || value.size() > prefix.size() + 6 ||
        value.compare(0, prefix.size(), prefix) != 0 || value[prefix.size()] != ':')
        return false;

    uint32_t port = 0;
    for (std::size_t i = prefix.size() + 1; i < value.size(); ++i)
    {
        unsigned char const c = value[i];
        if (c < '0' || c > '9')
            return false;
        port = port * 10 + c - '0';
    }
    return port > 0 && port <= 65535;
}

bool BridgeUsable(bool enabled, Settings const& settings) { return enabled && ValidSettings(settings); }

bool ValidSettings(Settings const& settings)
{
    // Provision at least 128 random bits as printable base64url/hex. Size cannot prove entropy.
    return ValidIdentifier(settings.instance) && ValidIdentifier(settings.provider) &&
           ValidEndpoint(settings.endpoint) && settings.token.size() >= 22 && settings.token.size() <= 512 &&
           std::all_of(settings.token.begin(), settings.token.end(),
                       [](unsigned char c)
                       {
                           return AsciiLetterOrDigit(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '+' ||
                                  c == '/' || c == '=';
                       });
}

Clock Now()
{
    return {std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                .count(),
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count()};
}

Deadline CaptureDeadline(Clock now, int64_t lifetimeMs)
{
    if (now.unixMs < 0 || now.steadyMs < 0 || lifetimeMs <= 0 || lifetimeMs > MaxLifetimeMs ||
        now.unixMs > std::numeric_limits<int64_t>::max() - lifetimeMs ||
        now.steadyMs > std::numeric_limits<int64_t>::max() - lifetimeMs)
        return {};
    return {now.unixMs + lifetimeMs, now.steadyMs + lifetimeMs};
}

bool Expired(Deadline deadline, Clock now) { return RemainingMs(deadline, now) == 0; }

int64_t RemainingMs(Deadline deadline, Clock now)
{
    if (now.unixMs < 0 || now.steadyMs < 0 || deadline.unixMs <= now.unixMs || deadline.steadyMs <= now.steadyMs)
        return 0;
    int64_t const remaining = std::min(deadline.unixMs - now.unixMs, deadline.steadyMs - now.steadyMs);
    // UTC rollback cannot extend lifetime; the monotonic clock is always a second cap.
    if (remaining > MaxLifetimeMs)
        return 0;
    return remaining;
}

Identity MakeIdentity(Settings const& settings, Request const& request)
{
    return {settings.instance, settings.provider, settings.endpoint, request.epoch};
}

OllamaHttpHeaders Headers(Settings const& settings)
{
    if (!ValidSettings(settings))
        return {};
    return {{"Authorization", "Bearer " + settings.token}};
}

bool Build(Settings const& settings, Request const& request, Clock now, std::string& body)
{
    body.clear();
    if (!ValidRequest(settings, request, now))
        return false;
    try
    {
        auto const& input = request.input;
        nlohmann::json party = nlohmann::json::array();
        for (auto const& participant : input.party)
        {
            nlohmann::json entry = {{"guid", std::to_string(participant.guid)}, {"name", participant.name}};
            if (!participant.role.empty())
                entry["role"] = participant.role;
            if (participant.healthPercent >= 0)
                entry["healthPercent"] = participant.healthPercent;
            if (participant.visibleTargetGuid)
                entry["visibleTargetGuid"] = std::to_string(participant.visibleTargetGuid);
            party.push_back(std::move(entry));
        }
        auto envelope = Envelope(settings.instance, settings.provider, request.epoch, request.requestId,
                                 request.deadline.unixMs, "generation");
        envelope["controllerGuid"] = std::to_string(request.controllerGuid);
        envelope["botGuid"] = std::to_string(request.botGuid);
        envelope["input"] = {{"channel", input.channel},
                             {"text", input.text},
                             {"observations", input.observations},
                             {"speakerGuid", std::to_string(input.speakerGuid)},
                             {"memory", input.memory},
                             {"groupScope", input.groupScope},
                             {"directAddress", input.directAddress},
                             {"speakerControlsBot", input.speakerControlsBot},
                             {"party", std::move(party)}};
        // LC10: the lasting facts and the trait words, each only when there is something to say.
        if (nlohmann::json facts; input.facts && FactsJson(input.who, *input.facts, facts))
            envelope["input"]["facts"] = std::move(facts);
        nlohmann::json traits = nlohmann::json::object();
        PutTraitWords(traits, input.traits);
        PutTextList(traits, "interests", input.traits.interests, MaxTraitInterests, MaxTraitBytes);
        if (!traits.empty())
            envelope["input"]["traits"] = std::move(traits);
        if (input.state)
            envelope["input"]["state"] = StateJson(*input.state);
        if (!input.wakeCondition.empty())  // J6e-c: a wake turn (never addressed); the watch that opened it.
            envelope["input"]["wake"] = {{"condition", input.wakeCondition}, {"watchId", input.wakeWatchId}};
        // GR21: a cause turn is nobody's line: the cause in place of text, no speakerGuid.
        if (!input.cause.empty())
        {
            envelope["input"].erase("text");
            envelope["input"].erase("speakerGuid");
            envelope["input"]["cause"] = input.cause;
        }
        // LC29c: another bot's line
        if (!input.speakerBot.empty())
        {
            envelope["input"].erase("speakerGuid");
            envelope["input"]["speakerBot"] = {{"guid", std::to_string(input.speakerGuid)}, {"name", input.speakerBot}};
        }
        if (input.speechOnly)
            envelope["input"]["speechOnly"] = true;
        if (!input.routeReason.empty())
            envelope["input"]["routeReason"] = input.routeReason;
        std::string encoded = envelope.dump();
        if (encoded.size() > MaxRequestBytes)
            return false;
        body = std::move(encoded);
        return true;
    }
    catch (std::exception const&)
    {
        return false;
    }
}

Result Parse(Settings const& settings, Request const& request, std::string const& body, Clock now)
{
    Result result;
    result.error = "bridge_invalid_response";
    if (!ValidRequest(settings, request, now))
    {
        result.error = "bridge_expired_or_invalid_request";
        return result;
    }
    if (body.empty() || body.size() > MaxResponseBytes)
        return result;
    try
    {
        auto const parsed = StrictParse(body);
        if (!Answers(parsed, settings, request.epoch, request.requestId, request.deadline))
            return result;

        if (MatchesString(parsed, "type", "failure"))
        {
            if (TerminalFailure(parsed))
                result.error = "bridge_terminal_failure";
            return result;
        }
        // DS.14: exactly one of text or "silent": true (an action-only answer).
        bool const silent = parsed.contains("silent");
        if (!MatchesString(parsed, "type", "generation.result") || silent == parsed.contains("text"))
            return result;
        if (silent ? !parsed["silent"].is_boolean() || !parsed["silent"].get<bool>() : !parsed["text"].is_string())
            return result;
        static std::string const wordless;
        auto const& text = silent ? wordless : parsed["text"].get_ref<std::string const&>();
        if (!silent && !UsableText(text, MaxTextBytes))
            return result;
        result.ok = true;
        result.silent = silent;
        result.text = text;
        result.error.clear();
    }
    catch (std::exception const&)
    {
        // Fixed reason deliberately excludes the parse exception and remote body.
    }
    return result;
}

// LCB6a: no circuit breaker. Each call is bounded by its own deadline; on 127.0.0.1 a dead bridge refuses the
// connection at once, and one failed or malformed reply never holds back another bot's turn.
Result Generate(Settings const& settings, Request const& request, ReadClock const& readClock,
                Transport const& transport)
{
    Result result;
    std::string body;
    Clock now = readClock();
    if (!Build(settings, request, now, body))
    {
        result.error = "bridge_expired_or_invalid_request";
        return result;
    }
    try
    {
        now = readClock();
        int64_t const remaining = RemainingMs(request.deadline, now);
        if (remaining == 0)
            result.error = "bridge_expired_or_invalid_request";
        else
        {
            auto const http = transport(settings, body, remaining);
            if (http.ok() && http.error.empty())
                result = Parse(settings, request, http.body, readClock());
            else
                result.error = "bridge_unavailable";
            result.status = http.status;
        }
    }
    catch (std::exception const&)
    {
        result.error = "bridge_unavailable";
    }
    return result;
}

bool BuildRoute(Settings const& settings, RouteRequest const& request, Clock now, std::string& body)
{
    static constexpr char const* scopes[] = {"", "party", "nearby", "channel"};  // By Where; no route for a whisper.
    static constexpr char const* kinds[] = {"line", "starter", "bot_line"};
    body.clear();
    if (!ValidRoute(settings, request, now))
        return false;
    try
    {
        OllamaRouter::Ask const& ask = request.ask;
        nlohmann::json listeners = nlohmann::json::array();
        for (OllamaRouter::Listener const& listener : ask.listeners)
        {
            nlohmann::json traits = nlohmann::json::array();
            for (std::string const& trait : listener.traits)
                if (traits.size() < MaxRouteTraits && UsableText(trait, MaxFactBytes))
                    traits.push_back(trait);
            listeners.push_back({{"name", listener.name},
                                 {"people", listener.people},
                                 {"calling", listener.calling},
                                 {"traits", std::move(traits)},
                                 {"busy", listener.isBusy},
                                 {"near", listener.isNear}});
        }
        auto envelope = Envelope(settings.instance, settings.provider, request.epoch, request.requestId,
                                 request.deadline.unixMs, "route");
        envelope["controllerGuid"] = std::to_string(ask.controllerGuid);
        envelope["input"] = {{"scope", scopes[static_cast<std::size_t>(ask.where)]},
                             {"event",
                              {{"kind", kinds[static_cast<std::size_t>(ask.kind)]},
                               {"speakerGuid", std::to_string(ask.speakerGuid)},
                               {"speakerName", ask.speakerName},
                               {"text", ask.text}}},
                             {"listeners", std::move(listeners)}};
        std::string encoded = envelope.dump();
        if (encoded.size() > MaxRequestBytes)
            return false;
        body = std::move(encoded);
        return true;
    }
    catch (std::exception const&)
    {
        return false;
    }
}

RouteResult ParseRoute(Settings const& settings, RouteRequest const& request, std::string const& body, Clock now)
{
    RouteResult result;
    result.error = "bridge_invalid_response";
    if (!ValidRoute(settings, request, now))
    {
        result.error = "bridge_expired_or_invalid_request";
        return result;
    }
    if (body.empty() || body.size() > MaxResponseBytes)
        return result;
    try
    {
        auto const parsed = StrictParse(body);
        if (!Answers(parsed, settings, request.epoch, request.requestId, request.deadline))
            return result;
        if (MatchesString(parsed, "type", "failure"))
        {
            if (TerminalFailure(parsed))
                result.error = "bridge_terminal_failure";
            return result;
        }
        if (!MatchesString(parsed, "type", "route.result") || !parsed.contains("react") || !parsed["react"].is_array())
            return result;
        std::vector<std::pair<std::string, std::string>> react;
        for (auto const& entry : parsed["react"])
        {
            if (!Exact(entry, {"name", "reason"}))
                return result;
            react.emplace_back(String(entry["name"]), String(entry["reason"]));
        }
        if (auto picks = OllamaRouter::Apply(react, request.ask.listeners))
        {
            result.ok = true;
            result.picks = std::move(*picks);
            result.error.clear();
        }
    }
    catch (std::exception const&)
    {
        // The fixed reason stands, as in Parse.
    }
    return result;
}

RouteResult Route(Settings const& settings, RouteRequest const& request, ReadClock const& readClock,
                  Transport const& transport)
{
    RouteResult result;
    std::string body;
    Clock const now = readClock();
    if (!BuildRoute(settings, request, now, body))
    {
        result.error = "bridge_expired_or_invalid_request";
        return result;
    }
    result.error = "bridge_unavailable";
    try
    {
        auto const http = transport(settings, body, RemainingMs(request.deadline, now));
        if (http.ok() && http.error.empty())
            return ParseRoute(settings, request, http.body, readClock());
    }
    catch (std::exception const&)
    {
        // The fixed reason stands, as in Generate.
    }
    return result;
}

uint8_t ActivityCode(PlayerbotBridge::BotStateFacts const& state)
{
    constexpr std::string_view kinds[] = {"idle",    "flying",  "fighting", "casting",
                                          "looting", "resting", "questing", "travelling"};
    std::string_view const kind = StateActivity(state);
    for (std::size_t code = 0; code < std::size(kinds); ++code)
        if (kinds[code] == kind)
            return static_cast<uint8_t>(code);
    return 0;
}
}  // namespace OllamaBridge
