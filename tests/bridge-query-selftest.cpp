// Exact production filtered adapter with controlled current world objects, policy and physical mailboxes.
// This proves the helper contract, not the future Player/Group glue or live/native integration.
#include <array>
#include <chrono>
#include <functional>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <stdexcept>

#include "bridge-ability-double.h"
#include "mod-ollama-chat_bridge_query.h"

// The production phase holds the post-map-join token (game headers); the channel only asks whether one is given.
namespace OllamaBridge
{
struct EffectPhase
{
};
}  // namespace OllamaBridge

namespace
{
using namespace OllamaBridge;
using PlayerbotBridge::BotStateTopic;
using Json = nlohmann::json;
unsigned checks = 0;
void Check(bool condition, char const* label)
{
    ++checks;
    if (!condition)
        throw std::runtime_error(label);
}

struct Unit
{
    uint64_t guid = 0;
    uint64_t group = 33;
    std::string name;
    int32_t health = 70;
    bool online = true;
    bool visible = true;
    uint32_t map = 1;
    uint32_t instance = 0;
    uint32_t phase = 1;
    float distance = 10;
    // These deliberately have no corresponding observation adapter fields.
    std::string privateAiRole = "healer";
    uint64_t privateSelectedTarget = 999;
};

struct Source : QueryWorldSource
{
    DispatchGuard guard;
    std::map<uint64_t, Unit> objects;
    std::vector<uint64_t> members{11, 22, 44, 55};
    bool authority = true;
    std::function<void()> afterResolve;
    unsigned resolves = 0;
    bool Observe(WorldTicket const&, DispatchGuard& current)
    {
        current = guard;
        return authority;
    }
    bool GroupMembers(WorldTicket const&, uint64_t group, std::vector<uint64_t>& current) override
    {
        if (group != guard.groupGuid)
            return false;
        current = members;
        return true;
    }
    bool ResolveVisible(WorldTicket const&, uint64_t guid, VisibleUnit& result) override
    {
        ++resolves;
        auto const it = objects.find(guid);
        if (it == objects.end())
            return false;
        auto const& unit = it->second;
        if (!unit.online || !unit.visible || unit.map != guard.mapId || unit.instance != guard.instanceId ||
            !(unit.phase & guard.phaseMask) || unit.distance > 30)
            return false;
        result = {unit.guid, unit.group, unit.name, unit.health};
        if (afterResolve)
            afterResolve();
        return true;
    }
    std::vector<StateEntry> topicEntries;
    bool topicReadable = true;
    unsigned topicReads = 0;
    uint64_t topicBot = 0;
    BotStateTopic topicAsked = BotStateTopic::Inventory;
    std::string topicPlace = "unread";
    bool ReadTopic(WorldTicket const& ticket, BotStateTopic topic, std::string const& place,
                   std::vector<StateEntry>& entries) override
    {
        ++topicReads;
        topicBot = ticket.scope.botGuid;
        topicAsked = topic;
        topicPlace = place;
        entries = topicEntries;
        return topicReadable;
    }
    // LC20c: the bot's one permanent event.
    PlayerbotBridge::PastEvent past;
    uint64_t pastBot = 0;
    bool ReadPast(WorldTicket const& ticket, uint32_t eventId, PlayerbotBridge::PastEvent& event) override
    {
        pastBot = ticket.scope.botGuid;
        event = past;
        return eventId == past.eventId;
    }
    // J6e-c: the bot's watch facts (J5f reader), read only with the post-map-join phase.
    WatchFacts watchFacts{true, true, 2};
    bool watchReadable = true;
    unsigned watchReads = 0;
    uint64_t watchBot = 0;
    uint64_t watchPartner = 0;
    bool ReadWatch(uint64_t botGuid, uint64_t partnerGuid, WatchFacts& facts) override
    {
        ++watchReads;
        watchBot = botGuid;
        watchPartner = partnerGuid;
        facts = watchFacts;
        return watchReadable;
    }
};

struct Fixture
{
    Clock now{100000, 200000};
    Settings settings{"fixture", "codex", "http://127.0.0.1:47800", "synthetic-local-channel-token"};
    WorldPolicy world;
    Source source;
    FilteredQueryAdapter adapter{source};
    WorldChannel channel{world, [this](WorldTicket const& ticket, DispatchGuard& guard)
                         { return source.Observe(ticket, guard); }, [this] { return now; }};
    WorldTicket ticket;
    Fixture()
    {
        world.Configured(true, settings, "epoch-1");
        Check(world.ObserveDrain(true), "select world epoch");
        channel.Configure(true);
        Check(channel.Activate(), "activate real channel");
        auto& guard = source.guard;
        guard.scope = {1, "fixture", "codex", "epoch-1", 11, 22, "ctx", "direct", "p1", "c1", "m1"};
        guard.source = DispatchSource::Whisper;
        guard.speakerGuid = 22;
        guard.groupGuid = 33;
        guard.mapId = 1;
        guard.phaseMask = 1;
        guard.audience = {11, 22};
        guard.humanSpeaker = guard.authority = guard.perceptible = guard.audienceOnline = guard.nonRaid = true;
        Check(world.ObserveScope(guard.scope, now), "capture actual world scope");
        Context input;
        input.speakerGuid = 22;
        input.channel = "direct";
        input.text = "What can we see?";
        ticket = world.Reserve(guard.scope, input, now, 30000);
        Check(ticket.generation != 0 && channel.Register(ticket, guard), "register game generation route");
        for (auto const guid : source.members)
        {
            Unit unit;
            unit.guid = guid;
            unit.name = "unit-" + std::to_string(guid);
            source.objects.emplace(guid, std::move(unit));
        }
        Unit enemy;
        enemy.guid = 77;
        enemy.group = 0;
        enemy.name = "visible-enemy";
        source.objects.emplace(77, enemy);
        source.objects[44].visible = false;
        source.objects.erase(55);  // Offline/missing group member.
    }
    std::vector<Participant> Capture()
    {
        std::vector<Participant> out;
        Check(adapter.Units(ticket, source.guard, out), "capture filtered production query");
        return out;
    }
    std::string GroupQuery(std::string const& id) const
    {
        return Json{{"version", 1},    {"instance", "fixture"},      {"provider", "codex"}, {"epoch", "epoch-1"},
                    {"requestId", id}, {"deadlineUnixMs", 104000},   {"type", "query"},     {"controllerGuid", "22"},
                    {"botGuid", "11"}, {"query", "observable_group"}}
            .dump();
    }
};

void QueryEncoding()
{
    Fixture f;
    auto observed = f.Capture();
    Check(observed.size() == 2 && observed[0].guid == 11 && observed[1].guid == 22,
          "only current visible group members survive");
    f.source.objects[22].health = -1;
    observed = f.Capture();
    Check(observed[0].role.empty() && !observed[0].visibleTargetGuid, "no AI role or selected-target provenance leak");
    ChannelPolicy policy;
    Check(policy.Bind(f.world.Selected()) &&
              policy.OpenGeneration(f.ticket.scope, f.ticket.request.requestId, f.ticket.request.deadline, f.now) ==
                  ChannelError::None,
          "real query serializer policy binding");
    Json wire = {
        {"version", 1},           {"instance", "fixture"},      {"provider", "codex"}, {"epoch", "epoch-1"},
        {"requestId", "query-1"}, {"deadlineUnixMs", 104000},   {"type", "query"},     {"controllerGuid", "22"},
        {"botGuid", "11"},        {"query", "observable_group"}};
    ChannelMessage query;
    Check(policy.Receive(wire.dump(), f.ticket.scope, f.now, query, f.ticket.request.requestId) == ChannelError::None,
          "independent query id against registered scope");
    std::string body;
    Check(policy.FinishQuery(query.envelope, f.ticket.scope, observed, f.now, body) == ChannelError::None,
          "filtered production values use actual query serializer");
    auto result = Json::parse(body);
    Check(result["type"] == "query.result" && result["units"].size() == 2, "typed query result");
    for (auto const& unit : result["units"])
        Check(!unit.contains("role") && !unit.contains("visibleTargetGuid"), "unknown provenance fields omitted");
    Check(result["units"][0]["healthPercent"] == 70 && !result["units"][1].contains("healthPercent"),
          "observed health encoded; unknown health omitted");
    Check(f.world.Pending() == 1, "query does not create game authority");
}

void Currentness()
{
    // LCB6b: the read follows the channel's one check at once on the world thread, so the adapter has no currentness
    // check of its own: a change before the read is what the read sees.
    for (unsigned change = 0; change < 10; ++change)
    {
        Fixture f;
        auto& unit = f.source.objects[22];
        switch (change)
        {
            case 0:
                unit.visible = false;
                break;
            case 1:
                unit.online = false;
                break;
            case 2:
                unit.map = 2;
                break;
            case 3:
                unit.phase = 2;
                break;
            case 4:
                unit.distance = 31;
                break;
            case 5:
                unit.instance = 2;
                break;
            case 6:
                unit.group = 34;
                break;
            case 7:
                unit.health = 10;
                break;
            case 8:
                unit.name = "renamed";
                break;
            case 9:
                f.source.objects.erase(22);
                break;
        }
        auto const units = f.Capture();
        Check(change == 7   ? units.size() == 2 && units[1].healthPercent == 10
              : change == 8 ? units.size() == 2 && units[1].name == "renamed"
                            : units.size() == 1 && units[0].guid == 11,
              "a change before the read is what the read sees");
    }
    // What the adapter no longer checks, the channel's one check before the read does: lost authority, a changed
    // audience or scope revision, an expired packet and a cancelled ticket answer the queued query stale.
    for (unsigned change = 0; change < 5; ++change)
    {
        Fixture f;
        auto const answer = std::make_shared<ChannelAnswer>();
        Check(f.channel.Receive(f.ticket.request.requestId, f.GroupQuery("q-" + std::to_string(change)), answer) ==
                  ChannelError::None,
              "queued query");
        if (change == 0)
            f.source.authority = false;
        if (change == 1)
            f.source.guard.audience = {11};
        if (change == 2)
            f.source.guard.scope.membershipRevision = "m2";
        if (change == 3)
        {
            f.now.steadyMs += 5000;
            f.now.unixMs -= 1;
        }
        if (change == 4)
            f.world.Cancel(f.ticket);
        std::unique_ptr<ChannelPacket> packet;
        Check(f.channel.Update() == 1 && answer->Wait(std::chrono::steady_clock::now(), packet) && packet &&
                  packet->error == ChannelError::Stale && packet->body.empty(),
              "the channel's one check answers a lost conversation stale");
    }
    Fixture cleared;
    auto out = cleared.Capture();
    cleared.source.guard.groupGuid = 0;
    Check(!cleared.adapter.Units(cleared.ticket, cleared.source.guard, out) && out.empty(),
          "a refused read clears prior output");
    Fixture empty;
    for (auto& [guid, unit] : empty.source.objects)
    {
        (void)guid;
        unit.visible = false;
    }
    Check(empty.Capture().empty(), "no visible units yields empty filtered result");
}

void Bounds()
{
    Fixture f;
    std::vector<Participant> query;
    f.source.members.push_back(11);
    Check(!f.adapter.Units(f.ticket, f.source.guard, query), "duplicate group roster rejected");
    f.source.members = {0, 11};
    Check(!f.adapter.Units(f.ticket, f.source.guard, query), "zero roster identity rejected");
    f.source.members = {22};
    Check(!f.adapter.Units(f.ticket, f.source.guard, query), "bot must actually belong to group");
    f.source.members.assign(41, 11);
    auto const before = f.source.resolves;
    Check(!f.adapter.Units(f.ticket, f.source.guard, query) && f.source.resolves == before,
          "oversize roster refused before object resolution");
    f.source.members = {11, 22};
    f.source.objects[22].name.assign(129, 'x');
    Check(!f.adapter.Units(f.ticket, f.source.guard, query), "oversize observable name rejected");
    f.source.objects[22].name = std::string("x\0y", 3);
    Check(!f.adapter.Units(f.ticket, f.source.guard, query), "NUL observable name rejected");
    f.source.objects[22].name = "name";
    f.source.objects[22].health = 101;
    Check(!f.adapter.Units(f.ticket, f.source.guard, query), "invalid health rejected");
    f.source.guard.groupGuid = 0;
    Check(!f.adapter.Units(f.ticket, f.source.guard, query), "no group cannot invent group observations");
}

}  // namespace

