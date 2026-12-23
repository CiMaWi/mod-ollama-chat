// Living conversation LC29c: how long bots talk to each other (src/mod-ollama-chat_bridge_chains.h over the starters'
// reader and its budget). A search plays random conversations (persons, starters, replies, a router that names anyone,
// late, twice or the speaker itself, listeners who come and go, turns that fail or never answer) and checks every line
// that goes out against its own record of them, so a broken rule is a counterexample with its seed. Then the few
// conversations a reader wants to see spelled out.

#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "mod-ollama-chat_bridge_chains.h"

namespace
{
using namespace OllamaChains;
using OllamaStarters::CHATTER_PER_MINUTE;
using OllamaStarters::CHATTER_WINDOW_MS;
using OllamaStarters::STALE_MS;
using OllamaStarters::TURN_LIFE_MS;

int g_checks = 0;
int g_failed = 0;
std::string g_first;  // the first failure, for the last line the runner shows

void Check(bool ok, std::string const& what)
{
    ++g_checks;
    if (!ok)
    {
        if (!g_failed++)
            g_first = what;
        std::printf("FAIL %s\n", what.c_str());
    }
}

// What the search saw, so a search that never reaches a rule fails too
struct Seen
{
    uint64_t lines = 0;
    uint64_t answers = 0;
    uint64_t full = 0;        // chains that reached their bound
    uint64_t fullMinute = 0;  // lines that filled a scope's minute
    std::map<Stop, uint64_t> routes;
    std::map<Stop, uint64_t> opens;
    std::map<Stop, uint64_t> says;
};

// One line that went out, as the search records it: the parent is the line it answers
struct Out
{
    int scope;
    uint32_t bot;
    int parent;
    uint64_t atMs;
    bool budgeted;
    int root;  // the chain's first line
    bool routed = false;
};

struct Routed
{
    Chain chain;
    int line;
};

struct Turn
{
    int scope;
    uint32_t bot;
    uint64_t openedMs;
    bool chatter;
    int line;  // the line it answers; -1: a starter's or a person's turn
    Chain chain;
};

class Search
{
public:
    Search(uint32_t seed, Seen& seen) : _random(seed), _seed(seed), _seen(seen), _talk(_reader.Said())
    {
        _bound = 1 + Pick(5);
        _nowMs = 1000000;
        for (bool& heard : _heard)
            heard = true;
        // Some conversations hurry, so that chains grow long; others crawl over the windows' edges
        _hurry = Pick(2) == 0;
    }

    // The counterexample's text, empty when there is none
    std::string Run()
    {
        for (int step = 0; step < 250 && _fault.empty(); ++step)
        {
            Pass();
            switch (Pick(12))
            {
                case 0:
                    if (Pick(4) == 0)
                        Person();
                    break;
                case 1:
                    if (Pick(4) == 0)
                        _heard[Pick(SCOPES)] = Pick(4) != 0;
                    break;
                case 2:
                    Starter();
                    break;
                case 3:
                    _turns.push_back({Pick(SCOPES), Bot(), _nowMs, false, -1, {}});
                    break;
                case 4:
                case 5:
                case 6:
                case 7:
                    RouterAnswers();
                    break;
                default:
                    LineOut();
            }
            if (!_fault.empty())
                return "seed " + std::to_string(_seed) + " step " + std::to_string(step) + " bound " +
                       std::to_string(_bound) + ": " + _fault;
        }
        return {};
    }

private:
    static constexpr int SCOPES = 2;
    static constexpr uint32_t BOTS = 4;
    static constexpr StarterRules::Kind CHATTER[] = {StarterRules::Kind::Kill, StarterRules::Kind::Quest,
                                                     StarterRules::Kind::Level, StarterRules::Kind::Visit,
                                                     StarterRules::Kind::Loot};

    int Pick(int count) { return std::uniform_int_distribution<int>(0, count - 1)(_random); }
    uint32_t Bot() { return 1 + static_cast<uint32_t>(Pick(BOTS)); }
    static std::string Key(int scope) { return "scope-" + std::to_string(scope); }

    void Pass()
    {
        static constexpr uint64_t SLOW[] = {0,     1,     500,   3000,  STALE_MS - 1,          STALE_MS,
                                            15001, 29999, 30000, 45000, CHATTER_WINDOW_MS - 1, CHATTER_WINDOW_MS};
        static constexpr uint64_t QUICK[] = {0, 1, 200, 1500};
        _nowMs += _hurry || Pick(3) ? QUICK[Pick(std::size(QUICK))] : SLOW[Pick(std::size(SLOW))];
        std::erase_if(_turns, [this](Turn const& turn) { return _nowMs > turn.openedMs + TURN_LIFE_MS; });
    }

