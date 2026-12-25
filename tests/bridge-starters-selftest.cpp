// Groups-2 GR21 (living conversation's LC28b, module part): the module's starter reader
// (src/mod-ollama-chat_bridge_starters.h) over the game's listener inbox (mod-playerbots Bot/StarterInbox.h), offline.
// A queued offer becomes one turn with the starter's sentence in the starter's scope; a second offer within the
// starters' cooldown never reaches the inbox; an entry read once is not read again; a disabled module, an unset bridge
// or nobody online reads nothing; the cap on concurrent cause turns, a busy bot and a stale entry make no turn; the
// router is asked once who speaks a cause several bots share, and its late answer meets every rule again; the
// inbox stays bounded and ordered while map threads push and the world thread reads.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "StarterInbox.h"
#include "mod-ollama-chat_bridge.h"
#include "mod-ollama-chat_bridge_starters.h"

namespace
{
using namespace StarterRules;
using OllamaStarters::Opening;
using OllamaStarters::Reader;

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, char const* what)
{
    ++g_checks;
    if (!ok)
    {
        ++g_failed;
        std::printf("FAIL %s\n", what);
    }
}

constexpr uint64_t T0 = 1000000;
// Chatter said aloud from then has gathered at T0
constexpr uint64_t EARLIER = T0 - OllamaStarters::GATHER_MS;

bool Idle(uint32_t) { return false; }
bool Always(Entry const&) { return true; }

std::string Here(Scope where) { return Word(where); }

bool Quiet(std::string const&) { return false; }

Opening Opens(OllamaStarters::Turn const&) { return Opening::Opened; }

// No question: the bots of a cause are tried in turn
bool Direct(uint64_t, std::vector<OllamaStarters::Turn>&) { return false; }

// The rule with one scope per chat channel, everything still true, nobody's line waiting and every turn opening
template <class Busy = bool (*)(uint32_t)>
OllamaStarters::Pass Read(Reader& reader, uint64_t listener, std::vector<Entry> const& entries, uint64_t now,
                          uint32_t inFlight, uint32_t cap, Busy const& busy = Idle)
{
    return reader.Take(listener, entries, now, inFlight, cap, busy, Always, Here, Quiet, Opens, Direct);
}

Entry Make(uint32_t bot, Kind kind, Scope where, uint64_t at, std::string detail = {})
{
    Entry entry;
    entry.Bot = bot;
    entry.StarterKind = kind;
    entry.Salience = 50;
    entry.Where = where;
    entry.AtMs = at;
    entry.Detail = std::move(detail);
    return entry;
}

std::string Sentence(Kind kind) { return BridgeTexts::Starters::SENTENCES[static_cast<std::size_t>(kind)]; }

void OneOffer()
{
    Inbox inbox;
    Reader reader;
    inbox.Push(7, Make(11, Kind::Quest, Scope::Say, EARLIER));
    OllamaStarters::Pass pass = Read(reader, 7, inbox.Since(7, reader.Mark(7)), T0 + 10, 0, 2);
    Check(pass.turns.size() == 1 && pass.turns[0].bot == 11, "offer: one queued offer, one turn");
    Check(!pass.turns.empty() && pass.turns[0].cause == Sentence(Kind::Quest), "offer: the cause is the sentence");
    Check(!pass.turns.empty() && pass.turns[0].where == Scope::Say, "offer: said aloud");
    Check(inbox.Since(7, reader.Mark(7)).empty(), "mark: nothing after the mark");
    pass = Read(reader, 7, inbox.Since(7, 0), T0 + 20, 0, 2);
    Check(pass.turns.empty(), "mark: an entry is read once, even when offered again");
    Check(Read(reader, 8, inbox.Since(8, reader.Mark(8)), T0 + 20, 0, 2).turns.empty(),
          "listener: another listener's queue is not this one's");
}

void Scopes()
{
    Inbox inbox;
    Reader reader;
    inbox.Push(7, Make(1, Kind::Kill, Scope::Party, T0));
    inbox.Push(7, Make(2, Kind::Answer, Scope::Whisper, T0, "no_gain"));
    inbox.Push(7, Make(3, Kind::Ask, Scope::Yell, T0));
    inbox.Push(7, Make(4, Kind::Wish, Scope::Party, T0, "errand"));
    inbox.Push(7, Make(5, Kind::Ask, Scope::Whisper, T0));
    OllamaStarters::Pass const pass = Read(reader, 7, inbox.Since(7, 0), T0 + 1, 0, 8);
    bool const five = pass.turns.size() == 5;
    Check(five, "scopes: five offers, five turns");
    if (!five)
        return;

    Check(pass.turns[0].where == Scope::Whisper && pass.turns[1].where == Scope::Yell &&
              pass.turns[2].where == Scope::Party && pass.turns[3].where == Scope::Whisper && pass.turns[4].bot == 1 &&
              pass.turns[4].where == Scope::Party,
          "scopes: each turn keeps its starter's scope, the asking kinds first");
    Inbox hall;
    Reader member;
    hall.Push(7, Make(6, Kind::Loot, Scope::Guild, T0));
    OllamaStarters::Pass const heard = Read(member, 7, hall.Since(7, 0), T0 + 1, 0, 8);
    Check(heard.turns.size() == 1 && heard.turns[0].where == Scope::Guild && !OllamaStarters::Gathers(Scope::Guild),
          "scopes: a guild starter is not gathered and keeps its scope");
    Check(pass.turns[0].cause == Sentence(Kind::Answer) + " Your answer: no gain.", "answer: the reply word");
    Check(pass.turns[1].cause == Sentence(Kind::Ask), "ask: the sentence alone");
    Check(pass.turns[2].cause == Sentence(Kind::Wish) + " What you want: errand.", "wish: its kind");
    Check(OllamaStarters::Cause(Make(1, Kind::Loot, Scope::Say, T0, "ignored")) == Sentence(Kind::Loot),
          "loot: a kind without a lead takes no detail");
    // Groups-3 GC13: a dungeon party's details have sentences of their own, only as a suggestion
    std::string const start = OllamaStarters::Cause(Make(1, Kind::Suggest, Scope::Party, T0, "start_run"));
    Check(start == BridgeTexts::Starters::SentenceOf("start_run")->Sentence &&
              OllamaStarters::Cause(Make(1, Kind::Wish, Scope::Party, T0, "start_run")) ==
                  Sentence(Kind::Wish) + " What you want: start run." &&
              OllamaStarters::Cause(Make(1, Kind::Suggest, Scope::Party, T0, "next_place")) ==
                  Sentence(Kind::Suggest) + " The idea: next place.",
          "suggest: a dungeon party's detail is told by its own sentence, any other by the kind's");
}

