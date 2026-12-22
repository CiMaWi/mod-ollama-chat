// Groups-2 GR21 (living conversation's LC28b, module part): the module's starter reader
// (src/mod-ollama-chat_bridge_starters.h) over the game's listener inbox (mod-playerbots Bot/StarterInbox.h), offline.
// A queued offer becomes one turn with the starter's sentence in the starter's scope; a second offer within the
// starters' cooldown never reaches the inbox; an entry read once is not read again; a disabled module, an unset bridge
// or nobody online reads nothing; the cap on concurrent cause turns, a busy bot and a stale entry make no turn; the
// inbox stays bounded and ordered while map threads push and the world thread reads.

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

bool Idle(uint32_t) { return false; }
bool Always(Entry const&) { return true; }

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
    inbox.Push(7, Make(11, Kind::Quest, Scope::Say, T0));
    OllamaStarters::Pass pass = reader.Take(7, inbox.Since(7, reader.Mark(7)), T0 + 10, 0, 2, Idle, Always);
    Check(pass.turns.size() == 1 && pass.turns[0].bot == 11, "offer: one queued offer, one turn");
    Check(!pass.turns.empty() && pass.turns[0].cause == Sentence(Kind::Quest), "offer: the cause is the sentence");
    Check(!pass.turns.empty() && pass.turns[0].where == Scope::Say, "offer: said aloud");
    Check(inbox.Since(7, reader.Mark(7)).empty(), "mark: nothing after the mark");
    pass = reader.Take(7, inbox.Since(7, 0), T0 + 20, 0, 2, Idle, Always);
    Check(pass.turns.empty(), "mark: an entry is read once, even when offered again");
    Check(reader.Take(8, inbox.Since(8, reader.Mark(8)), T0 + 20, 0, 2, Idle, Always).turns.empty(),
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
    OllamaStarters::Pass const pass = reader.Take(7, inbox.Since(7, 0), T0 + 1, 0, 8, Idle, Always);
    bool const five = pass.turns.size() == 5;
    Check(five, "scopes: five offers, five turns");
    if (!five)
        return;

    Check(pass.turns[0].where == Scope::Party && pass.turns[1].where == Scope::Whisper &&
              pass.turns[2].where == Scope::Yell && pass.turns[3].where == Scope::Party &&
              pass.turns[4].where == Scope::Whisper,
          "scopes: each turn keeps its starter's scope");
    Check(pass.turns[1].cause == Sentence(Kind::Answer) + " Your answer: no gain.", "answer: the reply word");
    Check(pass.turns[2].cause == Sentence(Kind::Ask), "ask: the sentence alone");
    Check(pass.turns[3].cause == Sentence(Kind::Wish) + " What you want: errand.", "wish: its kind");
    Check(OllamaStarters::Cause(Make(1, Kind::Loot, Scope::Say, T0, "ignored")) == Sentence(Kind::Loot),
          "loot: a kind without a lead takes no detail");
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
    Check(reader.Take(7, inbox.Since(7, 0), T0 + 1, 0, 2, Idle, Always).turns.size() == 1,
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
    for (uint32_t bot = 1; bot <= 4; ++bot)
        inbox.Push(7, Make(bot, Kind::Level, Scope::Say, T0));
    OllamaStarters::Pass pass = reader.Take(7, inbox.Since(7, 0), T0 + 1, 1, 2, Idle, Always);
    Check(pass.turns.size() == 1 && pass.capped == 3, "cap: one in flight, cap 2: one more turn, three capped");

    inbox.Push(7, Make(5, Kind::Level, Scope::Say, T0));
    inbox.Push(7, Make(6, Kind::Level, Scope::Say, T0));
    inbox.Push(7, Make(6, Kind::Kill, Scope::Say, T0));
    pass = reader.Take(7, inbox.Since(7, reader.Mark(7)), T0 + 1, 0, 8, [](uint32_t bot) { return bot == 5; }, Always);
    Check(pass.turns.size() == 1 && pass.turns[0].bot == 6 && pass.busy == 2,
          "busy: a busy bot and a bot's second offer in one pass make no turn");

    inbox.Push(7, Make(9, Kind::Level, Scope::Say, T0));
    pass = reader.Take(7, inbox.Since(7, reader.Mark(7)), T0 + OllamaStarters::STALE_MS + 1, 0, 8, Idle, Always);
    Check(pass.turns.empty() && pass.stale == 1, "stale: an old entry makes no turn");

    inbox.Push(7, Make(9, Kind::Answer, Scope::Whisper, T0, std::string(200, 'x')));
    std::vector<Entry> const last = inbox.Since(7, reader.Mark(7));
    Check(last.size() == 1 && last[0].Detail.size() == DETAIL_MAX, "detail: bounded");
    Check(inbox.Since(7, 0).size() == QUEUE_CAP, "inbox: at most QUEUE_CAP per listener");
    inbox.Forget(7);
    Check(inbox.Since(7, 0).empty(), "inbox: a listener's logout forgets its queue");

    reader.Retain({8});
    Check(reader.Mark(7) == 0, "reader: a listener gone forgets its mark");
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
    auto const busy = [&held](uint32_t bot) { return held && bot == 4; };
    inbox.Push(7, Make(4, Kind::Wish, Scope::Party, T0, "errand"));
    OllamaStarters::Pass pass = reader.Take(7, inbox.Since(7, reader.Mark(7)), T0 + 1, 0, 2, busy, Always);
    Check(pass.turns.empty() && pass.waiting == 1 && pass.busy == 0 && reader.Waits(7) == 1,
          "announce: a busy bot's wish waits");
    held = false;
    inbox.Push(7, Make(4, Kind::Kill, Scope::Say, T0 + 100));
    pass = reader.Take(7, inbox.Since(7, reader.Mark(7)), T0 + 200, 0, 2, busy, Always);
    Check(pass.turns.size() == 1 && pass.turns[0].entry.StarterKind == Kind::Wish && pass.busy == 1 &&
              reader.Waits(7) == 0,
          "announce: said at the next pass, before the new chatter");
    if (pass.turns.size() != 1)
        return;

    // Refused for now (the conversation waits for an answer): it comes back, chatter does not
    OllamaStarters::Turn const wish = pass.turns[0];
    reader.Return(7, wish, false);
    OllamaStarters::Turn kill = wish;
    kill.entry.StarterKind = Kind::Kill;
    reader.Return(7, kill, false);
    Check(reader.Waits(7) == 1, "return: the announcement waits again, chatter is gone");
    pass = reader.Take(7, {}, T0 + 300, 0, 2, Idle, Always);
    Check(pass.turns.size() == 1 && !pass.turns[0].ceiled, "return: offered again with no new entry");
    reader.Return(7, pass.turns.empty() ? wish : pass.turns[0], true);
    pass = reader.Take(7, {}, T0 + 400, 2, 2, Idle, Always);
    Check(pass.turns.empty() && pass.waiting == 1, "cap: an announcement waits at the cap");
    pass = reader.Take(7, {}, T0 + 500, 0, 2, Idle, Always);
    Check(pass.turns.size() == 1 && pass.turns[0].ceiled, "ceiling: the entry remembers it was counted");

    reader.Return(7, wish, false);
    pass = reader.Take(7, {}, T0 + OllamaStarters::ANNOUNCE_MS, 0, 2, Idle, Always);
    Check(pass.turns.size() == 1 && pass.unheard.empty(), "age: still said at ANNOUNCE_MS");
    reader.Return(7, wish, false);
    pass = reader.Take(7, {}, T0 + OllamaStarters::ANNOUNCE_MS + 1, 0, 2, Idle, Always);
    Check(pass.turns.empty() && pass.unheard.size() == 1 && reader.Waits(7) == 0, "age: after it, unheard");

    reader.Return(7, wish, false);
    pass = reader.Take(7, {}, T0 + 600, 0, 2, Idle, [](Entry const&) { return false; });
    Check(pass.turns.empty() && pass.unheard.empty() && reader.Waits(7) == 0, "truth: an untrue one is let go");

    reader.Return(7, wish, false);
    reader.Retain({8});
    Check(reader.Waits(7) == 0, "reader: a listener gone forgets what waited");
}

// The invariants over generated sequences of entries, busy bots, refusals and answers: every announcement ends said,
// no longer true or unheard, never twice and never after ANNOUNCE_MS; one bot never holds two turns; the cap holds
void Sequences()
{
    constexpr uint32_t BOTS = 4;
    constexpr uint32_t LISTENERS = 2;
    constexpr Kind KINDS[] = {Kind::Wish, Kind::Suggest, Kind::Ask, Kind::Answer, Kind::Kill, Kind::Loot};
    bool once = true, inTime = true, oneEach = true, capHeld = true, all = true, fresh = true;
    uint32_t said = 0, untrue = 0, unheard = 0;
    for (uint32_t seed = 1; seed <= 400; ++seed)
    {
        std::mt19937 random(seed);
        auto const roll = [&random](uint32_t bound) { return random() % bound; };
        uint32_t const cap = 1 + roll(3);
        Reader reader;
        std::map<uint32_t, uint32_t> turns;  // bot -> passes until its turn is answered
        std::map<uint64_t, uint32_t> ends;   // announcement's Seq -> how often it ended
        std::set<uint64_t> announced, offered, gone;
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
                }
                auto const busy = [&turns](uint32_t bot) { return turns.count(bot) != 0; };
                auto const still = [&](Entry const& entry)
                {
                    if (step < 60 && !roll(12) && gone.insert(entry.Seq).second)
                        ++ends[entry.Seq];
                    return gone.count(entry.Seq) == 0;
                };
                OllamaStarters::Pass const pass = reader.Take(listener, entries, now,
                                                              static_cast<uint32_t>(turns.size()), cap, busy, still);
                for (Entry const& entry : pass.unheard)
                {
                    ++ends[entry.Seq];
                    ++unheard;
                }
                for (OllamaStarters::Turn const& turn : pass.turns)
                {
                    if (!OllamaStarters::Announces(turn.entry.StarterKind))
                    {
                        fresh = fresh && offered.insert(turn.entry.Seq).second &&
                                now <= turn.entry.AtMs + OllamaStarters::STALE_MS;
                    }
                    oneEach = oneEach && !turns.count(turn.bot);
                    inTime = inTime && now <= turn.entry.AtMs + OllamaStarters::ANNOUNCE_MS;
                    if (step < 60 && !roll(4))
                    {
                        reader.Return(listener, turn, !roll(2));
                        continue;
                    }
                    turns[turn.bot] = 1 + roll(6);
                    capHeld = capHeld && turns.size() <= cap;
                    if (OllamaStarters::Announces(turn.entry.StarterKind))
                    {
                        ++ends[turn.entry.Seq];
                        ++said;
                    }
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
    Check(fresh, "sequences: chatter is offered once and never stale");
    Check(said > 100 && untrue > 100 && unheard > 100, "sequences: all three ends are met");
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
    Announcements();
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