// J5f-b: a bot_state query on the real channel reads the route's own bot through the source, on the world update.
void TopicPublication()
{
    Fixture f;
    WorldChannel channel{f.world, [&f](WorldTicket const& ticket, DispatchGuard& guard)
                         { return f.source.Observe(ticket, guard); }, [&f] { return f.now; }, &f.source};
    channel.Configure(true);
    Check(channel.Activate() && channel.Register(f.ticket, f.source.guard), "topic channel route");
    auto const ask = [&](std::string const& id, std::string const& topic, std::string const& place = {})
    {
        Json wire = {{"version", 1},    {"instance", "fixture"},    {"provider", "codex"}, {"epoch", "epoch-1"},
                     {"requestId", id}, {"deadlineUnixMs", 104000}, {"type", "query"},     {"controllerGuid", "22"},
                     {"botGuid", "11"}, {"query", "bot_state"},     {"topic", topic}};
        if (!place.empty())
            wire["place"] = place;  // WT18b: route names its place.
        auto const receipt = std::make_shared<ChannelAnswer>();
        Check(channel.Receive(f.ticket.request.requestId, wire.dump(), receipt) == ChannelError::None,
              "topic query received");
        channel.Update();
        std::unique_ptr<ChannelPacket> packet;
        receipt->Wait(std::chrono::steady_clock::now(), packet);
        return packet;
    };
    f.source.topicEntries = {{"Hearthstone", "", 1800, 0}, {"Ready", "", 0, 0}};
    auto packet = ask("topic-1", "cooldowns");
    Check(packet && packet->error == ChannelError::None, "topic result published");
    auto json = Json::parse(packet->body);
    Check(json.at("type") == "query.result" && json.at("topic") == "cooldowns" && json.at("entries").size() == 1 &&
              json.at("entries").at(0).at("seconds") == 1800,
          "source entries filtered into the topic result");
    Check(f.source.topicReads == 1 && f.source.topicBot == 11 && f.source.topicAsked == BotStateTopic::Cooldowns &&
              f.source.topicPlace.empty(),
          "the route's own bot read once for the asked topic, with no place");
    Check(f.source.resolves == 0, "a topic reads no other unit");
    f.source.topicReadable = false;
    packet = ask("topic-2", "spells");
    Check(packet && Json::parse(packet->body).at("code") == "unavailable", "unreadable bot answers unavailable");
    f.source.topicReadable = true;
    packet = ask("topic-3", "bank");
    Check(packet && packet->error == ChannelError::Invalid && packet->body.empty() && f.source.topicReads == 2,
          "unknown topic invalid_input without a read");
    // WT18b: a route query hands its place to the source; the planner rows come back with their row words.
    f.source.topicEntries = {{"goldshire", "total", 95, 10}, {"walk", "leg", 95, 0}, {"walk", "", 1, 1}};
    packet = ask("topic-5", "route", "Goldshire");
    json = packet ? Json::parse(packet->body) : Json();
    Check(packet && packet->error == ChannelError::None && json.at("topic") == "route" &&
              json.at("entries").size() == 2 && json.at("entries").at(0).at("row") == "total" &&
              json.at("entries").at(1).at("row") == "leg" && json.at("entries").at(0).at("value") == 95,
          "a route result carries its rows");
    Check(f.source.topicReads == 3 && f.source.topicAsked == BotStateTopic::Route && f.source.topicPlace == "Goldshire",
          "the route place reaches the source read");
    packet = ask("topic-6", "route");
    Check(packet && packet->error == ChannelError::Invalid && f.source.topicReads == 3,
          "a route without its place is invalid_input without a read");
    f.source.authority = false;
    packet = ask("topic-4", "quests");
    Check(packet && packet->error == ChannelError::Stale && packet->body.empty() && f.source.topicReads == 3,
          "a stale route reads nothing and is answered stale");
}