void Cooldown()
{
    Book book;
    Inbox inbox;
    Reader reader;
    Row const& row = TABLE[static_cast<std::size_t>(Kind::Quest)];
    Seen seen;
    seen.Perceived = true;
    seen.Where = Scope::Say;
    seen.ScopeKey = 11;
    Check(row.BotCooldownMs > 2, "cooldown: the quest row has one");
    uint32_t offered = 0;
    for (uint64_t const at : {T0, T0 + row.BotCooldownMs / 2})
    {
        Verdict const verdict = Decide(row, {}, 11, seen, at, book);
        if (verdict.Result != Outcome::Offer)
            continue;
        ++offered;
        book.Note(11, seen, row.StarterKind, at);
        inbox.Push(7, Make(11, row.StarterKind, seen.Where, at));
    }
    Check(offered == 1, "cooldown: the second offer within the cooldown is dropped by the game");
    Check(Read(reader, 7, inbox.Since(7, 0), T0 + OllamaStarters::GATHER_MS, 0, 2).turns.size() == 1,
          "cooldown: one turn, none for the second");
}

void Gates()
{
    Check(!OllamaStarters::ShouldRead(false, true, true), "enable: a disabled module reads nothing");
    Check(!OllamaStarters::ShouldRead(true, false, true), "bridge: without bridge settings nothing is read");
    Check(!OllamaStarters::ShouldRead(true, true, false), "online: with nobody online nothing is read");
    Check(OllamaStarters::ShouldRead(true, true, true), "gates: enabled, bridged and online reads");
}

void Bounds()
{
    Inbox inbox;
    Reader reader;
    Kind const chatter[] = {Kind::Loot, Kind::Kill, Kind::Quest, Kind::Level};
    for (uint32_t bot = 1; bot <= 4; ++bot)
        inbox.Push(7, Make(bot, chatter[bot - 1], Scope::Say, EARLIER));
    OllamaStarters::Pass pass = Read(reader, 7, inbox.Since(7, 0), T0 + 1, 1, 2);
    Check(pass.turns.size() == 1 && pass.capped == 3, "cap: one in flight, cap 2: one more turn, three capped");

    inbox.Push(7, Make(5, Kind::Praise, Scope::Say, EARLIER));
    inbox.Push(7, Make(6, Kind::Need, Scope::Say, EARLIER));
    inbox.Push(7, Make(6, Kind::Visit, Scope::Say, EARLIER));
    pass = Read(reader, 7, inbox.Since(7, reader.Mark(7)), T0 + 1, 0, 8, [](uint32_t bot) { return bot == 5; });
    Check(pass.turns.size() == 1 && pass.turns[0].bot == 6 && pass.busy == 2,
          "busy: a busy bot and a bot's second offer in one pass make no turn");

    inbox.Push(7, Make(9, Kind::Level, Scope::Say, EARLIER));
    pass = Read(reader, 7, inbox.Since(7, reader.Mark(7)), T0 + OllamaStarters::STALE_MS + 1, 0, 8);
    Check(pass.turns.empty() && pass.stale == 1, "stale: an old entry makes no turn");

    inbox.Push(7, Make(9, Kind::Answer, Scope::Whisper, EARLIER, std::string(200, 'x')));
    std::vector<Entry> const last = inbox.Since(7, reader.Mark(7));
    Check(last.size() == 1 && last[0].Detail.size() == DETAIL_MAX, "detail: bounded");
    Check(inbox.Since(7, 0).size() == QUEUE_CAP, "inbox: at most QUEUE_CAP per listener");
    inbox.Forget(7);
    Check(inbox.Since(7, 0).empty(), "inbox: a listener's logout forgets its queue");

    reader.Retain({8});
    Check(reader.Mark(7) == 0, "reader: a listener gone forgets its mark");
}

void Grouping()
{
    Reader reader;
    Inbox inbox;
    for (uint32_t bot = 1; bot <= 3; ++bot)
        inbox.Push(7, Make(bot, Kind::Quest, Scope::Say, EARLIER));
    OllamaStarters::Pass pass = Read(reader, 7, inbox.Since(7, 0), T0 + 1, 0, 8);
    Check(pass.turns.size() == 1 && pass.turns[0].bot == 1 && pass.grouped == 2,
          "group: three bots with one cause, one turn");

    inbox.Push(8, Make(4, Kind::Quest, Scope::Say, EARLIER + 2));
    pass = Read(reader, 8, inbox.Since(8, 0), T0 + 2, 0, 8);
    Check(pass.turns.empty() && pass.grouped == 1, "group: a later offer of the cause in the window stays silent");
    inbox.Push(7, Make(4, Kind::Quest, Scope::Party, EARLIER + 3));
    inbox.Push(7, Make(5, Kind::Kill, Scope::Say, EARLIER + 3));
    pass = Read(reader, 7, inbox.Since(7, reader.Mark(7)), T0 + 3, 0, 8);
    Check(pass.turns.size() == 2, "group: another scope and another kind are other causes");
    uint64_t const later = T0 + 1 + OllamaStarters::STALE_MS;
    inbox.Push(7, Make(6, Kind::Quest, Scope::Say, later - OllamaStarters::GATHER_MS));
    Check(Read(reader, 7, inbox.Since(7, reader.Mark(7)), later, 0, 8).turns.size() == 1,
          "group: after the window the cause is new");

    Reader other;
    Inbox busy;
    busy.Push(7, Make(1, Kind::Loot, Scope::Say, EARLIER));
    busy.Push(7, Make(2, Kind::Loot, Scope::Say, EARLIER));
    pass = Read(other, 7, busy.Since(7, 0), T0, 0, 8, [](uint32_t bot) { return bot == 1; });
    Check(pass.turns.size() == 1 && pass.turns[0].bot == 2, "group: a busy first bot leaves it to the next");
}

