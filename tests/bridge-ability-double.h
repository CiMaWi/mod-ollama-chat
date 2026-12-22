// LC3: a double of the ability index the game adapter installs from mod-playerbots' table (handler.cpp's
// BridgeAbilityIndex): three acts with every part filled, each keyed by its playerbots Intent value, and the fourteen
// topics in BotStateTopic order. A standalone selftest installs it before it parses a command or a topic.
#ifndef MOD_OLLAMA_CHAT_TESTS_BRIDGE_ABILITY_DOUBLE_H
#define MOD_OLLAMA_CHAT_TESTS_BRIDGE_ABILITY_DOUBLE_H

#include <iterator>

#include "mod-ollama-chat_bridge_channel.h"

inline OllamaBridge::AbilityIndex TestAbilityIndex()
{
    using namespace OllamaBridge;
    using PlayerbotBridge::BotStateTopic;
    using PlayerbotBridge::OrderField;
    AbilityIndex index;
    index.hash = 0x0a1b2c3d4e5f6071ULL;  // A leading zero digit: the wire keeps all sixteen.
    index.version = 1;
    index.maxSteps = 3;
    std::vector<AbilityRefusal> const common = {{"battleground", "You are in a battleground, where this cannot be done."},
                                                {"travelling", "You are in flight; this cannot be done until you land."},
                                                {"dead", "You are dead."}};
    auto const with = [&common](std::vector<AbilityRefusal> own)
    {
        own.insert(own.begin(), common.begin(), common.end());
        return own;
    };
    index.rows.push_back({.topic = false,
                          .code = static_cast<uint8_t>(PlayerbotBridge::Intent::Follow),
                          .name = "follow",
                          .sentence = "Follow the person you are talking to.",
                          .params = {},
                          .refusals = with({{"not_with_you", "The one who asked is not the one you follow."},
                                            {"too_far", "The one who asked is too far away."}}),
                          .effect = "movement",
                          .done = "holds",
                          .state = "following you",
                          .event = "BridgeAct",
                          .limit = 0});
    index.rows.push_back({.topic = false,
                          .code = static_cast<uint8_t>(PlayerbotBridge::Intent::Mark),
                          .name = "mark",
                          .sentence = "Put a raid icon on a unit you can see.",
                          .params = {{"target", "unit", "The unit to mark, by name.", {}, OrderField::Target},
                                     {"icon",
                                      "choice",
                                      "The raid icon to put on it.",
                                      {"star", "circle", "diamond", "triangle", "moon", "square", "cross", "skull"},
                                      OrderField::Icon}},
                          .refusals = with({{"not_in_group", "The one who asked is not in your group."},
                                            {"unknown_name", "You know nothing by that name."}}),
                          .effect = "none",
                          .done = "at_once",
                          .state = "marking {target}",
                          .event = "BridgeAct",
                          .limit = 0});
    index.rows.push_back({.topic = false,
                          .code = static_cast<uint8_t>(PlayerbotBridge::Intent::GoTo),
                          .name = "go_to",
                          .sentence = "Travel to a place you know.",
                          .params = {{"place", "place", "A known place's name.", {}, OrderField::PlaceName}},
                          .refusals = with({{"unknown_place", "You do not know that place."}}),
                          .effect = "none",
                          .done = "goal_ends",
                          .state = "travelling to {place}",
                          .event = "BridgeAct",
                          .limit = 0});
    struct Topic
    {
        char const* name;
        std::size_t limit;
    };
    Topic const topics[] = {{"inventory", 40},  {"quests", 40}, {"cooldowns", 40}, {"strategies", 40},
                            {"spells", 40},     {"plan", 8},    {"options", 5},    {"route", 12},
                            {"quest_plan", 12}, {"bags", 6},    {"places", 24}, {"history", 24},
                            {"lately", 12},     {"known", 12}};
    for (std::size_t value = 0; value < std::size(topics); ++value)
    {
        AbilityRow row{.topic = true,
                       .code = static_cast<uint8_t>(value),
                       .name = topics[value].name,
                       .sentence = std::string("Your ") + topics[value].name + ".",
                       .params = {},
                       .refusals = {},
                       .effect = "none",
                       .done = "at_once",
                       .state = "",
                       .event = "",
                       .limit = topics[value].limit};
        if (static_cast<BotStateTopic>(value) == BotStateTopic::Route)
            row.params.push_back({"place", "place", "A known place's name.", {}, OrderField::PlaceName});
        index.rows.push_back(std::move(row));
    }
    return index;
}

