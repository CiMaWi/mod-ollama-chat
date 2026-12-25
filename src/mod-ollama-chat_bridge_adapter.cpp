// The bridge's world adapter (LCB4): the bot's own state, facts and traits for one request, the ability index,
// the watch reads, and the bindings of the conversations the bridge holds. World thread only.
#include "mod-ollama-chat_bridge_adapter.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "AcquaintanceMgr.h"
#include "BridgeAbilities.h"
#include "BridgeBotFacts.h"
#include "BridgeBotState.h"
#include "BridgeBotTraits.h"
#include "BridgeTexts.h"
#include "CompanyWishes.h"
#include "EventLog.h"
#include "Group.h"
#include "Guild.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotMgr.h"
#include "Random.h"
#include "RecordWords.h"
#include "SharedDefines.h"
#include "StarterMgr.h"
#include "mod-ollama-chat_bridge_chains.h"
#include "mod-ollama-chat_bridge_starters.h"
#include "mod-ollama-chat_ceiling.h"
#include "mod-ollama-chat_config.h"
#include "mod-ollama-chat_dispatch.h"
#include "mod-ollama-chat_governor.h"
#include "mod-ollama-chat_router.h"
#include "mod-ollama-chat_world.h"

// Helper function to format class name for any player
static std::string FormatPlayerClass(uint8_t classId)
{
    switch (classId)
    {
        case CLASS_WARRIOR:
            return "Warrior";
        case CLASS_PALADIN:
            return "Paladin";
        case CLASS_HUNTER:
            return "Hunter";
        case CLASS_ROGUE:
            return "Rogue";
        case CLASS_PRIEST:
            return "Priest";
        case CLASS_DEATH_KNIGHT:
            return "Death Knight";
        case CLASS_SHAMAN:
            return "Shaman";
        case CLASS_MAGE:
            return "Mage";
        case CLASS_WARLOCK:
            return "Warlock";
        case CLASS_DRUID:
            return "Druid";
        default:
            return "Unknown";
    }
}

// Helper function to format race name for any player
static std::string FormatPlayerRace(uint8_t raceId)
{
    switch (raceId)
    {
        case RACE_HUMAN:
            return "Human";
        case RACE_ORC:
            return "Orc";
        case RACE_DWARF:
            return "Dwarf";
        case RACE_NIGHTELF:
            return "Night Elf";
        case RACE_UNDEAD_PLAYER:
            return "Undead";
        case RACE_TAUREN:
            return "Tauren";
        case RACE_GNOME:
            return "Gnome";
        case RACE_TROLL:
            return "Troll";
        case RACE_BLOODELF:
            return "Blood Elf";
        case RACE_DRAENEI:
            return "Draenei";
        default:
            return "Unknown";
    }
}

// DS.14/J5f: the bot's own state for one request, read by playerbots on world (the chat hook, map threads idle); the
// envelope filters and bounds it.
void BridgeBotStateFacts(Player* bot, Player* partner, OllamaBridge::Context& input)
{
    if (!PlayerbotBridge::ReadBotState(bot->GetGUID(), partner->GetGUID(), input.state.emplace()))
        input.state.reset();
}

static_assert(OllamaBridge::MaxStateDeedBytes == RecordWords::MAX_SENTENCE,
              "a deed on the wire is one whole record sentence (LC7's cap)");
static_assert(OllamaBridge::MaxStateAround == PlayerbotBridge::MaxAround, "the wire carries every listed name");

// LC10: the bot's lasting facts (playerbots ReadBotFacts, world thread, in memory) with who it is from the bot's own
// getters, and its trait words (cache read). Per request like the state, never in a capture;
// Build bounds every value and leaves out what is empty. No database access.
void BridgeFactsAndTraits(Player* bot, OllamaBridge::Context& input)
{
    if (PlayerbotBridge::ReadBotFacts(bot->GetGUID(), input.facts.emplace()))
        input.who = {bot->GetName(),
                     FormatPlayerRace(bot->getRace()),
                     FormatPlayerClass(bot->getClass()),
                     bot->getGender() == GENDER_FEMALE ? "female" : "male",
                     bot->GetLevel(),
                     static_cast<uint8_t>(bot->GetTeamId()),
                     !OllamaChat_BridgeStoreWorld().Known(bot->GetGUID().GetRawValue())};
    else
        input.facts.reset();
    PlayerbotBridge::BotPersonality traits;
    input.traits = {};
    if (PlayerbotBridge::ReadBotPersonality(bot->GetGUID(), traits))
    {
        input.traits.words = std::move(traits.words);
        input.traits.areas = std::move(traits.areas);
        input.traits.interests = std::move(traits.interests);
    }
}

// J5f-b: one topic of the bot's own state for a bot_state query, read by playerbots on world (WorldChannel::Update,
// map threads idle) and copied as raw entries; the channel filters, bounds and names them. WT18b: place is the
// topic's argument (route's place; LC16c: an open topic's name), a value from the staged query.
bool BridgeBotStateTopic(uint64_t botGuid, PlayerbotBridge::BotStateTopic topic, std::string const& place,
                         std::vector<OllamaBridge::StateEntry>& entries)
{
    entries.clear();
    std::vector<PlayerbotBridge::BotStateItem> items;
    if (!PlayerbotBridge::ReadBotStateTopic(ObjectGuid(botGuid), topic, place, items))
        return false;
    for (auto& item : items)
    {
        // LCB1e: the game's row word as it sends it (the bridge decides what it shows); inventory, quests and
        // strategies still send a code only, so their fixed words follow it here.
        OllamaBridge::StateEntry entry{std::move(item.name), std::move(item.word), item.value, item.extra,
                                       std::move(item.text), std::move(item.side), item.event, std::move(item.colour)};
        if (topic == PlayerbotBridge::BotStateTopic::Inventory)
            entry.kind = item.code ? "equipped" : "bag";
        else if (topic == PlayerbotBridge::BotStateTopic::Quests)
            entry.kind = item.code == 1   ? "complete"
                         : item.code == 2 ? "failed"
                         : item.code == 3 ? "given_up"
                                          : "active";
        else if (topic == PlayerbotBridge::BotStateTopic::Strategies)
            entry.kind = item.code ? "combat" : "non_combat";
        entries.push_back(std::move(entry));
    }
    return true;
}

// LC3: the channel's ability index from playerbots' table: the catalogue with its hash, each row's intent or topic and
// parameter fields. Empty (refused by the channel) when the catalogue and the table disagree.
static OllamaBridge::AbilityIndex BridgeAbilityIndex()
{
    std::vector<PlayerbotBridge::AbilityData> const catalogue = PlayerbotBridge::Catalogue();
    std::span<PlayerbotBridge::AbilityRow const> const acts = PlayerbotBridge::AbilityRows();
    std::span<PlayerbotBridge::TopicRow const> const topics = PlayerbotBridge::TopicRows();
    if (catalogue.size() != acts.size() + topics.size())
        return {};
    OllamaBridge::AbilityIndex index;
    index.hash = PlayerbotBridge::CatalogueHash(catalogue);
    index.version = PlayerbotBridge::CatalogueVersion;
    index.maxSteps = PlayerbotBridge::MaxSteps;
    for (std::size_t position = 0; position < catalogue.size(); ++position)
    {
        PlayerbotBridge::AbilityData const& data = catalogue[position];
        bool const topic = position >= acts.size();
        PlayerbotBridge::TopicRow const* const topicRow = topic ? &topics[position - acts.size()] : nullptr;
        PlayerbotBridge::AbilityRow const* const actRow = topic ? nullptr : &acts[position];
        std::span<PlayerbotBridge::ParamRow const> const params = topic ? topicRow->Params : actRow->Params;
        if ((data.Kind == PlayerbotBridge::AbilityKind::Topic) != topic ||
            data.Name != (topic ? topicRow->Name : actRow->Name) || data.Params.size() != params.size())
            return {};
        OllamaBridge::AbilityRow& row = index.rows.emplace_back();
        row.topic = topic;
        row.code = topic ? static_cast<uint8_t>(topicRow->Topic) : static_cast<uint8_t>(actRow->Operation);
        row.name = data.Name;
        row.sentence = data.Sentence;
        for (std::size_t param = 0; param < params.size(); ++param)
            row.params.push_back({data.Params[param].Name, PlayerbotBridge::KindWord(data.Params[param].Kind),
                                  data.Params[param].Sentence, data.Params[param].Choices,
                                  params[param].Field});
        for (PlayerbotBridge::RefusalData const& refusal : data.Refusals)
            row.refusals.push_back({refusal.Word, refusal.Sentence});
        row.effect = PlayerbotBridge::EffectWord;
        row.done = PlayerbotBridge::CompletionWord(data.Done);
        row.state = data.StatePhrase;
        row.event = data.Event;
        row.limit = data.Limit;
    }
    return index;
}