void Budget()
{
    Reader reader;
    Inbox inbox;
    // Ten chatter causes and a wish behind them, cap 8
    for (uint32_t bot = 1; bot <= 10; ++bot)
        inbox.Push(7, Make(bot, Kind::Answer, Scope::Say, EARLIER, std::to_string(bot)));
    Reader asks;
    Check(Read(asks, 7, inbox.Since(7, 0), T0, 0, 16).turns.size() == 8, "exempt: asking kinds have no budget");

    Inbox chatter;
    Kind const kinds[] = {Kind::Loot, Kind::Kill, Kind::Quest, Kind::Level, Kind::Visit, Kind::Need, Kind::Praise};
    uint32_t bot = 0;
    for (Kind const kind : kinds)
        chatter.Push(7, Make(++bot, kind, Scope::Say, EARLIER));
    chatter.Push(7, Make(20, Kind::Wish, Scope::Say, EARLIER));
    OllamaStarters::Pass pass = Read(reader, 7, chatter.Since(7, 0), T0, 0, 16);
    Check(pass.turns.size() == OllamaStarters::CHATTER_PER_MINUTE + 1 && pass.turns[0].bot == 20 &&
              pass.budgeted == 7 - OllamaStarters::CHATTER_PER_MINUTE,
          "budget: a minute's chatter is bounded and a wish beside it is spoken");

    chatter.Push(7, Make(30, Kind::Loot, Scope::Party, EARLIER));
    Check(Read(reader, 7, chatter.Since(7, reader.Mark(7)), T0, 0, 16).turns.size() == 1,
          "budget: another scope has its own");
    uint64_t const end = T0 + OllamaStarters::CHATTER_WINDOW_MS;
    chatter.Push(7, Make(31, Kind::Level, Scope::Say, end - 1 - OllamaStarters::GATHER_MS));
    Check(Read(reader, 7, chatter.Since(7, reader.Mark(7)), end - 1, 0, 16).turns.empty(),
          "budget: it holds for the whole minute");
    chatter.Push(7, Make(32, Kind::Level, Scope::Say, end - OllamaStarters::GATHER_MS));
    Check(Read(reader, 7, chatter.Since(7, reader.Mark(7)), end, 0, 16).turns.size() == 1,
          "budget: a minute later there is room");

    Reader first;
    Inbox full;
    full.Push(7, Make(1, Kind::Loot, Scope::Say, EARLIER));
    full.Push(7, Make(2, Kind::Kill, Scope::Say, EARLIER));
    full.Push(7, Make(3, Kind::Wish, Scope::Say, EARLIER));
    pass = Read(first, 7, full.Since(7, 0), T0, 0, 1);
    Check(pass.turns.size() == 1 && pass.turns[0].bot == 3 && pass.capped == 2,
          "cap: an asking kind goes before chatter");
}

void WaitingLine()
{
    Reader reader;
    Inbox inbox;
    inbox.Push(7, Make(1, Kind::Loot, Scope::Say, EARLIER));
    inbox.Push(7, Make(2, Kind::Loot, Scope::Party, EARLIER));
    inbox.Push(7, Make(3, Kind::Ask, Scope::Say, EARLIER));
    OllamaStarters::Pass const pass = reader.Take(
        7, inbox.Since(7, 0), T0, 0, 8, Idle, Always, Here,
        [](std::string const& key) { return key == Here(Scope::Say); }, Opens, Direct);
    Check(pass.turns.size() == 2 && pass.turns[0].bot == 3 && pass.turns[1].bot == 2 && pass.behind == 1,
          "waiting: no chatter beside a person's waiting line; an ask and another scope speak");
}

// A turn that fails to open holds no place: not the cap's, not the budget's, not its cause's
void Failed()
{
    Reader reader;
    Inbox inbox;
    inbox.Push(7, Make(1, Kind::Answer, Scope::Say, EARLIER));
    inbox.Push(7, Make(2, Kind::Answer, Scope::Say, EARLIER));
    inbox.Push(7, Make(3, Kind::Loot, Scope::Say, EARLIER));
    inbox.Push(7, Make(4, Kind::Loot, Scope::Say, EARLIER));
    auto const even = [](OllamaStarters::Turn const& turn)
    { return turn.bot % 2 == 0 ? Opening::Opened : Opening::Refused; };
    OllamaStarters::Pass const pass =
        reader.Take(7, inbox.Since(7, 0), T0, 0, 2, Idle, Always, Here, Quiet, even, Direct);
    Check(pass.turns.size() == 2 && pass.turns[0].bot == 2 && pass.turns[1].bot == 4 && pass.capped == 0,
          "open: a turn that fails holds no place, the next bot of its cause speaks");

    Reader again;
    auto const never = [](OllamaStarters::Turn const&) { return Opening::Later; };
    for (uint32_t bot = 10; bot < 14; ++bot)
        inbox.Push(8, Make(bot, Kind::Kill, Scope::Say, EARLIER, std::to_string(bot)));
    Check(again.Take(8, inbox.Since(8, 0), T0, 0, 2, Idle, Always, Here, Quiet, never, Direct).turns.empty() &&
              again.Waits(8) == 0,
          "open: none opens, and chatter refused for now does not wait");
    inbox.Push(8, Make(20, Kind::Kill, Scope::Say, EARLIER));
    Check(Read(again, 8, inbox.Since(8, again.Mark(8)), T0, 0, 2).turns.size() == 1,
          "open: failed turns spend no budget and speak for no cause");
}

