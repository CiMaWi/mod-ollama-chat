// LC25b: who reacts to a line. The rules of mod-ollama-chat_router.h and the `route` request's wire, no game types.
#include <algorithm>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>

#include "mod-ollama-chat_bridge.h"

using namespace OllamaRouter;
using nlohmann::json;

namespace
{
unsigned checks = 0;

void Check(bool condition, char const* message)
{
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}

Listener Bot(uint64_t guid, std::string name, float distance = 5.0f, int64_t spoken = 0)
{
    return {guid, std::move(name), "Dwarf", "Hunter", {"gruff"}, false, true, distance, spoken};
}

void ChoiceTests()
{
    std::vector<Listener> const one{Bot(1, "Aldric")};
    std::vector<Listener> const three{Bot(1, "Aldric"), Bot(2, "Bera"), Bot(3, "Cale")};
    Choice const nobody;
    Choice const ask{0, true};
    struct Row
    {
        Where where;
        char const* line;
        std::vector<Listener> const& listeners;
        Choice expected;
        char const* what;
    };
    Row const rows[] = {
        {Where::Whisper, "Got a minute?", one, {1, false}, "a whisper goes to its receiver"},
        {Where::Whisper, "Seen Bera?", one, {1, false}, "a whisper that names another still goes to its receiver"},
        {Where::Party, "Got a minute?", one, {1, false}, "the only listener gets the line"},
        {Where::Party, "Bera, come here", three, {2, false}, "a named listener gets the line"},
        {Where::Party, "bera and Aldric, come", three, {2, false}, "of two named, the one named first"},
        {Where::Party, "Aldric and Bera, come", three, {1, false}, "whatever the order of the list"},
        {Where::Party, "Can anyone heal?", three, ask, "a line to several goes to the router"},
        {Where::Party, "Where is Doran?", three, ask, "the name of nobody who listens names nobody"},
        {Where::Nearby, "CALE!", three, {3, false}, "a named bot nearby gets the line"},
        {Where::Nearby, "Nice weather.", three, ask, "a line to nobody in particular goes to the router"},
        {Where::Nearby, "Nice weather.", one, {1, false}, "the only one nearby gets it"},
        {Where::Nearby, "Nice weather.", {}, nobody, "nobody nearby, no reaction"},
        {Where::Party, "Hello?", {}, nobody, "no listener, no reaction"},
    };
    for (Row const& row : rows)
        Check(Choose(row.where, row.line, row.listeners) == row.expected, row.what);
}

void NameTests()
{
    auto const at = [](char const* line, char const* name) { return NameAt(line, name) != std::string_view::npos; };
    Check(at("Edrick?", "Edrick") && at("so, eDRICK", "Edrick") && at("(Edrick)", "Edrick"), "a whole word, any case");
    Check(!at("Edrickson is late", "Edrick") && !at("Medrick", "Edrick") && !at("Edrick2", "Edrick"),
          "a name inside a longer word is no naming");
    Check(at("Edrickson asked Edrick", "Edrick"), "a later whole word counts");
    Check(!at("Edrick\xC3\xA9", "Edrick") && !at("\xC3\xA9"
                                                 "drick",
                                                 "drick"),
          "a letter beyond ASCII continues a word");
    Check(at("Edrick\xE2\x80\xA6", "Edrick") &&
              at("\xE2\x80\x9C"
                 "Edrick\xE2\x80\x9D",
                 "Edrick") &&
              at("\xC2\xAB"
                 "Edrick\xC2\xBB",
                 "Edrick"),
          "typographic punctuation does not");
    Check(!at("", "Edrick") && !at("hello", ""), "empty line, empty name");
}

void BoundTests()
{
    std::vector<Listener> many;
    for (uint64_t i = 1; i <= 20; ++i)
        many.push_back(Bot(i, "Bot" + std::to_string(i), static_cast<float>(i)));
    many[18].lastSpokenMs = 100;
    many[19].lastSpokenMs = 200;
    Bound(many);
    Check(many.size() == MaxListeners && many[0].guid == 20 && many[1].guid == 19 && many[2].guid == 1 &&
              many.back().guid == 10,
          "the last spoken with first, then the nearest, at most twelve");

    std::vector<Listener> crowd{Bot(1, "Aldric", 1.0f), Bot(2, "Bera", 2.0f), Bot(3, "Cale", 9.0f, 100),
                                Bot(4, "Doran", 20.0f), Bot(5, "Edrick", 30.0f)};
    Rank("Edrick and Doran, over here!", crowd);
    std::vector<uint64_t> order;
    for (Listener const& listener : crowd)
        order.push_back(listener.guid);
    Check(order == std::vector<uint64_t>{5, 4, 3, 1, 2} && crowd[0].name == "Edrick",
          "a crowd is read from whom the line names, as it names them, then the last spoken with, then the nearest");
}

void WaitingTests()
{
    OllamaRouter::Waiting waiting;
    uint64_t const first = waiting.Add("Party#z7");
    uint64_t const second = waiting.Add("Party#z7");
    waiting.Add("Party#z8");
    waiting.Done(first);
    Check(waiting.Has("Party#z7") && waiting.Has("Party#z8"), "a scope waits until its last line is answered");
    waiting.Done(second);
    Check(!waiting.Has("Party#z7") && waiting.Has("Party#z8"), "and no longer; another scope still does");
    waiting.Clear();
    Check(!waiting.Has("Party#z8"), "nothing waits after a reset");
}

OllamaBridge::Settings Settings()
{
    return {"fixture-main", "fixture-a", "http://127.0.0.1:47800", "synthetic-not-a-real-link-token"};
}

constexpr OllamaBridge::Clock Start{1000000, 10000};

OllamaBridge::RouteRequest Request()
{
    OllamaBridge::RouteRequest request;
    request.epoch = "fixture-epoch-a";
    request.requestId = "fixture-epoch-a-r1";
    request.deadline = OllamaBridge::CaptureDeadline(Start, BudgetMs);
    request.ask = {Where::Party,
                   EventKind::Line,
                   9007199254740993ULL,
                   33,
                   "FixtureHuman",
                   "Can anyone hold the door?",
                   {Bot(1, "Aldric"), Bot(2, "Bera"), Bot(3, "Cale")}};
    return request;
}

json Answer(json react)
{
    return {{"version", 1},
            {"instance", "fixture-main"},
            {"provider", "fixture-a"},
            {"epoch", "fixture-epoch-a"},
            {"requestId", "fixture-epoch-a-r1"},
            {"deadlineUnixMs", Start.unixMs + BudgetMs},
            {"type", "route.result"},
            {"react", std::move(react)}};
}

void BuildTests()
{
    auto request = Request();
    request.ask.listeners[1].isBusy = true;
    request.ask.listeners[1].isNear = false;
    request.ask.listeners[1].traits = {std::string(65, 'x'), "very careful", "chatty", "third"};
    request.ask.listeners[2].traits.clear();
    std::string body;
    Check(OllamaBridge::BuildRoute(Settings(), request, Start, body), "a route is built");
    json const expected = {{"version", 1},
                           {"instance", "fixture-main"},
                           {"provider", "fixture-a"},
                           {"epoch", "fixture-epoch-a"},
                           {"requestId", "fixture-epoch-a-r1"},
                           {"deadlineUnixMs", 1006000},
                           {"type", "route"},
                           {"controllerGuid", "9007199254740993"},
                           {"input",
                            {{"scope", "party"},
                             {"event",
                              {{"kind", "line"},
                               {"speakerGuid", "33"},
                               {"speakerName", "FixtureHuman"},
                               {"text", "Can anyone hold the door?"}}},
                             {"listeners", json::array({{{"name", "Aldric"},
                                                         {"people", "Dwarf"},
                                                         {"calling", "Hunter"},
                                                         {"traits", json::array({"gruff"})},
                                                         {"busy", false},
                                                         {"near", true}},
                                                        {{"name", "Bera"},
                                                         {"people", "Dwarf"},
                                                         {"calling", "Hunter"},
                                                         {"traits", json::array({"very careful", "chatty"})},
                                                         {"busy", true},
                                                         {"near", false}},
                                                        {{"name", "Cale"},
                                                         {"people", "Dwarf"},
                                                         {"calling", "Hunter"},
                                                         {"traits", json::array()},
                                                         {"busy", false},
                                                         {"near", true}}})}}}};
    Check(json::parse(body) == expected, "the wire of bridge/game/README.md, field for field");
    struct Kind
    {
        Where where;
        EventKind kind;
        char const* scope;
        char const* word;
    };
    for (Kind const& row : {Kind{Where::Nearby, EventKind::Starter, "nearby", "starter"},
                            Kind{Where::Channel, EventKind::BotLine, "channel", "bot_line"}})
    {
        request.ask.where = row.where;
        request.ask.kind = row.kind;
        Check(OllamaBridge::BuildRoute(Settings(), request, Start, body) &&
                  json::parse(body)["input"]["scope"] == row.scope &&
                  json::parse(body)["input"]["event"]["kind"] == row.word,
              "every scope and event kind has its word");
    }
    auto const refused = [](auto change, char const* what)
    {
        auto bad = Request();
        change(bad);
        std::string out;
        Check(!OllamaBridge::BuildRoute(Settings(), bad, Start, out) && out.empty(), what);
    };
    refused([](auto& bad) { bad.ask.where = Where::Whisper; }, "a whisper is never routed");
    refused([](auto& bad) { bad.ask.listeners.clear(); }, "no listener");
    refused([](auto& bad) { bad.ask.listeners.resize(MaxListeners + 1, Bot(9, "Many")); }, "too many listeners");
    refused([](auto& bad) { bad.ask.listeners[0].people = " "; }, "a blank people");
    refused([](auto& bad) { bad.ask.text = "\xFF"; }, "a line that is not UTF-8");
    refused([](auto& bad) { bad.deadline = {Start.unixMs, Start.steadyMs}; }, "a spent budget");
}

void AnswerTests()
{
    auto const request = Request();
    auto const parse = [&](json const& answer)
    { return OllamaBridge::ParseRoute(Settings(), request, answer.dump(), Start); };
    auto const entry = [](char const* name, char const* reason) { return json{{"name", name}, {"reason", reason}}; };
    auto const good = parse(Answer({entry("Cale", "asked_group"), entry("Aldric", "overheard")}));
    Check(good.ok && good.picks == std::vector<Pick>{{3, "asked_group"}, {1, "overheard"}},
          "exactly the answer's bots, each with its reason");
    auto const none = parse(Answer(json::array()));
    Check(none.ok && none.picks.empty(), "none is an answer");
    json failure = Answer(json::array());
    failure.erase("react");
    failure["type"] = "failure";
    failure["code"] = "timeout";
    json other = Answer(json::array());
    other["requestId"] = "fixture-epoch-a-r2";
    json extra = Answer(json::array());
    extra["note"] = "x";
    // json::array: braces around one entry would be that entry, not a list of it
    for (json const& bad :
         {failure, other, extra, Answer("Cale"), Answer(json::array({entry("Doran", "addressed")})),
          Answer(json::array({entry("cale", "addressed")})), Answer(json::array({entry("Cale", "bored")})),
          Answer(json::array({entry("Cale", "addressed"), entry("Cale", "overheard")})),
          Answer(json::array({json{{"name", "Cale"}}})), json(7)})
    {
        auto const result = parse(bad);
        Check(!result.ok && result.picks.empty() && !result.error.empty(),
              "a failure or a malformed answer picks nobody");
    }
    auto const late = OllamaBridge::ParseRoute(Settings(), request, Answer(json::array()).dump(),
                                               {Start.unixMs + BudgetMs, Start.steadyMs + BudgetMs});
    Check(!late.ok, "an answer after the budget is a failure");
}

void PostTests()
{
    int64_t given = 0;
    auto const clock = [] { return Start; };
    auto const post = [&](OllamaHttpResult http)
    {
        return OllamaBridge::Route(Settings(), Request(), clock,
                                   [&](OllamaBridge::Settings const&, std::string const&, int64_t remainingMs)
                                   {
                                       given = remainingMs;
                                       return http;
                                   });
    };
    OllamaHttpResult http;
    http.status = 200;
    http.error.clear();
    http.body = Answer(json::array({{{"name", "Bera"}, {"reason", "open_invitation"}}})).dump();
    auto const result = post(http);
    Check(result.ok && result.picks == std::vector<Pick>{{2, "open_invitation"}} && given == BudgetMs,
          "one post with the whole budget");
    http.error = "bridge_transport_timeout";
    Check(!post(http).ok && post(http).error == "bridge_unavailable", "a transport timeout is a failure");
    auto const thrown = OllamaBridge::Route(
        Settings(), Request(), clock, [](OllamaBridge::Settings const&, std::string const&, int64_t) -> OllamaHttpResult
        { throw std::runtime_error("synthetic"); });
    Check(!thrown.ok && thrown.error == "bridge_unavailable", "a thrown transport error is a failure");
}

void ReasonTests()
{
    OllamaBridge::Request request;
    request.epoch = "fixture-epoch-a";
    request.requestId = "generation-1";
    request.deadline = OllamaBridge::CaptureDeadline(Start, 10000);
    request.controllerGuid = request.input.speakerGuid = 33;
    request.botGuid = 11;
    request.input.channel = "party";
    request.input.text = "Can anyone hold the door?";
    std::string plain;
    std::string body;
    Check(
        OllamaBridge::Build(Settings(), request, Start, plain) && !json::parse(plain)["input"].contains("routeReason"),
        "a direct turn carries no reason");
    for (std::string_view const reason : Reasons)
    {
        request.input.routeReason = reason;
        Check(OllamaBridge::Build(Settings(), request, Start, body), "a routed turn is built");
        json routed = json::parse(body);
        Check(routed["input"]["routeReason"] == std::string(reason), "it carries the router's reason");
        routed["input"].erase("routeReason");
        Check(routed.dump() == plain, "and is otherwise the direct turn");
    }
    request.input.wakeCondition = "combat_end";
    Check(!OllamaBridge::Build(Settings(), request, Start, body), "never on a wake");
    request.input.wakeCondition.clear();
    request.input.routeReason = "bored";
    Check(!OllamaBridge::Build(Settings(), request, Start, body), "no word of its own");
}

// VB20b: the one bot of a side that answers a line in battleground chat
void SideTests()
{
    struct State
    {
        bool isAlive = true;
        bool isBusy = false;
    };
    struct Row
    {
        char const* line;
        State aldric, bera, cale;  // The nearest last
        uint64_t first;
        char const* what;
    };
    State const free{}, dead{false, false}, fights{true, true};
    Row const rows[] = {
        {"To the mill!", free, free, free, 3, "the nearest answers"},
        {"Aldric, to the mill!", free, free, free, 1, "a named one before the nearest"},
        {"Bera and Aldric, to the mill!", dead, fights, free, 2, "the one named first, even in a fight"},
        {"To the mill!", free, free, dead, 2, "the nearest is dead"},
        {"To the mill!", free, dead, fights, 1, "the nearest free one"},
        {"To the mill!", fights, dead, fights, 3, "nobody is free: the nearest"},
        {"Doran, to the mill!", free, free, free, 3, "the name of nobody here names nobody"},
    };
    for (Row const& row : rows)
    {
        // Spoken with lately, the far one still does not come first
        std::vector<Listener> side{Bot(1, "Aldric", 300.0f, 9000), Bot(2, "Bera", 200.0f), Bot(3, "Cale", 100.0f)};
        State const states[] = {row.aldric, row.bera, row.cale};
        for (std::size_t i = 0; i < side.size(); ++i)
        {
            side[i].isAlive = states[i].isAlive;
            side[i].isBusy = states[i].isBusy;
        }
        RankSide(row.line, side);
        Check(side.front().guid == row.first && side.size() == 3, row.what);
    }
}

void MemberTests()
{
    std::vector<Member> members;
    for (uint64_t i = 1; i <= 40; ++i)
        members.push_back({i, "Bot" + std::to_string(i), 0, static_cast<uint32_t>(100 - i), true});
    members[29].score = 5;
    members[30].score = 9;
    std::vector<uint64_t> picked = PickMembers("Bot7, are you there?", members);
    Check(picked.size() == MaxListeners && picked[0] == 7 && picked[1] == 31 && picked[2] == 30 && picked[3] == 40,
          "40 members give twelve: the named, then who knows the speaker best, then the draw");
    members[6].mayListen = false;
    picked = PickMembers("Bot7, are you there?", members);
    Check(picked.size() == MaxListeners && std::find(picked.begin(), picked.end(), 7) == picked.end(),
          "a member without the right to listen is none, though named");
}
}  // namespace

int main()
{
    try
    {
        ChoiceTests();
        SideTests();
        NameTests();
        BoundTests();
        MemberTests();
        WaitingTests();
        BuildTests();
        AnswerTests();
        PostTests();
        ReasonTests();
        std::cout << "PASS " << checks << " route checks\n";
        return 0;
    }
    catch (std::exception const& error)
    {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