void OllamaChat_BridgeInstallAbilities()
{
    OllamaBridge::AbilityIndex index = BridgeAbilityIndex();
    std::size_t const rows = index.rows.size();
    uint64_t const hash = index.hash;
    std::size_t const bytes = OllamaBridge::SetAbilityIndex(std::move(index));
    if (OllamaBridge::Abilities().rows.empty())
        LOG_ERROR("module.ollamachat",
                  "[Ollama Chat] Bridge ability catalogue refused ({} rows, {} of {} bytes): the bridge channel takes "
                  "no command and no bot_state query.",
                  rows, bytes, OllamaBridge::ChannelMaxCatalogueBytes);
    else if (!OllamaBridge::CatalogueInstalled())
        LOG_ERROR("module.ollamachat",
                  "[Ollama Chat] Bridge ability catalogue not sent ({} rows, {} of {} bytes, or not UTF-8): commands "
                  "and bot_state queries stand, the catalogue query answers unavailable.",
                  rows, bytes, OllamaBridge::ChannelMaxCatalogueBytes);
    else
        LOG_INFO("module.ollamachat", "[Ollama Chat] Bridge ability catalogue: {} rows, hash {:016x}, {} bytes.", rows,
                 hash, bytes);
}

// DS.14 (c), J6e-c: what a watch needs of its bot, read on world (admission in the channel's post-map-join update and
// the dispatcher's scan): ready only while the bot is a playerbot in the world outside battlegrounds and arenas and its
// partner is online; then combat and the activity code from the J5f reader. Two lookups and one read per watch.
bool BridgeWatchFacts(uint64_t botGuid, uint64_t partnerGuid, OllamaBridge::WatchFacts& facts)
{
    facts = {};
    Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(botGuid));
    Player* partner = ObjectAccessor::FindConnectedPlayer(ObjectGuid(partnerGuid));
    if (!bot || !partner || !bot->IsInWorld() || bot->InBattleground() || bot->InArena())
        return false;
    PlayerbotBridge::BotStateFacts state;
    if (!PlayerbotBridge::ReadBotState(bot->GetGUID(), partner->GetGUID(), state))
        return false;
    facts.ready = true;
    facts.inCombat = state.inCombat;
    facts.activity = OllamaBridge::ActivityCode(state);
    return true;
}

// The governor scope of a conversation with this partner, for a line and a wake (J6e-c) alike: the channel, the
// partner's guild for guild chat or group for party and battleground, else the partner's zone.
std::string BridgeWakeScopeKey(Player* partner, ChatChannelSourceLocal source,
                               OllamaBridge::ChannelPlace const& place = {})
{
    Group* group = source == SRC_PARTY_LOCAL || source == SRC_BATTLEGROUND_LOCAL ? partner->GetGroup() : nullptr;
    return Governor_MakeScopeKey(ChatChannelSourceLocalStr[source], place.id, place.name,
                                 source == SRC_GUILD_LOCAL ? partner->GetGuildId() : 0,
                                 group ? group->GetGUID().GetCounter() : partner->GetZoneId());
}

namespace
{
struct BridgeBinding
{
    uint64_t generation = 0;
    OllamaBridge::BindingCapture view;
    OllamaBridge::Deadline heartbeat;  // LCB3c: the next capture is due then.
    OllamaBridge::Deadline idleUntil;
    std::string memory;
};

// World-thread only. Entries contain values, never Player/Group pointers. A refresh captures a binding once per
// heartbeat (at most 64 * 40 members), not on every world tick.
std::vector<BridgeBinding> g_bridgeBindings;
OllamaBridge::LineCeiling g_lineCeiling;  // GR28a: world thread only.
uint64_t g_bridgeRevision = 0;
}  // namespace

namespace
{
// Also one on a loading screen.
bool BridgePerson(Player* player)
{
    return player && OllamaIsRealPlayer(player) && ObjectAccessor::FindConnectedPlayer(player->GetGUID()) == player;
}
}  // namespace

bool BridgeHuman(Player* player) { return BridgePerson(player) && player->IsInWorld(); }

namespace
{
// DS.14: who may hold a conversation with a bot. A human: any human of the bot's team may make any bot act, by whisper
// at any distance: safe only because the user is the only player (DS.12); a server with several players needs a
// per-bot partner rule here. LC29c: another bot, named with the human who hears them (the bot's team, neither of the
// two), never by whisper; that turn is speech only (DispatchGuardCurrent), and playerbots refuses a bot partner every
// act but speech (PartnerRefusal). Who is in the world is the capture's question.
bool BridgePartnerAllowed(Player* bot, Player* speaker, uint64_t hearerGuid, OllamaBridge::DispatchSource source)
{
    if (!hearerGuid)
        return BridgePerson(speaker);

    Player* hearer = ObjectAccessor::FindConnectedPlayer(ObjectGuid(hearerGuid));
    PlayerbotAI* ai = speaker ? PlayerbotsMgr::instance().GetPlayerbotAI(speaker) : nullptr;
    return ai && ai->IsBotAI() && !BridgePerson(speaker) && BridgePerson(hearer) && hearer != bot &&
           hearer->GetTeamId() == bot->GetTeamId() && source != OllamaBridge::DispatchSource::Whisper;
}

bool BridgeVisible(Player* bot, Player* player, float distance)
{
    // Always-visible core exceptions do not waive map/instance/phase, distance or stealth checks.
    return player && player->IsInWorld() && distance > 0.0f && bot->IsInMap(player) && bot->InSamePhase(player) &&
           bot->IsWithinDistInMap(player, distance) && bot->CanSeeOrDetect(player, false, true) &&
           player->CanSeeOrDetect(bot, false, true);
}

// Shared conservative participant-observable Unit check. No AI role or selected-target reads.
bool BridgeVisibleUnit(Player* bot, Unit* unit, float distance)
{
    return bot && bot->IsInWorld() && unit && unit->IsInWorld() && distance > 0.0f && bot->IsInMap(unit) &&
           bot->InSamePhase(unit) && bot->IsWithinDistInMap(unit, distance) && bot->CanSeeOrDetect(unit, false, true);
}

// The bot fights in a battleground, as a member of its side's raid group.
bool OnSide(Player* bot)
{
    Group* group = bot->GetGroup();
    return group && group->isBGGroup() && !bot->InArena();
}

// LC27: both in the same guild, where the speaker may speak and the bot listen (as Guild::BroadcastToGuild asks), or
// both on the channel, or both on one side of a battleground; true for a line that is said in none of them.
bool SharesPlace(Player* bot, Player* speaker, OllamaBridge::DispatchSource source,
                 OllamaBridge::ChannelPlace const& place)
{
    if (source == OllamaBridge::DispatchSource::Guild)
    {
        Guild* guild = bot->GetGuild();
        return guild && bot->GetGuildId() == speaker->GetGuildId() &&
               guild->HasRankRight(speaker, GR_RIGHT_GCHATSPEAK) && guild->HasRankRight(bot, GR_RIGHT_GCHATLISTEN);
    }

    if (source == OllamaBridge::DispatchSource::Battleground)
        return OnSide(bot) && speaker->GetGroup() == bot->GetGroup();

    if (source != OllamaBridge::DispatchSource::Channel)
        return true;

    Channel* channel = OllamaResolveChannel(bot, place.name);
    return OllamaIsOnChannel(channel, bot->GetGUID()) && OllamaIsOnChannel(channel, speaker->GetGUID());
}

class BridgeQuerySource final : public OllamaBridge::QueryWorldSource
{
public:
    OllamaBridge::StoreWorld* Store() override
    {
        return &OllamaChat_BridgeStoreWorld();  // LC20b
    }

    bool GroupMembers(OllamaBridge::WorldTicket const& ticket, uint64_t groupGuid,
                      std::vector<uint64_t>& members) override
    {
        members.clear();
        Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(ticket.scope.botGuid));
        Group* group = bot && bot->IsInWorld() ? bot->GetGroup() : nullptr;
        if (!group || group->isRaidGroup() || group->GetGUID().GetRawValue() != groupGuid ||
            group->GetMemberSlots().empty() || group->GetMemberSlots().size() > OllamaBridge::ChannelMaxUnits ||
            !group->IsMember(bot->GetGUID()))
            return false;
        for (auto const& slot : group->GetMemberSlots())
            members.push_back(slot.guid.GetRawValue());
        return true;
    }