    void Person()
    {
        int const scope = Pick(SCOPES);
        _persons.push_back({scope, _nowMs});
        _talk.Person(Key(scope), _nowMs);
        _waits[scope] = Pick(3) == 0;
    }

    bool Waits(int scope)
    {
        if (_waits[scope] && Pick(3) == 0)
            _waits[scope] = false;
        return _waits[scope];
    }

    // One to three offers through the starters' own reader: chatter and asking kinds, some turns failing to open
    void Starter()
    {
        int const scope = Pick(SCOPES);
        std::vector<StarterRules::Entry> entries;
        for (int count = 1 + Pick(3); count; --count)
        {
            StarterRules::Entry entry;
            entry.Bot = Bot();
            entry.StarterKind = Pick(4) ? CHATTER[Pick(std::size(CHATTER))] : StarterRules::Kind::Answer;
            entry.Where = scope ? StarterRules::Scope::Party : StarterRules::Scope::Say;
            entry.AtMs = _nowMs;
            entry.Seq = ++_seq;
            entry.Detail = "thing_" + std::to_string(Pick(8));
            entries.push_back(entry);
        }
        auto const open = [&](OllamaStarters::Turn const& turn)
        {
            if (Pick(5) == 0)
                return Pick(2) ? OllamaStarters::Opening::Refused : OllamaStarters::Opening::Later;
            bool const chatter = turn.cause.find("Your answer") == std::string::npos;
            // An asking kind that waited may be of the other scope
            _turns.push_back({turn.where == StarterRules::Scope::Party ? 1 : 0, turn.bot, _nowMs, chatter, -1, {}});
            return OllamaStarters::Opening::Opened;
        };
        _reader.Take(
            1, entries, _nowMs, 0, 8, [](uint32_t) { return false; }, [](StarterRules::Entry const&) { return true; },
            [scope](StarterRules::Scope) { return Key(scope); },
            [this](std::string const& key) { return Waits(key == Key(1) ? 1 : 0); }, open,
            [](uint64_t, std::vector<OllamaStarters::Turn>&) { return false; });
    }

    // The router answers any line it was ever sent, in any order, with any bot; an answered one may come again
    void RouterAnswers()
    {
        if (_routes.empty())
            return;
        std::size_t const index =
            Pick(4) ? _routes.size() - 1 : static_cast<std::size_t>(Pick(static_cast<int>(_routes.size())));
        Routed const routed = _routes[index];
        int const scope = _lines[routed.line].scope;
        // Half the time the bot the line answered, so that two go back and forth
        uint32_t const back = routed.chain.lines.back().answers;
        uint32_t const bot = back && Pick(2) ? back : Bot();
        auto const open = [&]
        {
            if (Pick(6) == 0)
                return false;
            _turns.push_back({scope, bot, _nowMs, true, routed.line, routed.chain});
            return true;
        };
        ++_seen.opens[_talk.Answer(routed.chain, bot, _heard[scope], Waits(scope), _bound, _nowMs, open)];
        if (Pick(3) == 0)
            _routes.erase(_routes.begin() + static_cast<std::ptrdiff_t>(index));
    }

    void LineOut()
    {
        if (_turns.empty())
            return;
        std::size_t const index = static_cast<std::size_t>(Pick(static_cast<int>(_turns.size())));
        Turn turn = _turns[index];
        _turns.erase(_turns.begin() + static_cast<std::ptrdiff_t>(index));
        bool const heard = _heard[turn.scope];
        bool const waits = Waits(turn.scope);
        if (turn.line < 0)
        {
            if (!heard)
                return;
            turn.chain = _talk.Began(Key(turn.scope), turn.bot, turn.chatter, _nowMs);
        }
        else
        {
            Stop const stop = _talk.Say(turn.chain, turn.bot, heard, waits, _bound, _nowMs);
            ++_seen.says[stop];
            if (stop != Stop::None)
                return;
            _talk.Said(turn.chain, turn.bot, _nowMs);
        }

        int const line = static_cast<int>(_lines.size());
        _lines.push_back(
            {turn.scope, turn.bot, turn.line, _nowMs, turn.chatter, turn.line < 0 ? line : _lines[turn.line].root});
        ++_seen.lines;
        Judge(line, waits);

        // The listener may leave between the line and the route
        _heard[turn.scope] = Pick(20) != 0;
        Stop const stop = _talk.Route(turn.chain, _heard[turn.scope], waits, _bound, _nowMs);
        ++_seen.routes[stop];
        if (stop != Stop::None)
            return;
        if (!_heard[turn.scope])
            _fault = "a line is routed where no person hears it";
        _lines[line].routed = true;
        _routes.push_back({turn.chain, line});
    }