// GR28b (GR.22): an announcement that meets a busy bot or the cap waits its turn, is offered before new entries,
// is let go when it is no longer true and written as unheard when it runs out
void Announcements()
{
    Check(OllamaStarters::Announces(Kind::Wish) && OllamaStarters::Announces(Kind::Suggest) &&
              OllamaStarters::Announces(Kind::Ask) && OllamaStarters::Announces(Kind::Answer) &&
              !OllamaStarters::Announces(Kind::Kill) && !OllamaStarters::Announces(Kind::Praise),
          "announce: wish, suggest, ask and answer, nothing else");
    Inbox inbox;
    Reader reader;
    bool held = true;
    Opening answer = Opening::Opened;
    bool ceiled = false;  // what the last turn offered said of itself
    auto const busy = [&held](uint32_t bot) { return held && bot == 4; };
    auto const open = [&](OllamaStarters::Turn const& turn)
    {
        ceiled = turn.ceiled;
        return answer;
    };
    auto const take = [&](uint64_t at, uint32_t inFlight = 0)
    {
        return reader.Take(7, inbox.Since(7, reader.Mark(7)), T0 + at, inFlight, 2, busy, Always, Here, Quiet, open,
                           Direct);
    };
    inbox.Push(7, Make(4, Kind::Wish, Scope::Party, T0, "errand"));
    OllamaStarters::Pass pass = take(1);
    Check(pass.turns.empty() && pass.waiting == 1 && pass.busy == 0 && reader.Waits(7) == 1,
          "announce: a busy bot's wish waits");
    held = false;
    inbox.Push(7, Make(4, Kind::Kill, Scope::Say, EARLIER + 100));
    pass = take(200);
    Check(pass.turns.size() == 1 && pass.turns[0].entry.StarterKind == Kind::Wish && pass.busy == 1 &&
              reader.Waits(7) == 0,
          "announce: said at the next pass, before the new chatter");

    // Refused for now (the conversation waits for an answer): it comes back, chatter does not
    answer = Opening::Later;
    inbox.Push(7, Make(4, Kind::Wish, Scope::Party, T0, "errand"));
    inbox.Push(7, Make(5, Kind::Kill, Scope::Say, EARLIER + 200));
    pass = take(300);
    Check(pass.turns.empty() && pass.waiting == 1 && reader.Waits(7) == 1,
          "later: the announcement waits again, chatter is gone");
    answer = Opening::Ceiling;
    pass = take(400);
    Check(pass.waiting == 1 && !ceiled, "later: offered again with no new entry");
    pass = take(500, 2);
    Check(pass.turns.empty() && pass.waiting == 1, "cap: an announcement waits at the cap");
    answer = Opening::Later;
    take(600);
    Check(ceiled, "ceiling: the entry remembers it was counted");
    take(700);
    Check(ceiled, "ceiling: a later refusal does not forget it");
    answer = Opening::Opened;
    pass = take(OllamaStarters::ANNOUNCE_MS);
    Check(pass.turns.size() == 1 && pass.unheard.empty(), "age: still said at ANNOUNCE_MS");

    answer = Opening::Later;
    inbox.Push(7, Make(4, Kind::Wish, Scope::Party, T0, "errand"));
    take(800);
    pass = take(OllamaStarters::ANNOUNCE_MS + 1);
    Check(pass.turns.empty() && pass.unheard.size() == 1 && reader.Waits(7) == 0, "age: after it, unheard");

    inbox.Push(7, Make(4, Kind::Wish, Scope::Party, T0, "errand"));
    take(900);
    pass = reader.Take(7, {}, T0 + 1000, 0, 2, Idle, [](Entry const&) { return false; }, Here, Quiet, Opens, Direct);
    Check(pass.turns.empty() && pass.unheard.empty() && reader.Waits(7) == 0, "truth: an untrue one is let go");

    answer = Opening::Refused;
    inbox.Push(7, Make(4, Kind::Wish, Scope::Party, T0, "errand"));
    Check(take(1100).turns.empty() && reader.Waits(7) == 0, "refused: for good, it does not wait");

    answer = Opening::Later;
    inbox.Push(7, Make(4, Kind::Wish, Scope::Party, T0, "errand"));
    take(1200);
    Check(reader.Waits(7) == 1, "reader: one waits");
    reader.Retain({8});
    Check(reader.Waits(7) == 0, "reader: a listener gone forgets what waited");
}