    bool ResolveVisible(OllamaBridge::WorldTicket const& ticket, uint64_t guid,
                        OllamaBridge::VisibleUnit& result) override
    {
        result = {};
        Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(ticket.scope.botGuid));
        Unit* unit = bot && bot->IsInWorld() ? ObjectAccessor::GetUnit(*bot, ObjectGuid(guid)) : nullptr;
        auto const it =
            std::find_if(g_bridgeBindings.begin(), g_bridgeBindings.end(), [&](BridgeBinding const& item)
                         { return item.generation == ticket.generation && item.view.guard.scope == ticket.scope; });
        if (it == g_bridgeBindings.end())
            return false;
        float const distance =
            it->view.guard.source == OllamaBridge::DispatchSource::Yell ? g_YellDistance : g_SayDistance;
        if (!BridgeVisibleUnit(bot, unit, distance))
            return false;
        Player* player = unit->ToPlayer();
        if (player && ObjectAccessor::FindConnectedPlayer(player->GetGUID()) != player)
            return false;
        Group* group = player ? player->GetGroup() : nullptr;
        result = {guid, group ? group->GetGUID().GetRawValue() : 0, unit->GetName(),
                  static_cast<int32_t>(unit->GetHealthPct())};
        return true;
    }

    bool ReadTopic(OllamaBridge::WorldTicket const& ticket, PlayerbotBridge::BotStateTopic topic,
                   std::string const& place, std::vector<OllamaBridge::StateEntry>& entries) override
    {
        return BridgeBotStateTopic(ticket.scope.botGuid, topic, place, entries);
    }

    bool ReadPast(OllamaBridge::WorldTicket const& ticket, uint32_t eventId, PlayerbotBridge::PastEvent& event) override
    {
        if (!PlayerbotBridge::ReadPastEvent(ObjectGuid(ticket.scope.botGuid), eventId, event))
            return false;

        // One colour line the store refuses stores none of the event's: whom it knows not is no participant
        std::erase_if(event.participants, [](PlayerbotBridge::PastParticipant const& who)
                      { return !OllamaChat_BridgeStoreWorld().Known(who.guid); });
        return true;
    }

    bool ReadWatch(uint64_t botGuid, uint64_t partnerGuid, OllamaBridge::WatchFacts& facts) override
    {
        return BridgeWatchFacts(botGuid, partnerGuid, facts);
    }
};

// J5e: `miss` names the first failed rule; every false return sets it. The rules no waiting mends come first, so
// somebody who is away hides none of them; then `view` holds the guard, for the audience it would have. hearerGuid:
// BridgePartnerAllowed. partyAnyRange: an announcement's conversation, whose party line is heard wherever the group
// member is.
bool BridgeCapture(uint64_t botGuid, uint64_t speakerGuid, OllamaBridge::DispatchSource source,
                   OllamaBridge::BindingCapture& view, OllamaBridge::CaptureMiss& miss, uint64_t hearerGuid = 0,
                   bool partyAnyRange = false, OllamaBridge::ChannelPlace const& place = {})
{
    using namespace OllamaBridge;
    auto const drop = [&miss](char const* reason, bool away = false)
    {
        miss = {reason, away};
        return false;
    };
    Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(botGuid));
    Player* speaker = ObjectAccessor::FindConnectedPlayer(ObjectGuid(speakerGuid));
    PlayerbotAI* ai = bot ? PlayerbotsMgr::instance().GetPlayerbotAI(bot) : nullptr;
    if (!g_Enable || !bot || !ai || !ai->IsBotAI() || !BridgePartnerAllowed(bot, speaker, hearerGuid, source) ||
        bot == speaker || source == DispatchSource::Unsupported || bot->GetTeamId() != speaker->GetTeamId())
        return drop("disabled_or_offline");
    if ((source == DispatchSource::Whisper && !g_EnableWhisperReplies) ||
        ((source == DispatchSource::Party || source == DispatchSource::Battleground) && g_DisableForParty) ||
        (source == DispatchSource::Guild && g_DisableForGuild) ||
        ((source == DispatchSource::Say || source == DispatchSource::Yell) && g_DisableForSayYell))
        return drop("channel_off");

    Group* group = bot->GetGroup();
    // Of the raids only a battleground's side is spoken to, in its own chat or by whisper.
    bool const toSide = (source == DispatchSource::Battleground || source == DispatchSource::Whisper) && OnSide(bot);
    if (group && ((group->isRaidGroup() && !toSide) || group->GetMemberSlots().size() > 40))
        return drop("raid");
    float const distance = source == DispatchSource::Yell ? g_YellDistance : g_SayDistance;
    // DS.14: the speaker is the bot's conversation partner, whether or not they lead it. The bot acts as itself and
    // each action checks plausibility and safety, never who leads the bot; the bot's real group (0: none) goes with the
    // scope in every case. A whisper, a guild, a battleground or a channel line is no local line: no say radius (any
    // map, J5e); a say or yell needs the speaker within hearing; party keeps the conservative local radius (no
    // remote-party situation knowledge), except for an announcement (GR23a), which only tells. Observations still come
    // from the bot's own surroundings.
    bool const anyRange = source == DispatchSource::Whisper || source == DispatchSource::Guild ||
                          source == DispatchSource::Channel || source == DispatchSource::Battleground ||
                          (partyAnyRange && source == DispatchSource::Party);
    if (source == DispatchSource::Party && (!group || speaker->GetGroup() != group ||
                                            !group->IsMember(bot->GetGUID()) || !group->IsMember(speaker->GetGUID())))
        return drop("not_in_group");
    if (!SharesPlace(bot, speaker, source, place))
        return drop("not_in_place");
    char const* away = nullptr;
    if (!bot->IsInWorld() || !speaker->IsInWorld())
        away = "between_maps";
    else if (!anyRange && !BridgeVisible(bot, speaker, distance))
        away = "out_of_range";

    auto const selected = OllamaDispatch_BridgeWorld().Selected();
    if (selected.epoch.empty())
        return drop("no_epoch");
    view = {};
    auto& guard = view.guard;
    guard.scope.instance = selected.instance;
    guard.scope.provider = selected.provider;
    guard.scope.epoch = selected.epoch;
    guard.scope.botGuid = botGuid;
    guard.scope.controllerGuid = speakerGuid;  // DS.14: the partner; the wire keeps the name.
    guard.scope.channel = source == DispatchSource::Party ? "party" : "direct";
    guard.groupGuid = group ? group->GetGUID().GetRawValue() : 0;
    guard.scope.contextId = std::to_string(static_cast<unsigned>(source)) + "-" + std::to_string(speakerGuid);
    if (place.id)
        guard.scope.contextId += "-" + std::to_string(place.id);
    guard.source = source;
    guard.place = place;
    guard.speakerGuid = speakerGuid;
    guard.hearerGuid = hearerGuid;
    guard.mapId = bot->GetMapId();
    guard.instanceId = bot->GetInstanceId();
    guard.phaseMask = bot->GetPhaseMask();
    guard.humanSpeaker = !hearerGuid;
    guard.authority = guard.perceptible = guard.audienceOnline = true;
    guard.nonRaid = group != nullptr;
    guard.audience = {botGuid, speakerGuid};
    if (hearerGuid)
        guard.audience.push_back(hearerGuid);
    std::vector<uint64_t> members;
    if (group)
    {
        for (auto const& slot : group->GetMemberSlots())
            members.push_back(slot.guid.GetRawValue());
        std::sort(members.begin(), members.end());
        if (members.empty() || !members.front() || std::adjacent_find(members.begin(), members.end()) != members.end())
            return drop("bad_group");
        if (source == DispatchSource::Party)
            guard.audience = members;  // DispatchGuardCurrent: the hearer is one of them
    }
    std::sort(guard.audience.begin(), guard.audience.end());
    for (auto guid : guard.audience)
    {
        Player* participant = ObjectAccessor::FindConnectedPlayer(ObjectGuid(guid));
        // The audience of a line without a radius is the bot and the speaker, wherever the speaker is (as an
        // announcement's party); others must see each other.
        if (!participant || participant->GetName().size() > 128 ||
            (source == DispatchSource::Party && participant->GetGroup() != group))
            return drop("audience");

        if (!away && !(anyRange ? participant->IsInWorld() : BridgeVisible(bot, participant, distance)))
            away = "audience";
        view.context.party.push_back({guid, participant->GetName(), "", -1, 0});
    }
    if (away)
        return drop(away, true);

    view.partyAnyRange = partyAnyRange;
    view.context.speakerGuid = speakerGuid;
    view.context.channel = guard.scope.channel;
    view.context.groupScope = group ? std::to_string(guard.groupGuid) : "";
    // Descriptive only, never a gate (groups-3 GC4: playerbots says whom the bot follows).
    view.context.speakerControlsBot = PlayerbotBridge::FollowedBy(bot) == speakerGuid;
    view.context.observations = {"Your name is " + bot->GetName() + ".", "The speaker is " + speaker->GetName() + "."};
    return true;
}

// LCB3c: a binding lives while the world generation and its scope and audience hold (SameScopeAndAudience).
bool BridgeSame(BridgeBinding const& binding, OllamaBridge::BindingCapture const& current)
{
    return binding.generation == OllamaDispatch_BridgeWorld().Generation() &&
           OllamaBridge::SameScopeAndAudience(binding.view, current);
}