    // The invariants, from the record alone
    void Judge(int line, bool waits)
    {
        Out const& out = _lines[line];
        if (!_heard[out.scope])
            _fault = "a line where no person hears it";

        uint32_t inMinute = 0;
        for (Out const& other : _lines)
            inMinute += other.budgeted && other.scope == out.scope && _nowMs - other.atMs < CHATTER_WINDOW_MS;
        if (inMinute > CHATTER_PER_MINUTE)
            _fault = std::to_string(inMinute) + " lines in the scope's minute";
        _seen.fullMinute += out.budgeted && inMinute == CHATTER_PER_MINUTE;

        if (out.parent < 0)
            return;

        ++_seen.answers;
        uint32_t const answered = _lines[out.parent].bot;
        if (answered == out.bot)
            _fault = "a bot answers itself";
        if (!_lines[out.parent].routed)
            _fault = "an answer to a line that was never routed";
        if (waits)
            _fault = "an answer beside a person's waiting line";

        // The whole chain, not only this line's own ancestors: a second answer to one line counts too
        uint32_t depth = 0;
        for (int other = 0; other <= line; ++other)
        {
            if (_lines[other].root != out.root)
                continue;

            ++depth;
            int const parent = _lines[other].parent;
            if (other == line || parent < 0)
                continue;
            if (parent == out.parent)
                _fault = "a line is answered twice";
            if (_lines[other].bot == out.bot && _lines[parent].bot == answered)
                _fault = "a bot answers the same bot twice in a chain";
        }
        if (depth > _bound)
            _fault = "a chain of " + std::to_string(depth) + " lines";
        _seen.full += depth == _bound;
        for (auto const& [scope, atMs] : _persons)
            if (scope == out.scope && atMs >= _lines[out.root].atMs)
                _fault = "an answer after a person spoke";
    }