// LC3b: the double with the acts a stepped command needs for every parameter form, inserted after go_to (rows 3-8;
// the topics follow from row 9): stay, quest, meet_at, formation, focus_healing, attack.
// TestAbilityIndex stays as it is: the selftests pin its seventeen rows by position.
inline OllamaBridge::AbilityIndex TestStepAbilityIndex()
{
    using namespace OllamaBridge;
    using PlayerbotBridge::BotStateTopic;
    using PlayerbotBridge::OrderField;
    auto index = TestAbilityIndex();
    auto const act = [](PlayerbotBridge::Intent intent, char const* name, std::vector<AbilityParam> params)
    {
        return AbilityRow{.topic = false,
                          .code = static_cast<uint8_t>(intent),
                          .name = name,
                          .sentence = std::string("Do ") + name + ".",
                          .params = std::move(params),
                          .refusals = {},
                          .effect = "none",
                          .done = "at_once",
                          .state = "",
                          .event = "BridgeAct",
                          .limit = 0};
    };
    AbilityRow const acts[] = {
        act(PlayerbotBridge::Intent::Stay, "stay", {}),
        act(PlayerbotBridge::Intent::Quest, "quest",
            {{"quest", "quest", "The quest, by its title.", {}, OrderField::QuestId}}),
        act(PlayerbotBridge::Intent::MeetAt, "meet_at",
            {{"place", "place", "Where to meet.", {}, OrderField::PlaceName}}),
        act(PlayerbotBridge::Intent::Formation, "formation",
            {{"shape", "choice", "The formation.", {"close", "spread", "line"}, OrderField::Shape}}),
        act(PlayerbotBridge::Intent::FocusHealing, "focus_healing",
            {{"target", "unit", "Whom to heal first.", {}, OrderField::Target}}),
        act(PlayerbotBridge::Intent::Attack, "attack",
            {{"target", "unit", "What to attack.", {}, OrderField::Target}}),
    };
    index.rows.insert(index.rows.begin() + 3, std::begin(acts), std::end(acts));
    return index;
}

// LC16c: the double with one act and one topic the module has no code for, as a row playerbots appends: cast_on
// (code 22, after go_to at row 3) takes an item, a spell, a count and a choice; deeds_of (BotStateTopic 14, the last
// row) takes a unit by name and answers in lines. The module has no verb, enum value or switch case for either.
constexpr uint8_t TestOpenAct = 22;
constexpr uint8_t TestOpenTopic = 14;

inline OllamaBridge::AbilityIndex TestOpenAbilityIndex()
{
    using namespace OllamaBridge;
    using PlayerbotBridge::BotStateTopic;
    using PlayerbotBridge::OrderField;
    auto index = TestAbilityIndex();
    index.rows.insert(index.rows.begin() + 3,
                      AbilityRow{.topic = false,
                                 .code = TestOpenAct,
                                 .name = "cast_on",
                                 .sentence = "Use an item and a spell a number of times, in a manner.",
                                 .params = {{"item", "item", "The item, by name.", {}, OrderField::ItemName},
                                            {"spell", "spell", "The spell, by name.", {}, OrderField::SpellName},
                                            {"times", "count", "How many times.", {}, OrderField::Count},
                                            {"manner", "choice", "How.", {"quietly", "loudly"}, OrderField::Choice}},
                                 .refusals = {{"no_such_item", "I carry nothing like that."}},
                                 .effect = "none",
                                 .done = "at_once",
                                 .state = "casting {spell}",
                                 .event = "BridgeAct",
                                 .limit = 0});
    index.rows.push_back({.topic = true,
                          .code = TestOpenTopic,
                          .name = "deeds_of",
                          .sentence = "What a person you know has done.",
                          .params = {{"name", "unit", "The person, by name.", {}, OrderField::Target}},
                          .refusals = {},
                          .effect = "none",
                          .done = "at_once",
                          .state = "",
                          .event = "",
                          .limit = 6});
    return index;
}

// Installs the double; false when the channel refused it.
inline bool InstallTestAbilities()
{
    OllamaBridge::SetAbilityIndex(TestAbilityIndex());
    return !OllamaBridge::Abilities().rows.empty();
}

#endif