// LCB3c: a kept binding takes the fresh capture (names, group, place, whether the partner leads the bot) under its own
// scope and revisions, and its next capture is one heartbeat away.
void BridgeKeep(BridgeBinding& binding, OllamaBridge::BindingCapture&& current, OllamaBridge::Clock now)
{
    current.guard.scope = binding.view.guard.scope;
    binding.view = std::move(current);
    binding.heartbeat = OllamaBridge::CaptureDeadline(now, OllamaBridge::BindingHeartbeatMs);
}

void BridgeErase(std::vector<BridgeBinding>::iterator it)
{
    auto const& scope = it->view.guard.scope;
    OllamaDispatch_BridgeWorld().InvalidateScope(scope.botGuid, scope.contextId);
    g_bridgeBindings.erase(it);
}

// Captures the binding's conversation afresh into it. False: it is over, or with miss.away its people are only missing
// for the moment and it stays as it was; its next heartbeat asks again.
bool BridgeRenew(BridgeBinding& binding, OllamaBridge::Clock now, OllamaBridge::CaptureMiss& miss)
{
    OllamaBridge::BindingCapture current;
    auto const& guard = binding.view.guard;
    bool const captured = BridgeCapture(guard.scope.botGuid, guard.speakerGuid, guard.source, current, miss,
                                        guard.hearerGuid, binding.view.partyAnyRange, guard.place);
    if (!captured && !miss.away)
        return false;

    if (!BridgeSame(binding, current))
    {
        miss = {"changed", false};
        return false;
    }
    if (captured)
        BridgeKeep(binding, std::move(current), now);
    else
        binding.heartbeat = OllamaBridge::CaptureDeadline(now, OllamaBridge::BindingHeartbeatMs);
    return captured;
}

// Fresh capture of the ticket's binding. Returns end when there is none: the conversation is over and its binding
// erased, or with miss.away its people are missing for the moment. A returned binding holds the fresh capture.
std::vector<BridgeBinding>::iterator BridgeObserveFresh(OllamaBridge::WorldTicket const& ticket,
                                                        OllamaBridge::CaptureMiss& miss)
{
    miss = {};
    auto it = std::find_if(g_bridgeBindings.begin(), g_bridgeBindings.end(), [&](BridgeBinding const& item)
                           { return item.generation == ticket.generation && item.view.guard.scope == ticket.scope; });
    if (it == g_bridgeBindings.end())
        return it;
    auto const now = OllamaBridge::Now();
    if (!OllamaBridge::Expired(it->idleUntil, now) && BridgeRenew(*it, now, miss))
        return it;

    if (!miss.away)
        BridgeErase(it);
    return g_bridgeBindings.end();
}
}  // namespace

namespace
{
// Why BridgeOpen refused a turn that may pass later (GR28b); No: accepted, or refused for good
enum class Refused : uint8_t
{
    No,
    Pending,  // a cause turn or a bot's line met a conversation that still waits for an answer
    Range,    // a cause turn's listener is out of hearing, or somebody it needs is between maps or offline
    Ceiling   // the server's lines per minute are used up; the caller counts it
};

OllamaBridge::DispatchSource OriginOf(ChatChannelSourceLocal source)
{
    using OllamaBridge::DispatchSource;
    switch (source)
    {
        case SRC_WHISPER_LOCAL:
            return DispatchSource::Whisper;
        case SRC_PARTY_LOCAL:
            return DispatchSource::Party;
        case SRC_SAY_LOCAL:
            return DispatchSource::Say;
        case SRC_YELL_LOCAL:
            return DispatchSource::Yell;
        case SRC_GUILD_LOCAL:
            return DispatchSource::Guild;
        case SRC_GENERAL_LOCAL:
            return DispatchSource::Channel;
        case SRC_BATTLEGROUND_LOCAL:
            return DispatchSource::Battleground;
        default:
            return DispatchSource::Unsupported;
    }
}

// J5e: why a bot that heard a line cannot answer it, once per bot, channel and reason a minute (log only).
void LogDrop(Player* bot, OllamaBridge::DispatchSource origin, char const* why)
{
    using OllamaBridge::DispatchSource;
    using DropClock = std::chrono::steady_clock;
    static std::unordered_map<std::string, DropClock::time_point> nextDropLog;
    auto const now = DropClock::now();
    std::string_view const reason = why ? why : "unknown";
    std::string_view const channel = origin == DispatchSource::Whisper        ? "whisper"
                                     : origin == DispatchSource::Party        ? "party"
                                     : origin == DispatchSource::Say          ? "say"
                                     : origin == DispatchSource::Yell         ? "yell"
                                     : origin == DispatchSource::Guild        ? "guild"
                                     : origin == DispatchSource::Battleground ? "battleground"
                                                                              : "channel";
    // The channel is part of the key, so it is used even where logging compiles to nothing.
    std::string key = std::to_string(bot->GetGUID().GetRawValue());
    key.append(":").append(channel).append(":").append(reason);
    auto const it = nextDropLog.find(key);
    if (it != nextDropLog.end() && now < it->second)
        return;

    if (nextDropLog.size() >= 256)
        nextDropLog.clear();
    nextDropLog[key] = now + std::chrono::seconds(60);
    LOG_INFO("module.ollamachat", "Bridge reply dropped: bot {} channel {} reason {}", bot->GetName(), channel, reason);
}

// LC27: whether the bot understands a line said in this language: everyone their side's own, a race's only who has
// learnt it. The other side is no listener by BridgeCapture's team rule.
bool Understands(Player* bot, uint32_t language)
{
    if (language == (bot->GetTeamId() == TEAM_ALLIANCE ? LANG_COMMON : LANG_ORCISH))
        return true;

    LanguageDesc const* desc = GetLanguageDescByID(language);
    return !desc || !desc->skill_id || bot->HasSkill(desc->skill_id);
}

// LC27: whether a bot the line may have reached gets it: in the guild or channel it was said in, and understanding it.
// Guild chat has no language (Guild::BroadcastToGuild) and one side speaks one; a whisper's and a party's receivers are
// taken as they are.
bool Hears(Player* bot, Player* speaker, OllamaBridge::DispatchSource source, uint32_t language,
           OllamaBridge::ChannelPlace const& place)
{
    using OllamaBridge::DispatchSource;
    bool const spoken =
        OllamaBridge::IsOpenPlace(source) && source != DispatchSource::Guild && source != DispatchSource::Battleground;
    return SharesPlace(bot, speaker, source, place) && (!spoken || Understands(bot, language));
}

// Where a guild, battleground or channel line was said (BridgeTexts::Places); empty for every other line.
std::string PlaceLine(OllamaBridge::DispatchSource source, OllamaBridge::ChannelPlace const& place)
{
    if (source == OllamaBridge::DispatchSource::Guild)
        return BridgeTexts::Places::GUILD;

    if (source == OllamaBridge::DispatchSource::Battleground)
        return BridgeTexts::Places::BATTLEGROUND;

    switch (place.id)
    {
        case GENERAL_CHANNEL:
            return BridgeTexts::Places::GENERAL;
        case TRADE_CHANNEL:
            return BridgeTexts::Places::TRADE;
        case LOCAL_DEFENSE_CHANNEL:
            return BridgeTexts::Places::LOCAL_DEFENSE;
        default:
            return {};
    }
}

// LC27: what tells how close a bot is to the speaker (OllamaRouter::Rank) and whether it is free, without a capture.
OllamaRouter::Listener ReadCandidate(Player* bot, Player* speaker)
{
    OllamaRouter::Listener candidate;
    candidate.guid = bot->GetGUID().GetRawValue();
    candidate.name = bot->GetName();
    candidate.distance = bot->GetDistance(speaker);
    candidate.isAlive = bot->IsAlive();
    candidate.isBusy = bot->IsInCombat();
    auto const now = OllamaBridge::Now();
    // Every turn renews its binding's idle deadline by MaxLifetimeMs, so that tells when the two last spoke.
    uint64_t const speakerGuid = speaker->GetGUID().GetRawValue();
    for (BridgeBinding const& binding : g_bridgeBindings)
        if (binding.view.guard.scope.botGuid == candidate.guid && binding.view.guard.speakerGuid == speakerGuid)
        {
            candidate.lastSpokenMs =
                std::max(candidate.lastSpokenMs, binding.idleUntil.steadyMs - OllamaBridge::MaxLifetimeMs);
            candidate.isBusy =
                candidate.isBusy || OllamaDispatch_BridgeWorld().PendingFor(binding.view.guard.scope, now);
        }
    return candidate;
}

// LC25b: fills in the candidate as the router sees it; false when it could not answer the speaker here
// (BridgeCapture). hearerGuid: the person who hears it, when the speaker is a bot.
bool ReadListener(Player* bot, Player* speaker, ChatChannelSourceLocal source, OllamaBridge::ChannelPlace const& place,
                  OllamaRouter::Listener& listener, uint64_t hearerGuid = 0)
{
    using namespace OllamaBridge;
    uint64_t const speakerGuid = speaker->GetGUID().GetRawValue();
    DispatchSource const origin = OriginOf(source);
    BindingCapture view;
    CaptureMiss miss;
    if (!BridgeCapture(listener.guid, speakerGuid, origin, view, miss, hearerGuid, false, place))
    {
        LogDrop(bot, origin, miss.reason);
        return false;
    }

    listener.people = FormatPlayerRace(bot->getRace());
    listener.calling = FormatPlayerClass(bot->getClass());
    PlayerbotBridge::BotPersonality traits;
    if (PlayerbotBridge::ReadBotPersonality(bot->GetGUID(), traits))
        listener.traits = std::move(traits.words);
    listener.isNear = BridgeVisible(bot, speaker, g_SayDistance);
    return true;
}

// The online bot members a guild line is offered to (OllamaRouter::PickMembers), wherever they are.
std::vector<Player*> GuildHearers(Player* speaker, std::string const& text, OllamaBridge::ChannelPlace const& place)
{
    Guild* guild = speaker->GetGuild();
    if (!guild)
        return {};

    std::vector<OllamaRouter::Member> members;
    auto read = [&](Player* member)
    {
        PlayerbotAI* ai = PlayerbotsMgr::instance().GetPlayerbotAI(member);
        if (member == speaker || !ai || !ai->IsBotAI())
            return;

        members.push_back(
            {member->GetGUID().GetRawValue(), member->GetName(),
             AcquaintanceMgr::Instance().GetScore(speaker->GetGUID().GetCounter(), member->GetGUID().GetCounter()),
             urand(0, 0xFFFF), SharesPlace(member, speaker, OllamaBridge::DispatchSource::Guild, place)});
    };
    guild->BroadcastWorker(read);

    std::vector<Player*> hearers;
    for (uint64_t guid : OllamaRouter::PickMembers(text, std::move(members)))
        if (Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(guid)))
            hearers.push_back(bot);
    return hearers;
}