// LC20c: a past_event query on the real channel reads the route's own bot through the source; an id it has no
// permanent row of answers unavailable.
void PastPublication()
{
    Fixture f;
    f.source.past = {1207, "kill", "You slew Hogger.", 3, {{11, "Fixture", {}, ""}, {12, "Aldric", {}, ""}}};
    auto const ask = [&f](QueryWorldSource* source, std::string const& id, uint32_t eventId)
    {
        WorldChannel channel{f.world, [&f](WorldTicket const& ticket, DispatchGuard& guard)
                             { return f.source.Observe(ticket, guard); }, [&f] { return f.now; }, source};
        channel.Configure(true);
        Check(channel.Activate() && channel.Register(f.ticket, f.source.guard), "past channel route");
        auto wire = Json::parse(f.GroupQuery(id));
        wire["query"] = "past_event";
        wire["eventId"] = eventId;
        auto const receipt = std::make_shared<ChannelAnswer>();
        Check(channel.Receive(f.ticket.request.requestId, wire.dump(), receipt) == ChannelError::None,
              "past_event query received");
        channel.Update();
        std::unique_ptr<ChannelPacket> packet;
        receipt->Wait(std::chrono::steady_clock::now(), packet);
        Check(packet && packet->error == ChannelError::None, "past_event answered");
        return Json::parse(packet->body);
    };
    auto const answer = ask(&f.source, "past-1", 1207);
    Check(answer.at("type") == "query.result" && answer.at("event").at("participants").size() == 2 &&
              answer.at("event").at("participants").at(1).at("guid") == "12" && f.source.pastBot == 11,
          "the route's own bot's event with its participants");
    Check(ask(&f.source, "past-2", 1208).at("code") == "unavailable", "a missing row answers unavailable");
    Check(ask(nullptr, "past-3", 1207).at("code") == "unavailable", "without a source it answers unavailable");
}

