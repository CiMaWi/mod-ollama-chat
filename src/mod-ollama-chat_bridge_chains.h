#ifndef MOD_OLLAMA_CHAT_BRIDGE_CHAINS_H
#define MOD_OLLAMA_CHAT_BRIDGE_CHAINS_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "mod-ollama-chat_bridge_starters.h"

// Living conversation LC29c: how long bots may talk to each other. A bot's line that went out (a reply to a person, a
// starter's line, an answer to another bot) may go to the router, which may name one bot to answer it; those lines are
// a chain. Judge is the whole rule, asked before each of a chain's steps; Talk keeps what it is asked with. Pure,
// without game types: tests/bridge-chains-selftest.cpp searches random conversations for a line that breaks it.
// The invariants, whatever the router answers and however late or often:
// - a chain holds at most `bound` lines (OllamaChat.BotConversation.MaxChainDepth);
// - a line gets at most one answer, so a chain never branches;
// - no bot answers its own line, nor the same bot twice in a chain;
// - nothing is routed, answered or said where no person hears the scope;
// - a person's line in the scope ends every chain that began before it;
// - at most CHATTER_PER_MINUTE lines of chatter and of answers between bots go out per scope in any minute.
namespace OllamaChains
{
using OllamaStarters::Chatter;

// MaxChainDepth's default: a bot's line and one answer
constexpr uint32_t DEFAULT_LINES = 2;

struct Line
{
    uint32_t bot = 0;
    uint32_t answers = 0;  // the bot whose line it answers; 0: a person's line, or a starter
};

// The lines said so far, by value: the route request and the turn that answers it carry their own copy. What the
// copies share (which line has its answer) Talk keeps by the id
struct Chain
{
    uint64_t id = 0;
    std::string scope;  // the module's conversation scope key
    uint64_t beganMs = 0;
    uint64_t lastMs = 0;
    std::vector<Line> lines;
};

enum class Step
{
    Route,   // send the chain's last line to the router
    Answer,  // open the turn of the bot it named
    Say      // let that turn's line go out
};

enum class Stop
{
    None,
    Unheard,  // no person hears the scope
    Person,   // a person spoke since the chain began, or a person's line waits for its answer
    Depth,    // the chain is full
    Budget,   // the scope's minute is spent
    Stale,    // the line to answer is older than STALE_MS
    Taken,    // the line has its answer, said or under way
    Itself,   // the bot's own line
    Twice,    // the bot answered that bot in this chain before
    Closed    // the turn could not be opened
};

// The log's word
inline char const* Word(Stop stop)
{
    switch (stop)
    {
        case Stop::Unheard:
            return "unheard";
        case Stop::Person:
            return "person";
        case Stop::Depth:
            return "depth";
        case Stop::Budget:
            return "budget";
        case Stop::Stale:
            return "stale";
        case Stop::Taken:
            return "taken";
        case Stop::Itself:
            return "itself";
        case Stop::Twice:
            return "twice";
        case Stop::Closed:
            return "closed";
        default:
            return "none";
    }
}

// What the rule needs of the scope
struct Scope
{
    bool heard = false;     // a person perceives it now
    bool waits = false;     // a person's line in it waits for its answer
    bool taken = false;     // the chain's last line has its answer
    uint64_t personMs = 0;  // when a person last spoke in it; 0: not lately
    uint32_t chatter = 0;   // Chatter::Count
};

// bot: who would answer (Answer, Say)
inline Stop Judge(Step step, Chain const& chain, uint32_t bot, Scope const& scope, uint32_t bound, uint64_t nowMs)
{
    if (!scope.heard)
        return Stop::Unheard;

    if (scope.waits || scope.personMs >= chain.beganMs)
        return Stop::Person;

    if (chain.lines.empty() || chain.lines.size() >= bound)
        return Stop::Depth;

    // The turn's own place is already counted when its line goes out
    if (step != Step::Say && scope.chatter >= OllamaStarters::CHATTER_PER_MINUTE)
        return Stop::Budget;

    if (step == Step::Route)
        return Stop::None;

    if (step == Step::Answer && nowMs > chain.lastMs + OllamaStarters::STALE_MS)
        return Stop::Stale;

    if (step == Step::Answer && scope.taken)
        return Stop::Taken;

    uint32_t const last = chain.lines.back().bot;
    if (!bot || bot == last)
        return Stop::Itself;

    bool const twice = std::any_of(chain.lines.begin(), chain.lines.end(),
                                   [&](Line const& line) { return line.bot == bot && line.answers == last; });
    return twice ? Stop::Twice : Stop::None;
}

// World thread only. chatter: the starters' own (Reader::Said), so both share one budget
class Talk
{
public:
    explicit Talk(Chatter& chatter) : _chatter(chatter) {}