// Those of the candidates who could answer the line, as many as the router takes. A crowd is not read whole: whom the
// line names comes first, then the closest. A battleground's side gives one, so the line goes straight to it.
std::vector<OllamaRouter::Listener> ReadListeners(Player* speaker, ChatChannelSourceLocal source,
                                                  std::string const& text,
                                                  std::vector<OllamaRouter::Listener> candidates,
                                                  OllamaBridge::ChannelPlace const& place = {}, uint64_t hearerGuid = 0)
{
    bool const toSide = source == SRC_BATTLEGROUND_LOCAL;
    if (toSide)
        OllamaRouter::RankSide(text, candidates);
    else
        OllamaRouter::Rank(text, candidates);
    std::vector<OllamaRouter::Listener> listeners;
    for (OllamaRouter::Listener& candidate : candidates)
    {
        if (listeners.size() == (toSide ? 1 : OllamaRouter::MaxListeners))
            break;

        Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(candidate.guid));
        if (bot && ReadListener(bot, speaker, source, place, candidate, hearerGuid))
            listeners.push_back(std::move(candidate));
    }
    return listeners;
}

// A human's line (text), a wake (text and wake), a starter's cause turn (cause, GR21) or another bot's line (text,
// hearer and chain, LC29c) on the conversation's binding; the last two are not addressed and speech only. A human's
// line outside whisper and party that is not addressed needs the router's reason. opened: the turn's scope when it was
// submitted.
bool BridgeOpen(Player* bot, Player* speaker, ChatChannelSourceLocal source, std::string const& text,
                std::string const& cause, bool addressed, std::string const& scopeKey, OllamaBridge::Watch const* wake,
                OllamaBridge::WorldScope* opened, Refused* refused = nullptr, bool announcement = false,
                Player* hearer = nullptr, std::string const& routeReason = {},
                OllamaBridge::ChannelPlace const& place = {}, OllamaChains::Chain const* chain = nullptr)
{
    using namespace OllamaBridge;
    uint64_t const hearerGuid = hearer ? hearer->GetGUID().GetRawValue() : 0;
    DispatchSource const origin = OriginOf(source);
    if (origin == DispatchSource::Unsupported)
        return false;
    std::string const& line = cause.empty() ? text : cause;
    if (line.empty() || line.size() > MaxTextBytes || (!cause.empty() && (!text.empty() || wake)) ||
        (hearer && (addressed || wake || !cause.empty())) ||
        (IsOpenPlace(origin) && !addressed && !wake && cause.empty() && !hearer && routeReason.empty()))
        return false;
    // In a battleground a bot answers persons and starts nothing itself
    if (!cause.empty() && OnSide(bot))
        return false;
    BindingCapture view;
    CaptureMiss miss;
    if (!BridgeCapture(bot->GetGUID().GetRawValue(), speaker->GetGUID().GetRawValue(), origin, view, miss, hearerGuid,
                       announcement, place))
    {
        std::string_view const reason = miss.reason;
        if (refused && !cause.empty() && (miss.away || reason == "audience" || reason == "disabled_or_offline"))
            *refused = Refused::Range;
        LogDrop(bot, origin, miss.reason);
        return false;
    }
    // J6e-c: a wake continues the conversation its watch was armed in, or nothing.
    if (wake && view.guard.scope.contextId != wake->contextId)
        return false;
    auto it = std::find_if(g_bridgeBindings.begin(), g_bridgeBindings.end(),
                           [&](BridgeBinding const& item)
                           {
                               return item.view.guard.scope.botGuid == view.guard.scope.botGuid &&
                                      item.view.guard.scope.contextId == view.guard.scope.contextId;
                           });
    auto const now = Now();
    // LCB3c: another scope or audience renews the binding: a new revision, a native context reset and no remembered
    // exchange. A kept binding takes this capture; the line's own capture also counts as its heartbeat.
    if (it != g_bridgeBindings.end() && (Expired(it->idleUntil, now) || !BridgeSame(*it, view)))
    {
        BridgeErase(it);
        it = g_bridgeBindings.end();
    }
    // GR21: a cause turn or a bot's line waits for nothing: a conversation that already waits for an answer drops it.
    if ((!cause.empty() || hearer) && it != g_bridgeBindings.end() &&
        OllamaDispatch_BridgeWorld().PendingFor(it->view.guard.scope, now))
    {
        if (refused)
            *refused = Refused::Pending;
        return false;
    }
    if (it != g_bridgeBindings.end())
        BridgeKeep(*it, std::move(view), now);
    else
    {
        if (g_bridgeRevision == UINT64_MAX)  // LC.38: one binding per bot in talk, no fixed count.
            return false;
        auto const revision = std::to_string(++g_bridgeRevision);
        auto& scope = view.guard.scope;
        scope.contextRevision = scope.membershipRevision = scope.perceptionScope = revision;
        if (!OllamaDispatch_BridgeWorld().ObserveScope(scope, now))
            return false;
        g_bridgeBindings.push_back({OllamaDispatch_BridgeWorld().Generation(), std::move(view),
                                    CaptureDeadline(now, BindingHeartbeatMs), CaptureDeadline(now, MaxLifetimeMs)});
        it = std::prev(g_bridgeBindings.end());
    }
    it->idleUntil = CaptureDeadline(now, MaxLifetimeMs);
    auto input = it->view.context;
    input.text = text;
    input.cause = cause;
    input.speechOnly = !cause.empty() || hearer;
    if (hearer)
    {
        input.speakerBot = speaker->GetName();
        input.observations.push_back("The player who hears you is " + hearer->GetName() + ".");
    }
    // GR21: nobody spoke; the listener is who hears the bot.
    if (!cause.empty() && input.observations.size() > 1)
        input.observations[1] = "The player who hears you is " + speaker->GetName() + ".";
    if (std::string where = PlaceLine(origin, place); cause.empty() && !wake && !where.empty())
        input.observations.push_back(std::move(where));
    // Groups-3 GC20: a person's line while the bot's wish waits for its word: words alone move nothing
    if (cause.empty() && !hearer && !wake && bot->GetGroup() && speaker->GetGroup() == bot->GetGroup())
        if (auto const told = CompanyWishes::Board::Instance().TellOf(bot->GetGUID().GetRawValue());
            told && CompanyRules::WaitsForWord(told->wish))
            input.observations.push_back(BridgeTexts::Asked::OPEN);
    input.directAddress = addressed;
    input.routeReason = routeReason;
    // J6e-c: a chain starts at the player's line; a wake carries its watch's origin, depth and condition.
    input.originUnixMs = wake ? wake->originUnixMs : now.unixMs;
    if (wake)
    {
        input.wakeCondition = WatchConditionName(wake->condition);
        input.wakeWatchId = wake->id;
        input.wakeDepth = wake->depth;
    }
    input.memory = it->memory;
    // DS.14/J5f: the bot's own state, read fresh for every request and kept out of the capture, so a change (health,
    // position) never renews a binding or a cached prompt prefix.
    BridgeBotStateFacts(bot, speaker, input);
    BridgeFactsAndTraits(bot, input);  // LC10: the same rule for the lasting facts and the trait words.
    OllamaChatRequest request;
    request.botGuid = bot->GetGUID().GetRawValue();
    request.targetGuid = speaker->GetGUID().GetRawValue();
    request.botName = bot->GetName();
    request.source = source;
    request.scopeKey = scopeKey;
    request.directAddress = addressed;
    request.announcement = announcement;
    if (chain)
        request.chain = *chain;
    WorldScope const scope = it->view.guard.scope;
    // GR28a: after every refusal above, so a place is taken only for a request about to be submitted.
    if (!g_lineCeiling.Take(now.steadyMs, g_GlobalMessagesPerMinute))
    {
        if (refused)
            *refused = Refused::Ceiling;
        return false;
    }
    bool const submitted = OllamaDispatch_SubmitBridge(std::move(request), scope, std::move(input), it->view.guard,
                                                       OllamaStarters::TURN_LIFE_MS);
    if (submitted && opened)
        *opened = scope;
    return submitted;
}