// The invariants over generated sequences of entries, busy bots, refusals and answers: every announcement ends said,
// no longer true or unheard, never twice and never after ANNOUNCE_MS; one bot never holds two turns; the cap and the
// chatter budget hold
void Sequences()
{
    constexpr uint32_t BOTS = 4;
    constexpr uint32_t LISTENERS = 2;
    constexpr Kind KINDS[] = {Kind::Wish, Kind::Suggest, Kind::Ask, Kind::Answer, Kind::Kill, Kind::Loot};
    bool once = true, inTime = true, oneEach = true, capHeld = true, all = true, fresh = true, budget = true,
         single = true;
    uint32_t said = 0, untrue = 0, unheard = 0, asked = 0, answered = 0;
    for (uint32_t seed = 1; seed <= 400; ++seed)
    {
        std::mt19937 random(seed);
        auto const roll = [&random](uint32_t bound) { return random() % bound; };
        uint32_t const cap = 1 + roll(3);
        Reader reader;
        std::map<uint32_t, uint32_t> turns;  // bot -> passes until its turn is answered
        std::map<uint64_t, uint32_t> ends;   // announcement's Seq -> how often it ended
        std::set<uint64_t> announced, offered, gone;
        std::vector<uint64_t> chatter;  // when each chatter turn opened, all in one scope
        std::map<std::string, uint64_t> causes;            // when each cause was last said
        std::map<uint64_t, std::vector<uint32_t>> routes;  // the questions out: their bots
        uint64_t seq = 0;
        uint64_t now = T0;
        for (uint32_t step = 0; step < 90; ++step)
        {
            now += 100 + roll(step < 60 ? 4000 : 9000);
            for (auto it = turns.begin(); it != turns.end();)
                if (step >= 60 || !--it->second)
                    it = turns.erase(it);
                else
                    ++it;
            auto const busy = [&turns](uint32_t bot) { return turns.count(bot) != 0; };
            auto const open = [&](OllamaStarters::Turn const& turn)
            {
                bool const announces = OllamaStarters::Announces(turn.entry.StarterKind);
                if (!announces)
                    fresh = fresh && offered.insert(turn.entry.Seq).second &&
                            now <= turn.entry.AtMs + OllamaStarters::STALE_MS;
                oneEach = oneEach && !turns.count(turn.bot);
                inTime = inTime && now <= turn.entry.AtMs + OllamaStarters::ANNOUNCE_MS;
                if (step < 60 && !roll(4))
                    return roll(2) ? Opening::Later : Opening::Ceiling;
                turns[turn.bot] = 1 + roll(6);
                capHeld = capHeld && turns.size() <= cap;
                if (announces)
                {
                    ++ends[turn.entry.Seq];
                    ++said;
                }
                else
                {
                    chatter.push_back(now);
                    auto const last = causes.find(turn.cause);
                    single = single && (last == causes.end() || now >= last->second + OllamaStarters::STALE_MS);
                    causes[turn.cause] = now;
                    budget = budget && std::count_if(chatter.begin(), chatter.end(), [now](uint64_t at)
                                                     { return now < at + OllamaStarters::CHATTER_WINDOW_MS; }) <=
                                           OllamaStarters::CHATTER_PER_MINUTE;
                }
                return Opening::Opened;
            };
            auto const ask = [&](uint64_t id, std::vector<OllamaStarters::Turn>& those)
            {
                if (!roll(4))
                    those.erase(those.begin());
                if (those.size() < 2)
                    return false;
                for (OllamaStarters::Turn const& turn : those)
                    routes[id].push_back(turn.bot);
                ++asked;
                return true;
            };
            // The router names one of those asked, nobody, or a bot it was not asked about; some answers come late
            for (auto it = routes.begin(); it != routes.end();)
            {
                if (roll(2))
                {
                    ++it;
                    continue;
                }
                uint32_t const bot =
                    roll(5) ? it->second[roll(static_cast<uint32_t>(it->second.size()))] : roll(2) * 99;
                answered += reader.Answer(it->first, bot, now, static_cast<uint32_t>(turns.size()), cap, busy, Quiet,
                                          open) == "opened";
                it = routes.erase(it);
            }
            for (uint32_t listener = 0; listener < LISTENERS; ++listener)
            {
                std::vector<Entry> entries;
                for (uint32_t count = step < 60 ? roll(3) : 0; count; --count)
                {
                    Entry entry = Make(1 + roll(BOTS), KINDS[roll(6)], Scope::Say, now - roll(2000));
                    entry.Seq = ++seq;
                    if (OllamaStarters::Announces(entry.StarterKind))
                        announced.insert(entry.Seq);
                    entries.push_back(entry);
                    if (OllamaStarters::Announces(entry.StarterKind))
                        continue;
                    // The others that noticed it too
                    for (uint32_t others = roll(3); others; --others)
                    {
                        entry.Bot = 1 + entry.Bot % BOTS;
                        entry.Seq = ++seq;
                        entries.push_back(entry);
                    }
                }
                auto const still = [&](Entry const& entry)
                {
                    if (step < 60 && !roll(12) && gone.insert(entry.Seq).second)
                        ++ends[entry.Seq];
                    return gone.count(entry.Seq) == 0;
                };
                OllamaStarters::Pass const pass =
                    reader.Take(listener, entries, now, static_cast<uint32_t>(turns.size()), cap, busy, still, Here,
                                Quiet, open, ask);
                for (Entry const& entry : pass.unheard)
                {
                    ++ends[entry.Seq];
                    ++unheard;
                }
            }
        }
        for (uint64_t const id : announced)
            all = all && ends.count(id);
        for (auto const& [id, times] : ends)
            once = once && times == 1 && announced.count(id);
        untrue += static_cast<uint32_t>(gone.size());
    }
    Check(all, "sequences: every announcement ends said, no longer true or unheard");
    Check(once, "sequences: never twice");
    Check(inTime, "sequences: nothing is said after ANNOUNCE_MS");
    Check(oneEach, "sequences: one bot never holds two turns");
    Check(capHeld, "sequences: the cap holds");
    Check(budget, "sequences: no minute opens more chatter than its budget");
    Check(single, "sequences: no cause is said twice in its window");
    Check(asked > 100 && answered > 100, "sequences: questions are asked and answered");
    Check(fresh, "sequences: chatter is offered once and never stale");
    Check(said > 100 && untrue > 100 && unheard > 100, "sequences: all three ends are met");
}