// LC3: a catalogue query on the real channel answers the installed index on the world update and reads no unit;
// without an index it answers unavailable.
void CataloguePublication()
{
    Fixture f;
    WorldChannel channel{f.world, [&f](WorldTicket const& ticket, DispatchGuard& guard)
                         { return f.source.Observe(ticket, guard); }, [&f] { return f.now; }, &f.source};
    channel.Configure(true);
    Check(channel.Activate() && channel.Register(f.ticket, f.source.guard), "catalogue channel route");
    auto const ask = [&](std::string const& id)
    {
        Json wire = {{"version", 1},    {"instance", "fixture"},    {"provider", "codex"}, {"epoch", "epoch-1"},
                     {"requestId", id}, {"deadlineUnixMs", 104000}, {"type", "query"},     {"controllerGuid", "22"},
                     {"botGuid", "11"}, {"query", "catalogue"}};
        auto const receipt = std::make_shared<ChannelAnswer>();
        Check(channel.Receive(f.ticket.request.requestId, wire.dump(), receipt) == ChannelError::None,
              "catalogue query received");
        channel.Update();
        std::unique_ptr<ChannelPacket> packet;
        receipt->Wait(std::chrono::steady_clock::now(), packet);
        return packet;
    };
    auto packet = ask("catalogue-1");
    auto json = packet ? Json::parse(packet->body) : Json();
    Check(packet && packet->error == ChannelError::None && json.at("type") == "query.result" &&
              json.at("catalogue").at("hash") == "0a1b2c3d4e5f6071" && json.at("catalogue").at("rows").size() == 17,
          "the installed catalogue published");
    Check(f.source.topicReads == 0 && f.source.resolves == 0, "a catalogue reads no bot and no unit");
    SetAbilityIndex({});
    packet = ask("catalogue-2");
    Check(packet && packet->error == ChannelError::None && Json::parse(packet->body).at("code") == "unavailable",
          "without an index the catalogue is unavailable");
    Check(InstallTestAbilities(), "the double installs again");
    f.source.authority = false;
    packet = ask("catalogue-3");
    Check(packet && packet->error == ChannelError::Stale && packet->body.empty() && f.source.topicReads == 0,
          "a stale route publishes no catalogue and is answered stale");
}