// GR21, world thread only: each listener's mark, and the scopes of the cause turns not yet answered.
OllamaStarters::Reader g_starterReader;
OllamaChains::Talk g_talk{g_starterReader.Said()};  // LC29c: bots answering each other; one budget with the starters.
std::vector<OllamaBridge::WorldScope> g_causeTurns;
// LC28b: the scopes of persons' lines not yet answered, by the module's conversation scope key
std::vector<std::pair<std::string, OllamaBridge::WorldScope>> g_personLines;
OllamaRouter::Waiting g_routedLines;  // LC25b: those before them, while the router decides who answers

void ForgetAnsweredLines(OllamaBridge::Clock now)
{
    std::erase_if(g_personLines,
                  [now](auto const& line) { return !OllamaDispatch_BridgeWorld().PendingFor(line.second, now); });
}

ChatChannelSourceLocal StarterSource(StarterRules::Scope where)
{
    switch (where)
    {
        case StarterRules::Scope::Party:
            return SRC_PARTY_LOCAL;
        case StarterRules::Scope::Whisper:
            return SRC_WHISPER_LOCAL;
        case StarterRules::Scope::Yell:
            return SRC_YELL_LOCAL;
        case StarterRules::Scope::Guild:
            return SRC_GUILD_LOCAL;
        default:
            return SRC_SAY_LOCAL;
    }
}

// The clock StarterMgr stamps its entries with
uint64_t StarterNowMs()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// GR28b: a wish or suggestion is announced only while the bot's wish of that kind is still said (not held,
// answered, gone or already going); an ask, an answer and a dungeon party's plain lines always
bool StarterStillTrue(StarterRules::Entry const& entry)
{
    if (entry.StarterKind != StarterRules::Kind::Wish && entry.StarterKind != StarterRules::Kind::Suggest)
        return true;
    // Groups-3 GC13: what a dungeon party only says has no wish on the board
    if (BridgeTexts::Starters::DetailSentence const* own = BridgeTexts::Starters::SentenceOf(entry.Detail);
        own && !own->Asks)
        return true;

    // A player's raw guid is its counter, the board's member key
    std::optional<CompanyWishes::Board::Told> const told = CompanyWishes::Board::Instance().TellOf(entry.Bot);
    return told && told->wish.state == CompanyRules::WishState::Said &&
           entry.Detail == CompanyRules::WishKindWord(told->wish.kind);
}

void ForgetAnsweredTurns()
{
    auto const now = OllamaBridge::Now();
    std::erase_if(g_causeTurns, [now](OllamaBridge::WorldScope const& scope)
                  { return !OllamaDispatch_BridgeWorld().PendingFor(scope, now); });
    ForgetAnsweredLines(now);
}

// A player's raw guid is its counter (HighGuid::Player is 0), the starters' bot id
bool CauseBusy(uint32_t bot)
{
    return std::any_of(g_causeTurns.begin(), g_causeTurns.end(),
                       [bot](OllamaBridge::WorldScope const& scope) { return scope.botGuid == bot; });
}

// Whether a person's line in the scope waits for its answer, or for the router's
bool PersonWaits(std::string const& key)
{
    return g_routedLines.Has(key) || std::any_of(g_personLines.begin(), g_personLines.end(),
                                                 [&key](auto const& line) { return line.first == key; });
}

bool WaitsNow(std::string const& key)
{
    ForgetAnsweredLines(OllamaBridge::Now());
    return PersonWaits(key);
}

// LC29c: where bots answer each other. A whisper is private; guild and channel lines have no hearer to check
bool BotsTalkIn(ChatChannelSourceLocal source)
{
    return source == SRC_SAY_LOCAL || source == SRC_YELL_LOCAL || source == SRC_PARTY_LOCAL;
}

// LC29c: whether the person hears what this bot says there now
bool PersonHears(uint64_t hearerGuid, Player* bot, ChatChannelSourceLocal source)
{
    Player* hearer = ObjectAccessor::FindConnectedPlayer(ObjectGuid(hearerGuid));
    if (!bot || !bot->IsInWorld() || !BridgeHuman(hearer))
        return false;

    if (source == SRC_PARTY_LOCAL)
        return bot->GetGroup() && hearer->GetGroup() == bot->GetGroup();

    return BridgeVisible(bot, hearer, source == SRC_YELL_LOCAL ? g_YellDistance : g_SayDistance);
}

// The lab cases and the watchlist read this line. bot: whose line went unanswered, or who was not to answer
void LogChainStop(OllamaChains::Stop stop, Player* bot)
{
    LOG_INFO("module.ollamachat", "Bridge chain stopped: {} ({})", OllamaChains::Word(stop),
             bot ? bot->GetName() : std::string("a bot gone"));
}

// LC29c: asks the router whether a bot answers the chain's last line, which the speaker just said (text). Also with one
// other bot about: an answer is owed to a person only
void AskWhoAnswers(OllamaChains::Chain chain, Player* speaker, uint64_t hearerGuid, ChatChannelSourceLocal source,
                   std::string const& text)
{
    using OllamaChains::Stop;
    if (Stop const stop = g_talk.Route(chain, PersonHears(hearerGuid, speaker, source), WaitsNow(chain.scope),
                                       g_MaxChainDepth, StarterNowMs());
        stop != Stop::None)
    {
        LogChainStop(stop, speaker);
        return;
    }

    std::vector<OllamaRouter::Listener> candidates;
    for (Player* bot : BotsWhoHear(speaker, source))
        candidates.push_back(ReadCandidate(bot, speaker));

    OllamaRouter::Ask ask;
    ask.listeners = ReadListeners(speaker, source, text, std::move(candidates), {}, hearerGuid);
    if (ask.listeners.empty())
        return;

    if (g_lineCeiling.Full(OllamaBridge::Now().steadyMs, g_GlobalMessagesPerMinute))
    {
        Governor_NoteRateBlocked();
        return;
    }

    uint64_t const speakerGuid = speaker->GetGUID().GetRawValue();
    ask.where = source == SRC_PARTY_LOCAL ? OllamaRouter::Where::Party : OllamaRouter::Where::Nearby;
    ask.kind = OllamaRouter::EventKind::BotLine;
    ask.controllerGuid = hearerGuid;
    ask.speakerGuid = speakerGuid;
    ask.speakerName = speaker->GetName();
    ask.text = text;
    auto const done =
        [chain = std::move(chain), speakerGuid, hearerGuid, source, text](std::vector<OllamaRouter::Pick> const& picks)
    {
        if (picks.empty())
            return;

        uint64_t const botGuid = picks.front().guid;
        Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(botGuid));
        auto const open = [&]
        {
            return BridgeBotLine(bot, ObjectAccessor::FindConnectedPlayer(ObjectGuid(speakerGuid)),
                                 ObjectAccessor::FindConnectedPlayer(ObjectGuid(hearerGuid)), source, text, chain);
        };
        Stop const stop = g_talk.Answer(chain, static_cast<uint32_t>(botGuid), PersonHears(hearerGuid, bot, source),
                                        WaitsNow(chain.scope), g_MaxChainDepth, StarterNowMs(), open);
        if (stop != Stop::None)
            LogChainStop(stop, bot);
    };
    OllamaDispatch_Route(std::move(ask), done);
}

OllamaStarters::Opening OpenStarter(Player* listener, OllamaStarters::Turn const& turn)
{
    using OllamaStarters::Opening;
    Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(static_cast<uint64_t>(turn.bot)));
    if (!listener || !bot || bot == listener)
        return Opening::Refused;

    OllamaBridge::WorldScope scope;
    Refused refused = Refused::No;
    if (!BridgeOpen(bot, listener, StarterSource(turn.where), std::string(), turn.cause, false, turn.scopeKey, nullptr,
                    &scope, &refused, OllamaStarters::Announces(turn.entry.StarterKind)))
    {
        if (refused == Refused::No)
            return Opening::Refused;

        if (refused != Refused::Ceiling)
            return Opening::Later;

        if (!turn.ceiled)
            Governor_NoteRateBlocked();
        return Opening::Ceiling;
    }

    g_causeTurns.push_back(std::move(scope));
    return Opening::Opened;
}