    // A person spoke in the scope, to a bot or not
    void Person(std::string const& scope, uint64_t nowMs)
    {
        // A chain's next step follows within a turn's life, so an older mark can stop nothing any more
        std::erase_if(_persons,
                      [nowMs](auto const& mark) { return nowMs >= mark.second + OllamaStarters::CHATTER_WINDOW_MS; });
        _persons[scope] = nowMs;
    }

    // A bot's reply to a person or a starter's line went out; chatter: a starter's that holds a place in the budget
    Chain Began(std::string const& scope, uint32_t bot, bool chatter, uint64_t nowMs)
    {
        if (chatter)
            _chatter.WentOut(scope, bot, nowMs);
        return {++_lastId, scope, nowMs, nowMs, {{bot, 0}}};
    }

    Stop Route(Chain const& chain, bool heard, bool waits, uint32_t bound, uint64_t nowMs) const
    {
        return Judge(Step::Route, chain, 0, Facts(chain, heard, waits, nowMs), bound, nowMs);
    }

    // The router named the bot; open(): submits its turn, false when it cannot. Only an opened turn takes a place and
    // the line it answers; the line stays taken when the turn then says nothing
    template <class Open>
    Stop Answer(Chain const& chain, uint32_t bot, bool heard, bool waits, uint32_t bound, uint64_t nowMs,
                Open const& open)
    {
        Stop const stop = Judge(Step::Answer, chain, bot, Facts(chain, heard, waits, nowMs), bound, nowMs);
        if (stop != Stop::None)
            return stop;

        if (!open())
            return Stop::Closed;

        _chatter.Opened(chain.scope, bot, {}, nowMs);
        // An older mark's line is stale, so it can stop nothing any more
        std::erase_if(_taken,
                      [nowMs](auto const& mark) { return nowMs > mark.second.atMs + OllamaStarters::STALE_MS; });
        _taken[chain.id] = {chain.lines.size(), nowMs};
        return Stop::None;
    }

    // Before the turn's line goes out
    Stop Say(Chain const& chain, uint32_t bot, bool heard, bool waits, uint32_t bound, uint64_t nowMs) const
    {
        return Judge(Step::Say, chain, bot, Facts(chain, heard, waits, nowMs), bound, nowMs);
    }

    // It went out: the chain goes on with it
    void Said(Chain& chain, uint32_t bot, uint64_t nowMs)
    {
        _chatter.WentOut(chain.scope, bot, nowMs);
        chain.lines.push_back({bot, chain.lines.back().bot});
        chain.lastMs = nowMs;
    }

private:
    Scope Facts(Chain const& chain, bool heard, bool waits, uint64_t nowMs) const
    {
        auto const person = _persons.find(chain.scope);
        auto const taken = _taken.find(chain.id);
        return {heard, waits, taken != _taken.end() && taken->second.lines >= chain.lines.size(),
                person == _persons.end() ? 0 : person->second, _chatter.Count(chain.scope, nowMs)};
    }

    // The chain's length when its last line got its answer, and when that answer's turn opened
    struct Mark
    {
        std::size_t lines;
        uint64_t atMs;
    };

    Chatter& _chatter;
    std::unordered_map<std::string, uint64_t> _persons;
    std::unordered_map<uint64_t, Mark> _taken;  // by the chain's id
    uint64_t _lastId = 0;
};
}  // namespace OllamaChains

#endif  // MOD_OLLAMA_CHAT_BRIDGE_CHAINS_H