// LC28b: several bots with one cause are one question; the router's answer comes later and meets every rule again
void Routed()
{
    using OllamaStarters::Turn;
    struct Fixture
    {
        Reader reader;
        uint64_t seq = 0;
        uint64_t id = 0;                         // the last question
        std::vector<std::vector<uint32_t>> put;  // the bots of each
        std::vector<uint32_t> out{};             // bots that could not speak
        std::vector<uint32_t> spoke{};
        Opening opening = Opening::Opened;

        OllamaStarters::Pass Take(std::vector<Entry> entries, uint64_t now = T0, uint32_t cap = 8, uint32_t busyBot = 0,
                                  uint64_t listener = 7)
        {
            for (Entry& entry : entries)
                entry.Seq = ++seq;
            return reader.Take(
                listener, entries, now, 0, cap, [busyBot](uint32_t bot) { return bot == busyBot; }, Always, Here, Quiet,
                [this](Turn const& turn) { return Open(turn); },
                [this](uint64_t ask, std::vector<Turn>& turns)
                {
                    std::erase_if(turns, [this](Turn const& turn)
                                  { return std::find(out.begin(), out.end(), turn.bot) != out.end(); });
                    if (turns.size() < 2)
                        return false;
                    id = ask;
                    put.emplace_back();
                    for (Turn const& turn : turns)
                        put.back().push_back(turn.bot);
                    return true;
                });
        }

        Opening Open(Turn const& turn)
        {
            if (opening == Opening::Opened)
                spoke.push_back(turn.bot);
            return opening;
        }

        std::string_view Answer(uint32_t bot, uint64_t now = T0 + 2000, uint32_t inFlight = 0, bool busy = false,
                                bool waits = false)
        {
            return reader.Answer(
                id, bot, now, inFlight, 2, [busy](uint32_t) { return busy; },
                [waits](std::string const&) { return waits; }, [this](Turn const& turn) { return Open(turn); });
        }
    };
    auto const bots =
        [](std::vector<uint32_t> const& who, Kind kind = Kind::Kill, uint64_t at = EARLIER, Scope where = Scope::Say)
    {
        std::vector<Entry> entries;
        for (uint32_t const bot : who)
            entries.push_back(Make(bot, kind, where, at));
        return entries;
    };
    using Bots = std::vector<uint32_t>;

    {
        Fixture f;
        OllamaStarters::Pass pass = f.Take(bots({1, 2}), EARLIER + 10);
        Check(pass.turns.empty() && pass.held == 2 && !pass.settled && f.reader.Gathering(7), "route: a cause gathers");
        pass = f.Take(bots({3}, Kind::Kill, EARLIER + 500), T0 - 1);
        Check(pass.held == 3 && f.put.empty(), "route: until GATHER_MS after its first offer");
        pass = f.Take({}, T0);
        Check(pass.asked == 1 && pass.settled == 1 && pass.grouped == 2 && f.put == std::vector<Bots>{{1, 2, 3}} &&
                  f.spoke.empty() && !f.reader.Gathering(7),
              "route: three bots with one cause are one question, asked with no new offer");
        pass = f.Take(bots({4}, Kind::Kill, EARLIER + 600), T0 + 1);
        Check(pass.grouped == 1 && !f.reader.Gathering(7), "route: a straggler stays silent while the router chooses");
        pass = f.Take(bots({5}, Kind::Kill, EARLIER + 600), T0 + 1, 8, 0, 8);
        Check(pass.grouped == 1, "route: another listener's in the same scope too");
        Check(f.Answer(2) == "opened" && f.spoke == Bots{2}, "route: the named bot speaks, alone");
        Check(f.Answer(3) == "forgotten" && f.spoke == Bots{2}, "route: a question is answered once");
        Check(f.Take(bots({4}, Kind::Kill, T0 + 1500), T0 + 2500).grouped == 1, "route: its cause is said");
        Check(f.reader.Said().Count(Here(Scope::Say), T0 + 2500) == 1, "route: the turn holds one place");
    }
    {
        Fixture f;
        f.Take(bots({1, 2}));
        Check(f.Answer(0) == "nobody" && f.spoke.empty(), "route: none is silence");
        Check(!f.reader.Said().Count(Here(Scope::Say), T0 + 2000), "route: and holds no place");
        Check(f.Take(bots({3}, Kind::Kill, T0 + 2000), T0 + 3000).grouped == 1 && f.spoke.empty(),
              "route: nor does a straggler say what the router gave to nobody");
        f.Take(bots({1, 2}, Kind::Kill, T0 + 3000), T0 + 4000);
        Check(f.put.size() == 1, "route: and it is not asked about again");
        uint64_t again = T0 + OllamaStarters::STALE_MS;
        f.Take(bots({1, 2}, Kind::Kill, again - 1000), again);
        Check(f.put.size() == 2 && f.Answer(9, again + 500) == "nobody", "route: a stranger's name is nobody");
        again += OllamaStarters::STALE_MS;
        f.Take(bots({1, 2}, Kind::Kill, again - 1000), again);
        f.reader.ForgetQuestions();
        Check(f.Answer(1, again + 500) == "forgotten" && f.spoke.empty(), "route: a question gone with its bridge");
        uint64_t const old = f.id;
        f.Take(bots({1, 2}, Kind::Kill, again), again + 1000);
        Check(f.id != old, "route: its id is not used again, and its cause is let go");
    }
    {
        // Questions cost as much as lines: whatever the router answers, a minute asks no more than it may say
        Fixture f;
        for (Kind const kind : {Kind::Loot, Kind::Kill, Kind::Quest})
        {
            f.Take(bots({1, 2}, kind));
            Check(f.Answer(0) == "nobody", "route: nobody is named");
        }
        OllamaStarters::Pass pass = f.Take(bots({1, 2}, Kind::Level, T0 + 2000), T0 + 3000);
        Check(f.put.size() == OllamaStarters::CHATTER_PER_MINUTE && pass.budgeted == 2 && f.spoke.empty(),
              "route: the minute's questions are spent");
        f.Take(bots({1}, Kind::Visit, T0 + 2000), T0 + 3000);
        Check(f.spoke == Bots{1}, "route: a lone bot, who needs none, speaks");
        uint64_t const next = T0 + OllamaStarters::CHATTER_WINDOW_MS;
        f.Take(bots({1, 2}, Kind::Level, next - 1001), next - 1);
        Check(f.put.size() == OllamaStarters::CHATTER_PER_MINUTE, "route: until the minute is over");
        f.Take(bots({1, 2}, Kind::Level, next - 1000), next);
        Check(f.put.size() == OllamaStarters::CHATTER_PER_MINUTE + 1, "route: then it asks again");
    }
    {
        Fixture f;
        f.Take(bots({1}));
        Check(f.put.empty() && f.spoke == Bots{1}, "route: a lone bot needs no question");
        f = {};
        OllamaStarters::Pass pass = f.Take(bots({1, 2, 3}, Kind::Kill, T0, Scope::Party));
        Check(f.put.empty() && f.spoke == Bots{1} && pass.grouped == 2,
              "route: nor a party's, which waits for nothing");
        f = {};
        f.Take(bots({1, 2}, Kind::Kill, EARLIER, Scope::Yell));
        Check(f.put.size() == 1, "route: a yelled one does");
        f = {};
        f.Take(bots({1, 1}));
        Check(f.put.empty() && f.spoke == Bots{1}, "route: one bot's two offers are one");
        f = {};
        pass = f.Take(bots({1, 2, 3}), T0, 8, 2);
        Check(f.put == std::vector<Bots>{{1, 3}} && pass.busy == 1, "route: a busy bot is not asked about");
        f = {};
        pass = f.Take(bots({1, 2}), T0, 8, 2);
        Check(f.put.empty() && f.spoke == Bots{1}, "route: the one left speaks");
        f = {};
        f.out = {1};
        f.Take(bots({1, 2}));
        Check(f.put.empty() && f.spoke == Bots{2}, "route: so does the only one who can");
        f = {};
        f.Take(bots({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14}));
        Check(f.put.size() == 1 && f.put[0].size() == OllamaStarters::GATHER_BOTS, "route: a crowd is bounded");
        f = {};
        f.Take(bots({1, 2}), EARLIER);
        f.reader.Retain({8});
        Check(!f.reader.Gathering(7), "route: a listener gone forgets what gathered");
        f = {};
        std::vector<Entry> late = bots({1, 2, 3});
        late[0].AtMs = T0 - OllamaStarters::STALE_MS;
        f.Take(late, T0 - 1);
        pass = f.Take({}, T0 + 1);
        Check(pass.stale == 0 && f.put == std::vector<Bots>{{1, 2, 3}}, "route: an old first offer waits no longer");
        f = {};
        f.Take(bots({1, 2}), EARLIER);
        pass = f.Take({}, EARLIER + OllamaStarters::STALE_MS + 1);
        Check(pass.stale == 2 && f.put.empty() && f.spoke.empty(), "route: after a stall what gathered is stale");
    }
    {
        // Ten offers of four causes in one scope: three questions hold the budget, answered or not
        Fixture f;
        std::vector<Entry> ten;
        for (Kind const kind : {Kind::Loot, Kind::Kill, Kind::Quest, Kind::Level})
            for (Entry const& entry : bots({1, 2, 3}, kind))
                if (ten.size() < 10)
                    ten.push_back(entry);
        ten.push_back(Make(20, Kind::Wish, Scope::Say, T0));
        OllamaStarters::Pass pass = f.Take(ten);
        Check(pass.asked == OllamaStarters::CHATTER_PER_MINUTE && pass.budgeted == 1 && f.spoke == Bots{20},
              "route: a question holds a place in the budget; the wish beside them is spoken");
        f = {};
        ten.pop_back();
        pass = f.Take(ten, T0, 2);
        Check(pass.asked == 2 && pass.capped == 4, "route: and one under the cap");
        pass = f.Take(bots({9}, Kind::Wish, T0), T0, 1);
        Check(f.spoke == Bots{9}, "route: but not before an announcement");
    }
    auto const late = [&bots](char const* word, auto const& answer, char const* what)
    {
        Fixture f;
        f.Take(bots({1, 2}));
        std::string_view const said = answer(f);
        Check(said == word && f.spoke.empty(), what);
        Check(!f.reader.Said().Spoken(Here(Scope::Say), Sentence(Kind::Kill), T0 + 2000), "late: nothing is said");
    };
    late("behind", [](Fixture& f) { return f.Answer(1, T0 + 2000, 0, false, true); }, "late: a person spoke meanwhile");
    late("busy", [](Fixture& f) { return f.Answer(1, T0 + 2000, 0, true); }, "late: the bot has a turn by now");
    late("capped", [](Fixture& f) { return f.Answer(1, T0 + 2000, 2); }, "late: the cap is full by now");
    late("stale", [](Fixture& f) { return f.Answer(1, EARLIER + OllamaStarters::STALE_MS + 1); }, "late: too old");
    late(
        "refused",
        [](Fixture& f)
        {
            f.opening = Opening::Later;
            return f.Answer(1);
        },
        "late: the turn does not open");
    late(
        "budgeted",
        [](Fixture& f)
        {
            for (uint32_t bot = 30; bot < 30 + OllamaStarters::CHATTER_PER_MINUTE; ++bot)
                f.reader.Said().Opened(Here(Scope::Say), bot, {}, T0 + 1);
            return f.Answer(1);
        },
        "late: the budget went to others");
}