static_assert(OllamaStarters::GATHER_BOTS == OllamaRouter::MaxListeners, "every bot the cause is offered to is asked");

// LC28b: which of the bots that noticed the same thing says it (LC.1). The turns of bots that could not speak to the
// listener are dropped; false: not asked, the one left needs no question
bool AskWhoSpeaks(Player* listener, uint64_t id, std::vector<OllamaStarters::Turn>& turns)
{
    if (g_lineCeiling.Full(OllamaBridge::Now().steadyMs, g_GlobalMessagesPerMinute))
    {
        Governor_NoteRateBlocked();
        turns.clear();
        return false;
    }

    OllamaRouter::Ask ask;
    std::erase_if(turns,
                  [listener, &ask](OllamaStarters::Turn const& turn)
                  {
                      Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(static_cast<uint64_t>(turn.bot)));
                      if (!bot || bot == listener)
                          return true;

                      OllamaRouter::Listener candidate = ReadCandidate(bot, listener);
                      if (!ReadListener(bot, listener, StarterSource(turn.where), {}, candidate))
                          return true;

                      ask.listeners.push_back(std::move(candidate));
                      return false;
                  });
    if (turns.size() < 2)
        return false;

    uint64_t const listenerGuid = listener->GetGUID().GetRawValue();
    std::size_t const count = turns.size();
    ask.where = OllamaRouter::Where::Nearby;
    ask.kind = OllamaRouter::EventKind::Starter;
    // Nobody spoke: the router's words for a starter name no speaker, the wire wants one
    ask.controllerGuid = ask.speakerGuid = listenerGuid;
    ask.speakerName = listener->GetName();
    ask.text = turns.front().cause;
    auto const done = [id, listenerGuid, count](std::vector<OllamaRouter::Pick> const& picks)
    {
        ForgetAnsweredTurns();
        Player* listener = ObjectAccessor::FindConnectedPlayer(ObjectGuid(listenerGuid));
        std::string_view const outcome = g_starterReader.Answer(
            id, picks.empty() ? 0 : static_cast<uint32_t>(picks.front().guid), StarterNowMs(),
            static_cast<uint32_t>(g_causeTurns.size()), g_StarterTurns, CauseBusy, PersonWaits,
            [listener](OllamaStarters::Turn const& turn) { return OpenStarter(listener, turn); });
        LOG_INFO("module.ollamachat", "Bridge starter route for {}: {} bots asked, {}",
                 listener ? listener->GetName() : std::string("a player gone"), count, outcome);
    };
    if (OllamaDispatch_Route(std::move(ask), done))
        return true;

    turns.clear();
    return false;
}
}  // namespace

bool BridgeSubmit(Player* bot, Player* speaker, ChatChannelSourceLocal source, std::string const& text, bool addressed,
                  std::string const& scopeKey, OllamaBridge::Watch const* wake, std::string const& routeReason,
                  OllamaBridge::ChannelPlace const& place)
{
    OllamaBridge::WorldScope scope;
    Refused refused = Refused::No;
    if (!BridgeOpen(bot, speaker, source, text, std::string(), addressed, scopeKey, wake, &scope, &refused, false,
                    nullptr, routeReason, place))
    {
        if (refused == Refused::Ceiling)
            Governor_NoteRateBlocked();
        return false;
    }

    if (!wake)
    {
        ForgetAnsweredLines(OllamaBridge::Now());
        g_personLines.emplace_back(scopeKey, std::move(scope));
    }
    return true;
}

void BridgeHeard(Player* speaker, ChatChannelSourceLocal source, uint32_t language, std::string const& text,
                 std::vector<Player*> const& bots, OllamaBridge::ChannelPlace const& place)
{
    using OllamaBridge::DispatchSource;
    using OllamaRouter::Where;
    // Also when no bot can answer: what bots were saying to each other there ends.
    std::string const scopeKey = BridgeWakeScopeKey(speaker, source, place);
    g_talk.Person(scopeKey, StarterNowMs());
    DispatchSource const origin = OriginOf(source);
    bool const isFar = origin == DispatchSource::Guild || origin == DispatchSource::Channel;
    Where const where = source == SRC_WHISPER_LOCAL                       ? Where::Whisper
                        : source == SRC_PARTY_LOCAL                       ? Where::Party
                        : isFar || origin == DispatchSource::Battleground ? Where::Channel
                                                                          : Where::Nearby;
    std::vector<Player*> reached = origin == DispatchSource::Guild ? GuildHearers(speaker, text, place) : bots;
    // A channel's members are never walked: beside the bots around, those the speaker talked with lately.
    if (origin == DispatchSource::Channel)
        for (BridgeBinding const& binding : g_bridgeBindings)
        {
            OllamaBridge::DispatchGuard const& guard = binding.view.guard;
            Player* bot = guard.speakerGuid == speaker->GetGUID().GetRawValue()
                              ? ObjectAccessor::FindConnectedPlayer(ObjectGuid(guard.scope.botGuid))
                              : nullptr;
            if (bot && std::find(reached.begin(), reached.end(), bot) == reached.end())
                reached.push_back(bot);
        }
    std::vector<OllamaRouter::Listener> candidates;
    for (Player* bot : reached)
        if (Hears(bot, speaker, origin, language, place))
            candidates.push_back(ReadCandidate(bot, speaker));

    std::vector<OllamaRouter::Listener> listeners = ReadListeners(speaker, source, text, std::move(candidates), place);
    OllamaRouter::Choice const choice = OllamaRouter::Choose(where, text, listeners);
    if (choice.direct)
    {
        if (Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(choice.direct)))
            BridgeSubmit(bot, speaker, source, text, true, scopeKey, nullptr, {}, place);
        return;
    }
    if (!choice.route)
        return;

    // The router is a model too: at the ceiling its answer could not be used, so it is not asked. A question takes no
    // place of its own.
    if (g_lineCeiling.Full(OllamaBridge::Now().steadyMs, g_GlobalMessagesPerMinute))
    {
        Governor_NoteRateBlocked();
        return;
    }

    uint64_t const speakerGuid = speaker->GetGUID().GetRawValue();
    OllamaRouter::Ask ask;
    ask.where = where;
    ask.controllerGuid = ask.speakerGuid = speakerGuid;
    ask.speakerName = speaker->GetName();
    ask.text = text;
    ask.listeners = std::move(listeners);
    uint64_t const waiting = g_routedLines.Add(scopeKey);
    auto const done =
        [waiting, speakerGuid, source, text, scopeKey, place](std::vector<OllamaRouter::Pick> const& picks)
    {
        g_routedLines.Done(waiting);
        for (OllamaRouter::Pick const& pick : picks)
        {
            Player* speaker = ObjectAccessor::FindConnectedPlayer(ObjectGuid(speakerGuid));
            Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(pick.guid));
            if (speaker && bot)
                BridgeSubmit(bot, speaker, source, text, pick.reason == OllamaRouter::Addressed, scopeKey, nullptr,
                             pick.reason, place);
        }
    };
    if (!OllamaDispatch_Route(std::move(ask), done))
        g_routedLines.Done(waiting);
}

bool BridgeBotLine(Player* bot, Player* speaker, Player* hearer, ChatChannelSourceLocal source, std::string const& text,
                   OllamaChains::Chain const& chain)
{
    if (!bot || !speaker || !hearer)
        return false;

    Refused refused = Refused::No;
    bool const submitted = BridgeOpen(bot, speaker, source, text, std::string(), false, chain.scope, nullptr, nullptr,
                                      &refused, false, hearer, {}, {}, &chain);
    if (refused == Refused::Ceiling)
        Governor_NoteRateBlocked();
    return submitted;
}

bool OllamaChat_BridgeMaySay(OllamaChatRequest const& request)
{
    using OllamaChains::Stop;
    if (!request.chain)
        return true;

    Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(request.botGuid));
    Stop const stop = g_talk.Say(*request.chain, static_cast<uint32_t>(request.botGuid),
                                 PersonHears(request.bridgeGuard.hearerGuid, bot, request.source),
                                 WaitsNow(request.chain->scope), g_MaxChainDepth, StarterNowMs());
    if (stop == Stop::None)
        return true;

    LogChainStop(stop, bot);
    return false;
}

void OllamaChat_BridgeWentOut(OllamaChatRequest const& request, std::string const& said)
{
    uint32_t const bot = static_cast<uint32_t>(request.botGuid);
    uint64_t const nowMs = StarterNowMs();
    OllamaChains::Chain chain;
    if (request.chain)
    {
        chain = *request.chain;
        g_talk.Said(chain, bot, nowMs);
    }
    else
    {
        // Everywhere, also where no bot answers: a starter's place in the budget counts from here
        bool const chatter = !request.bridgeTicket.request.input.cause.empty() && !request.announcement;
        chain = g_talk.Began(request.scopeKey, bot, chatter, nowMs);
    }

    // An announcement asks or tells the person, so no bot answers it
    Player* speaker = ObjectAccessor::FindConnectedPlayer(ObjectGuid(request.botGuid));
    if (!speaker || request.announcement || !BotsTalkIn(request.source))
        return;

    OllamaBridge::DispatchGuard const& guard = request.bridgeGuard;
    AskWhoAnswers(std::move(chain), speaker, guard.hearerGuid ? guard.hearerGuid : guard.speakerGuid, request.source,
                  said);
}