// J6e-c (DS.14 (c)): a watch on a real generation route: admitted on the world thread with the phase, from the
// route's own binding; an armed watch counts as acting on the route (a silent answer may stand), a refused or cleared
// one does not; epoch retirement ends it.
void WatchArming()
{
    Fixture f;
    WorldChannel channel{f.world, [&f](WorldTicket const& ticket, DispatchGuard& guard)
                         { return f.source.Observe(ticket, guard); }, [&f] { return f.now; }, &f.source};
    channel.Configure(true);
    Check(channel.Activate(), "watch channel");
    f.world.Cancel(f.ticket);
    EffectPhase const phase{};
    auto const open = [&](uint8_t depth)
    {
        Context input;
        input.speakerGuid = 22;
        input.channel = "direct";
        input.text = "Come to me once this fight is over.";
        input.wakeDepth = depth;
        input.originUnixMs = f.now.unixMs - 1000;
        auto ticket = f.world.Reserve(f.source.guard.scope, input, f.now, 30000);
        Check(ticket.generation != 0 && channel.Register(ticket, f.source.guard), "watch route registered");
        return ticket;
    };
    auto const watch =
        [&](WorldTicket const& ticket, std::string const& id, std::string const& condition, EffectPhase const* with)
    {
        Json wire = {{"version", 1},
                     {"instance", "fixture"},
                     {"provider", "codex"},
                     {"epoch", "epoch-1"},
                     {"requestId", ticket.request.requestId},
                     {"deadlineUnixMs", ticket.request.deadline.unixMs},
                     {"type", "watch"},
                     {"commandId", id},
                     {"botGuid", "11"},
                     {"condition", condition},
                     {"untilUnixMs", f.now.unixMs + 60000}};
        auto const receipt = std::make_shared<ChannelAnswer>();
        if (channel.Receive(ticket.request.requestId, wire.dump(), receipt) != ChannelError::None)
            return Json();
        channel.Update(with);
        std::unique_ptr<ChannelPacket> packet;
        receipt->Wait(std::chrono::steady_clock::now(), packet);
        return packet && packet->error == ChannelError::None ? Json::parse(packet->body) : Json();
    };
    auto ticket = open(0);
    auto result = watch(ticket, "watch-1", "combat_end", &phase);
    Check(result.at("type") == "watch.result" && result.at("commandId") == "watch-1" &&
              result.at("outcome") == "armed" && !result.contains("reason"),
          "watch: an armed result is published");
    auto const* armed = channel.Watches().Find(11);
    Check(armed && armed->id == "watch-1" && armed->partnerGuid == 22 && armed->source == DispatchSource::Whisper &&
              armed->channel == "direct" && armed->contextId == "ctx" && armed->depth == 1 &&
              armed->originUnixMs == f.now.unixMs - 1000 && armed->condition == WatchCondition::CombatEnd &&
              armed->activity == 2 && armed->untilUnixMs == f.now.unixMs + 60000,
          "watch: the route's bot, partner, conversation and chain stored");
    Check(f.source.watchReads == 1 && f.source.watchBot == 11 && f.source.watchPartner == 22,
          "watch: the bot's facts read once, with its partner");
    Check(channel.Close(ticket), "watch: an armed watch counts as acting on the route");
    f.world.Cancel(ticket);

    ticket = open(0);
    f.source.watchFacts = {true, false, 0};
    result = watch(ticket, "watch-2", "combat_end", &phase);
    Check(result.at("outcome") == "rejected" && result.at("reason") == "not_fighting" &&
              result.at("reasonText") == "You are not fighting anything.",
          "watch: combat_end outside a fight is not_fighting");
    result = watch(ticket, "watch-3", "activity_done", &phase);
    Check(result.at("outcome") == "rejected" && result.at("reason") == "not_busy" &&
              result.at("reasonText") == "You are not busy with anything.",
          "watch: activity_done while idle is not_busy");
    Check(channel.Watches().Find(11) && channel.Watches().Find(11)->id == "watch-1",
          "watch: a refused watch leaves the bot's watch alone");
    Check(!channel.Close(ticket), "watch: a refused watch is no act");
    f.world.Cancel(ticket);

    ticket = open(0);
    result = watch(ticket, "watch-4", "none", &phase);
    Check(result.at("outcome") == "cleared" && !channel.Watches().Find(11) && !channel.Close(ticket),
          "watch: none clears the bot's watch and is no act");
    f.world.Cancel(ticket);

    ticket = open(0);
    f.source.watchFacts = {true, true, 2};
    unsigned const reads = f.source.watchReads;
    result = watch(ticket, "watch-5", "combat_end", nullptr);
    Check(result.at("outcome") == "rejected" && result.at("reason") == "cannot_now" && f.source.watchReads == reads &&
              channel.Watches().Empty(),
          "watch: without the post-map-join phase nothing is read or armed");
    f.source.watchReadable = false;
    result = watch(ticket, "watch-6", "time", &phase);
    Check(result.at("reason") == "cannot_now" && channel.Watches().Empty(), "watch: an unreadable bot is not ready");
    f.source.watchReadable = true;
    channel.Close(ticket);
    f.world.Cancel(ticket);

    ticket = open(3);
    result = watch(ticket, "watch-7", "time", &phase);
    Check(result.at("reason") == "put_off" && channel.Watches().Empty(), "watch: a third wake cannot arm a fourth");
    channel.Close(ticket);
    f.world.Cancel(ticket);
    ticket = open(2);
    result = watch(ticket, "watch-8", "time", &phase);
    Check(result.at("outcome") == "armed" && channel.Watches().Find(11) && channel.Watches().Find(11)->depth == 3,
          "watch: the second wake arms the third");
    channel.Close(ticket);
    f.world.Cancel(ticket);

    ticket = open(0);
    Check(!channel.Close(ticket), "watch: route closed before its watch");
    unsigned const before = f.source.watchReads;
    Check(watch(ticket, "watch-9", "combat_end", &phase).is_null() && channel.Watches().Find(11)->id == "watch-8" &&
              f.source.watchReads == before,
          "watch: a closed route arms nothing");
    f.world.Cancel(ticket);

    auto const dropped = channel.Watches().Counters().dropped;
    channel.Retire();
    Check(channel.Watches().Empty() && channel.Watches().Counters().dropped == dropped + 1,
          "watch: epoch retirement ends every watch");
}

void IdleMode()
{
    Settings const valid{"fixture", "claude", "http://127.0.0.1:47800", "synthetic-local-channel-token"};
    Check(BridgeUsable(true, valid), "idle: enabled with valid bridge settings is usable");
    Check(!BridgeUsable(true, Settings{"", "claude", "", ""}), "idle: enabled without bridge settings is idle");
    Check(!BridgeUsable(true, Settings{"fixture", "claude", "http://127.0.0.1:47800", ""}), "idle: no token is idle");
    Check(!BridgeUsable(false, valid), "idle: a disabled module is idle");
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
        QueryEncoding();
        Currentness();
        Bounds();
        TopicPublication();
        CataloguePublication();
        PastPublication();
        WatchArming();
        IdleMode();
        std::cout << "PASS " << checks << " production filtered query/event helper checks\n";
    }
    catch (std::exception const& error)
    {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