// The turn on the wire (bridge/game README, *Turns without a human line*): the cause in place of text, no speakerGuid,
// speech only; a line with both, or a cause on a wake, is refused; a human line is as before
void Wire()
{
    OllamaBridge::Settings const settings{"fixture-main", "fixture-a", "http://127.0.0.1:47800",
                                          "synthetic-not-a-real-link-token"};
    OllamaBridge::Request request;
    request.epoch = "fixture-epoch-a";
    request.requestId = "generation-1";
    request.deadline = OllamaBridge::CaptureDeadline({1000000, 10000}, 10000);
    request.controllerGuid = 2;
    request.botGuid = 11;
    request.input.speakerGuid = 2;
    request.input.channel = "direct";
    request.input.cause = OllamaStarters::Cause(Make(11, Kind::Answer, Scope::Whisper, T0, "take"));
    request.input.speechOnly = true;
    std::string body;
    bool built = OllamaBridge::Build(settings, request, {1000000, 10000}, body);
    Check(built, "wire: a cause turn builds");
    if (built)
    {
        nlohmann::json const input = nlohmann::json::parse(body)["input"];
        Check(input.value("cause", "") == request.input.cause && !input.contains("text") &&
                  !input.contains("speakerGuid") && input.value("speechOnly", false),
              "wire: the cause in place of text, no speakerGuid, speech only");
    }
    OllamaBridge::Request both = request;
    both.input.text = "Hello.";
    Check(!OllamaBridge::Build(settings, both, {1000000, 10000}, body), "wire: text and cause together are refused");
    OllamaBridge::Request woken = request;
    woken.input.wakeCondition = "arrived";
    Check(!OllamaBridge::Build(settings, woken, {1000000, 10000}, body), "wire: a cause on a wake is refused");
    // LC29c: another bot's line: its text, the bot in place of a speakerGuid, speech only
    OllamaBridge::Request bots = request;
    bots.input.cause.clear();
    bots.input.text = "Fine weather for it.";
    bots.input.speakerBot = "Bertram";
    built = OllamaBridge::Build(settings, bots, {1000000, 10000}, body);
    Check(built &&
              nlohmann::json::parse(body)["input"]["speakerBot"] ==
                  nlohmann::json({{"guid", "2"}, {"name", "Bertram"}}) &&
              !nlohmann::json::parse(body)["input"].contains("speakerGuid") &&
              nlohmann::json::parse(body)["input"].value("text", "") == bots.input.text &&
              nlohmann::json::parse(body)["input"].value("speechOnly", false),
          "wire: a bot's line names the bot, speech only");
    OllamaBridge::Request acting = bots;
    acting.input.speechOnly = false;
    Check(!OllamaBridge::Build(settings, acting, {1000000, 10000}, body), "wire: a bot's line that may act is refused");
    acting = bots;
    acting.input.wakeCondition = "arrived";
    Check(!OllamaBridge::Build(settings, acting, {1000000, 10000}, body), "wire: a bot's line on a wake is refused");
    OllamaBridge::Request line = request;
    line.input.cause.clear();
    line.input.speechOnly = false;
    line.input.text = "Hello.";
    built = OllamaBridge::Build(settings, line, {1000000, 10000}, body);
    Check(built && nlohmann::json::parse(body)["input"].contains("speakerGuid") &&
              !nlohmann::json::parse(body)["input"].contains("cause") &&
              !nlohmann::json::parse(body)["input"].contains("speechOnly"),
          "wire: a human line is as before");
}