std::size_t OllamaChat_BridgeLinesLastMinute() { return g_lineCeiling.LastMinute(OllamaBridge::Now().steadyMs); }

void OllamaChat_BridgeStarters()
{
    StarterMgr const& starters = StarterMgr::Instance();
    if (!OllamaStarters::ShouldRead(g_Enable, !OllamaDispatch_BridgeWorld().Selected().epoch.empty(),
                                    starters.Online()))
        return;

    ForgetAnsweredTurns();
    std::vector<ObjectGuid> listeners = starters.Listeners();
    std::vector<uint64_t> online;
    for (ObjectGuid const& guid : listeners)
        online.push_back(guid.GetRawValue());
    g_starterReader.Retain(online);
    // A waiting announcement comes before anyone's new chatter
    std::stable_partition(listeners.begin(), listeners.end(),
                          [](ObjectGuid const& guid) { return g_starterReader.Waits(guid.GetRawValue()) != 0; });
    uint64_t const nowMs = StarterNowMs();
    for (ObjectGuid const& guid : listeners)
    {
        std::vector<StarterRules::Entry> const entries = starters.Since(guid, g_starterReader.Mark(guid.GetRawValue()));
        if (entries.empty() && !g_starterReader.Waits(guid.GetRawValue()) &&
            !g_starterReader.Gathering(guid.GetRawValue()))
            continue;

        // Checked before the reader takes anything: a listener that is no human consumes nothing
        Player* listener = ObjectAccessor::FindConnectedPlayer(guid);
        if (!BridgeHuman(listener))
            continue;

        auto const scopeKey = [listener](StarterRules::Scope where)
        { return BridgeWakeScopeKey(listener, StarterSource(where)); };
        OllamaStarters::Pass const pass = g_starterReader.Take(
            guid.GetRawValue(), entries, nowMs, static_cast<uint32_t>(g_causeTurns.size()), g_StarterTurns, CauseBusy,
            StarterStillTrue, scopeKey, PersonWaits, [listener](OllamaStarters::Turn const& turn)
            { return OpenStarter(listener, turn); }, [listener](uint64_t id, std::vector<OllamaStarters::Turn>& turns)
            { return AskWhoSpeaks(listener, id, turns); });
        for (StarterRules::Entry const& entry : pass.unheard)
            if (Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(static_cast<uint64_t>(entry.Bot))))
                EventLog::Emit(bot, EventLog::EventType::StarterDrop, "unheard", entry.Salience,
                               static_cast<int64_t>(entry.StarterKind));
        // A pass that only looked at waiting announcements and gathering chatter again says nothing
        if (!entries.empty() || !pass.turns.empty() || !pass.unheard.empty() || pass.settled)
            LOG_INFO("module.ollamachat",
                     "Bridge starters for {}: {} read, {} opened, {} stale, {} busy, {} capped, {} grouped, "
                     "{} over budget, {} behind a waiting line, {} gathering, {} asked, {} waiting, {} unheard",
                     listener->GetName(), entries.size(), pass.turns.size(), pass.stale, pass.busy, pass.capped,
                     pass.grouped, pass.budgeted, pass.behind, pass.held, pass.asked, pass.waiting,
                     pass.unheard.size());
    }
}

OllamaBridge::QueryWorldSource& OllamaChat_BridgeQuerySource()
{
    static BridgeQuerySource source;
    return source;
}

void OllamaChat_BridgeReset()
{
    g_bridgeBindings.clear();
    g_routedLines.Clear();  // Their questions are dropped with the bridge and never answered.
    g_starterReader.ForgetQuestions();
}

void OllamaChat_BridgeRefresh()
{
    using namespace OllamaBridge;
    auto const now = Now();
    OllamaDispatch_BridgeWorld().Expire(now);
    for (auto it = g_bridgeBindings.begin(); it != g_bridgeBindings.end();)
    {
        // Every tick: the world generation, the lifetime and the scope's liveness (cheap). LCB3c: the game capture
        // only when the binding's heartbeat is due.
        bool keep = it->generation == OllamaDispatch_BridgeWorld().Generation() && !Expired(it->idleUntil, now);
        if (keep && Expired(it->heartbeat, now))
        {
            // An answer under way waits for people who are away, and needs its scope alive.
            CaptureMiss miss;
            keep = BridgeRenew(*it, now, miss) ||
                   (miss.away && OllamaDispatch_BridgeWorld().PendingFor(it->view.guard.scope, now));
        }
        if (keep && OllamaDispatch_BridgeWorld().ObserveScope(it->view.guard.scope, now))
            ++it;
        else
        {
            auto const index = it - g_bridgeBindings.begin();
            BridgeErase(it);
            it = g_bridgeBindings.begin() + index;
        }
    }
}

bool OllamaChat_BridgeObserve(OllamaBridge::WorldTicket const& ticket, OllamaBridge::DispatchGuard& guard,
                              OllamaBridge::CaptureMiss& miss)
{
    auto const it = BridgeObserveFresh(ticket, miss);
    if (it == g_bridgeBindings.end())
        return false;
    // Equality was established from fresh GUID resolution; revisions cannot be resurrected by matching values later.
    guard = it->view.guard;
    return true;
}

void OllamaChat_BridgeRemember(OllamaBridge::WorldTicket const& ticket, std::string const& reply)
{
    if (!ticket.request.input.wakeCondition.empty())
        return;  // J6e-c: a wake is no exchange with the speaker; the earlier exchange stays remembered.
    if (!OllamaDispatch_BridgeWorld().Current(ticket, OllamaBridge::Now()))
        return;
    for (auto& binding : g_bridgeBindings)
        if (binding.generation == ticket.generation && binding.view.guard.scope == ticket.scope)
        {
            // The delivery's due capture has just refreshed this binding (CN4b): no capture of its own.
            auto const source = binding.view.guard.source;
            if (source != OllamaBridge::DispatchSource::Whisper && source != OllamaBridge::DispatchSource::Party)
                return;
            // Only successfully delivered Bridge exchanges, never legacy/condensed/private-history imports.
            // At most one exchange; if two maximum-size messages exceed 8 KiB, retain the human statement alone.
            binding.memory = ticket.request.input.cause.empty()
                                 ? "Earlier the same speaker said: " + ticket.request.input.text
                                 : "Earlier you noticed: " + ticket.request.input.cause;
            if (reply.empty())  // DS.14: an action-only answer, remembered as one and never as quoted speech.
                binding.memory += "\nYou answered without words.";
            else if (binding.memory.size() + reply.size() + 16 <= 8192)
                binding.memory += "\nYou replied: " + reply;
            return;
        }
}
OllamaBridge::WakeOutcome OllamaChat_BridgeWake(OllamaBridge::Watch const& watch)
{
    using namespace OllamaBridge;
    ChatChannelSourceLocal source = SRC_WHISPER_LOCAL;
    switch (watch.source)
    {
        case DispatchSource::Whisper:
            break;
        case DispatchSource::Party:
            source = SRC_PARTY_LOCAL;
            break;
        case DispatchSource::Say:
            source = SRC_SAY_LOCAL;
            break;
        case DispatchSource::Yell:
            source = SRC_YELL_LOCAL;
            break;
        case DispatchSource::Guild:
            source = SRC_GUILD_LOCAL;
            break;
        case DispatchSource::Channel:
            source = SRC_GENERAL_LOCAL;
            break;
        case DispatchSource::Battleground:
            source = SRC_BATTLEGROUND_LOCAL;
            break;
        default:
            return WakeOutcome::Refused;
    }
    Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(watch.botGuid));
    Player* partner = ObjectAccessor::FindConnectedPlayer(ObjectGuid(watch.partnerGuid));
    if (!bot || !partner || !bot->IsInWorld() || !partner->IsInWorld())
        return WakeOutcome::Refused;
    // Asked before the capture: a watch that waits for a minute is tried at every scan. Counted once.
    if (g_lineCeiling.Full(Now().steadyMs, g_GlobalMessagesPerMinute))
    {
        if (!watch.ceiled)
            Governor_NoteRateBlocked();
        return WakeOutcome::NoMinute;
    }
    // One generation like the partner's line: fixed in-world text, not addressed (a failure stays silent), 30 s.
    return BridgeSubmit(bot, partner, source, WakeText(watch.condition), false,
                        BridgeWakeScopeKey(partner, source, watch.place), &watch, {}, watch.place)
               ? WakeOutcome::Opened
               : WakeOutcome::Refused;
}