    std::mt19937 _random;
    uint32_t _seed;
    Seen& _seen;
    OllamaStarters::Reader _reader;
    Talk _talk;
    uint32_t _bound = 0;
    uint64_t _nowMs = 0;
    uint64_t _seq = 0;
    bool _hurry = false;
    bool _heard[SCOPES] = {};
    bool _waits[SCOPES] = {};
    std::vector<std::pair<int, uint64_t>> _persons;
    std::vector<Out> _lines;
    std::vector<Routed> _routes;
    std::vector<Turn> _turns;
    std::string _fault;
};

void SearchForACounterexample()
{
    Seen seen;
    std::string fault;
    uint32_t seed = 0;
    for (; seed < 20000 && fault.empty(); ++seed)
        fault = Search(seed, seen).Run();
    Check(fault.empty(), "search: counterexample: " + fault);
    if (!fault.empty())
        return;

    std::printf("search: %u conversations, %llu lines, %llu answers, %llu full chains, %llu full minutes\n", seed,
                static_cast<unsigned long long>(seen.lines), static_cast<unsigned long long>(seen.answers),
                static_cast<unsigned long long>(seen.full), static_cast<unsigned long long>(seen.fullMinute));
    Check(seen.answers > 10000 && seen.full > 1000 && seen.fullMinute > 1000, "search: chains and minutes fill up");
    for (Stop const stop : {Stop::None, Stop::Unheard, Stop::Person, Stop::Depth, Stop::Budget})
        Check(seen.routes[stop] > 100,
              "search: every reason not to route occurs: " + std::to_string(static_cast<int>(stop)) + " " +
                  std::to_string(seen.routes[stop]) + " times");
    for (Stop const stop : {Stop::None, Stop::Unheard, Stop::Person, Stop::Budget, Stop::Stale, Stop::Taken,
                            Stop::Itself, Stop::Twice, Stop::Closed})
        Check(seen.opens[stop] > 100,
              "search: every reason not to answer occurs: " + std::to_string(static_cast<int>(stop)) + " " +
                  std::to_string(seen.opens[stop]) + " times");
    for (Stop const stop : {Stop::None, Stop::Unheard, Stop::Person})
        Check(seen.says[stop] > 100,
              "search: every reason to hold an answer back occurs: " + std::to_string(static_cast<int>(stop)) + " " +
                  std::to_string(seen.says[stop]) + " times");
}

bool Opens() { return true; }

// Anna's line is answered once by Bert, then silence: the default bound
void TwoLinesThenSilence()
{
    OllamaStarters::Reader reader;
    Talk talk(reader.Said());
    uint64_t const at = 1000000;
    Chain chain = talk.Began("party", 1, false, at);
    Check(talk.Route(chain, true, false, DEFAULT_LINES, at) == Stop::None, "chain: a bot's line is routed");
    Check(talk.Answer(chain, 1, true, false, DEFAULT_LINES, at + 1000, Opens) == Stop::Itself, "chain: not by itself");
    Check(talk.Answer(chain, 2, true, false, DEFAULT_LINES, at + 1000, Opens) == Stop::None, "chain: another answers");
    Check(talk.Say(chain, 2, true, false, DEFAULT_LINES, at + 4000) == Stop::None, "chain: its line goes out");
    talk.Said(chain, 2, at + 4000);
    Check(chain.lines.size() == 2 && chain.lines[1].answers == 1, "chain: it holds both lines");
    Check(talk.Route(chain, true, false, DEFAULT_LINES, at + 4000) == Stop::Depth, "chain: then silence");
    Check(talk.Route(chain, true, false, 3, at + 4000) == Stop::None, "chain: a wider bound goes on");
    Check(talk.Route(talk.Began("party", 1, false, at), true, false, 0, at) == Stop::Depth, "chain: bound 0, no talk");
}

// The router's answer comes twice, before and after the first one is said: one line, one answer
void OneAnswerToALine()
{
    OllamaStarters::Reader reader;
    Talk talk(reader.Said());
    uint64_t const at = 1000000;
    Chain const routed = talk.Began("party", 1, false, at);
    auto const fails = [] { return false; };
    Check(talk.Answer(routed, 2, true, false, 3, at, fails) == Stop::Closed, "taken: a turn that fails takes nothing");
    Chain said = routed;
    Check(talk.Answer(routed, 2, true, false, 3, at + 1000, Opens) == Stop::None, "taken: the first answer opens");
    Check(talk.Answer(routed, 3, true, false, 3, at + 2000, Opens) == Stop::Taken, "taken: not another beside it");
    talk.Said(said, 2, at + 3000);
    Check(talk.Answer(routed, 2, true, false, 3, at + 4000, Opens) == Stop::Taken, "taken: nor once it is said");
    Chain const other = talk.Began("party", 4, false, at + 4000);
    Check(talk.Answer(other, 2, true, false, 3, at + 4000, Opens) == Stop::None, "taken: another chain is free");
    Check(talk.Answer(said, 1, true, false, 3, at + 5000, Opens) == Stop::None, "taken: the answer may be answered");
}

// A person speaks while Bert's answer is under way: it is not said; the reply to the person begins a new chain
void ThePersonWins()
{
    OllamaStarters::Reader reader;
    Talk talk(reader.Said());
    uint64_t const at = 1000000;
    Chain const chain = talk.Began("party", 1, false, at);
    Check(talk.Answer(chain, 2, true, false, 3, at + 1000, Opens) == Stop::None, "person: an answer is under way");
    talk.Person("say", at + 2000);
    Check(talk.Say(chain, 2, true, false, 3, at + 3000) == Stop::None, "person: another scope's person stops nothing");
    talk.Person("party", at + 2000);
    Check(talk.Say(chain, 2, true, false, 3, at + 3000) == Stop::Person, "person: the answer stays unsaid");
    Check(talk.Route(chain, true, false, 3, at + 3000) == Stop::Person, "person: the chain is over");
    Chain const next = talk.Began("party", 1, false, at + 5000);
    Check(talk.Route(next, true, false, 3, at + 5000) == Stop::None, "person: the reply begins a new chain");
    Check(talk.Route(next, true, true, 3, at + 5000) == Stop::Person, "person: a second waiting line ends it");
}

// The scope's minute is shared with the starters and counts from the line, not from its turn's opening
void OneBudget()
{
    OllamaStarters::Reader reader;
    Talk talk(reader.Said());
    uint64_t const at = 1000000;
    Chain const chain = talk.Began("party", 1, false, at);
    for (uint32_t bot = 11; bot < 11 + CHATTER_PER_MINUTE; ++bot)
        reader.Said().Opened("party", bot, "cause " + std::to_string(bot), at);
    Check(talk.Route(chain, true, false, 3, at) == Stop::Budget, "budget: the starters' turns spent it");
    talk.Began("party", 11, true, at + 20000);
    Chain const later = talk.Began("party", 1, false, at + CHATTER_WINDOW_MS);
    Check(reader.Said().Count("party", at + CHATTER_WINDOW_MS) == 1 &&
              talk.Route(later, true, false, 3, at + CHATTER_WINDOW_MS) == Stop::None,
          "budget: a line that went out late counts a minute from then");
}
}  // namespace

int main()
{
    SearchForACounterexample();
    TwoLinesThenSilence();
    OneAnswerToALine();
    ThePersonWins();
    OneBudget();
    if (g_failed)
    {
        std::printf("FAILED %d of %d bot chain checks: %s\n", g_failed, g_checks, g_first.c_str());
        return 1;
    }
    std::printf("PASS %d bot chain checks\n", g_checks);
    return 0;
}