// Map threads push while the world thread reads: every read batch is ordered past its mark and bounded, the
// sequence counts every push, each queue ends with its newest QUEUE_CAP entries
void Threads()
{
    Inbox inbox;
    constexpr uint32_t PRODUCERS = 4;
    constexpr uint32_t PUSHES = 20000;
    constexpr uint32_t LISTENERS = 3;
    std::atomic<bool> done{false};
    bool ordered = true;
    bool bounded = true;
    uint64_t read = 0;
    std::thread world(
        [&]
        {
            uint64_t marks[LISTENERS] = {};
            bool last = false;
            while (!last)
            {
                last = done.load(std::memory_order_acquire);
                for (uint32_t listener = 0; listener < LISTENERS; ++listener)
                {
                    std::vector<Entry> const got = inbox.Since(listener, marks[listener]);
                    bounded = bounded && got.size() <= QUEUE_CAP;
                    for (Entry const& entry : got)
                    {
                        ordered = ordered && entry.Seq > marks[listener];
                        marks[listener] = entry.Seq;
                        ++read;
                    }
                }
            }
        });
    std::vector<std::thread> maps;
    for (uint32_t producer = 0; producer < PRODUCERS; ++producer)
        maps.emplace_back(
            [&inbox, producer]
            {
                for (uint32_t push = 0; push < PUSHES; ++push)
                    inbox.Push(push % LISTENERS, Make(producer + 1, Kind::Kill, Scope::Say, T0 + push));
            });
    for (std::thread& map : maps)
        map.join();
    done.store(true, std::memory_order_release);
    world.join();

    Check(ordered, "threads: every read is past its mark, oldest first");
    Check(bounded, "threads: a read copies at most QUEUE_CAP entries");
    Check(inbox.Pushed() == uint64_t(PRODUCERS) * PUSHES, "threads: the sequence counts every push");
    Check(read >= LISTENERS && read <= uint64_t(PRODUCERS) * PUSHES, "threads: read some, never more than pushed");
    bool full = true;
    for (uint32_t listener = 0; listener < LISTENERS; ++listener)
        full = full && inbox.Since(listener, 0).size() == QUEUE_CAP;
    Check(full, "threads: each queue ends with its newest QUEUE_CAP entries");
}
}  // namespace

int main()
{
    OneOffer();
    Scopes();
    Cooldown();
    Gates();
    Bounds();
    Grouping();
    Budget();
    WaitingLine();
    Failed();
    Announcements();
    Routed();
    Sequences();
    Wire();
    Threads();
    if (g_failed)
    {
        std::printf("FAILED %d of %d starter reader checks\n", g_failed, g_checks);
        return 1;
    }

    std::printf("PASS %d starter reader checks\n", g_checks);
    return 0;
}
