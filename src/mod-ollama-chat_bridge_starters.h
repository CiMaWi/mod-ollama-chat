#ifndef MOD_OLLAMA_CHAT_BRIDGE_STARTERS_H
#define MOD_OLLAMA_CHAT_BRIDGE_STARTERS_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "BridgeTexts.h"
#include "StarterRules.h"

// Groups-2 GR21 (living conversation's LC28b, module part): a starter the game offered a listener (mod-playerbots
// StarterMgr, its inbox StarterInbox.h) becomes one cause turn: the bot speaks without anyone addressing it. Pure,
// without game types, so tests/bridge-starters-selftest.cpp proves it. The world thread (OllamaChat_BridgeStarters,
// bridge_adapter.cpp) reads each listener's entries after its mark, resolves the bot, the listener and the channel
// and submits the turns this file picks; the workers see only the request's strings and ids. One bot gets at most
// one turn at a time and the module at most `cap` at once.
//
// LC28b: chatter (every kind but the asking ones) is bounded per scope (the module's conversation scope key):
// - one cause (kind and sentence) offered to several bots is one spoken turn: not said again for STALE_MS;
// - at most CHATTER_PER_MINUTE turns open in a minute;
// - none opens while a person's line in the scope waits for its answer.
// The asking kinds (wish, suggest, answer, ask) are exempt and are looked at first, so chatter never takes their
// place under the cap. No router yet: the first bot offered a cause that can open speaks.
namespace OllamaStarters
{
// An entry older than this is no longer something the bot "just" did (the world thread reads every tick)
constexpr uint64_t STALE_MS = 15000;
// OllamaChat.StarterTurns' default: the most cause turns in flight at once
constexpr uint32_t DEFAULT_TURNS = 2;
// The most chatter turns one scope hears in CHATTER_WINDOW_MS
constexpr uint32_t CHATTER_PER_MINUTE = 3;
constexpr uint64_t CHATTER_WINDOW_MS = 60000;
// The longest a turn waits for its line; under the window, so a turn's place outlives its wait
constexpr int64_t TURN_LIFE_MS = 30000;
static_assert(static_cast<uint64_t>(TURN_LIFE_MS) < CHATTER_WINDOW_MS);

struct Turn
{
    uint32_t bot = 0;
    StarterRules::Scope where = StarterRules::Scope::Say;  // say, party, whisper (to the listener), yell
    std::string cause;
};

struct Pass
{
    std::vector<Turn> turns;  // the turns that opened
    uint32_t stale = 0;       // older than STALE_MS
    uint32_t busy = 0;        // the bot holds a turn (its conversation, a cause turn, an earlier turn of this pass)
    uint32_t capped = 0;      // past the cap on cause turns at once
    uint32_t grouped = 0;     // chatter whose cause is already spoken for
    uint32_t budgeted = 0;    // chatter past the scope's budget
    uint32_t waiting = 0;     // chatter dropped: a person's line in the scope waits for its answer
};

// Wish, suggest, answer and ask want something of the listener; the other kinds are chatter
inline bool Asking(StarterRules::Kind kind)
{
    return kind == StarterRules::Kind::Wish || kind == StarterRules::Kind::Suggest ||
           kind == StarterRules::Kind::Answer || kind == StarterRules::Kind::Ask;
}

// Nothing is read with the module off, without a selected bridge or with nobody online
inline bool ShouldRead(bool moduleEnabled, bool bridgeSelected, bool online)
{
    return moduleEnabled && bridgeSelected && online;
}

// The starter's sentence (BridgeTexts::Starters), and its detail word after the kind's lead
inline std::string Cause(StarterRules::Entry const& entry)
{
    std::size_t const index = static_cast<std::size_t>(entry.StarterKind);
    if (index >= StarterRules::KIND_COUNT)
        return {};

    std::string cause = BridgeTexts::Starters::SENTENCES[index];
    std::string_view const lead = BridgeTexts::Starters::DETAIL_LEADS[index];
    if (lead.empty() || entry.Detail.empty())
        return cause;

    cause.append(" ").append(lead).append(" ");
    for (char const letter : entry.Detail)
        cause.push_back(letter == '_' ? ' ' : letter);
    cause.push_back('.');
    return cause;
}

// The chatter of the last minute by scope: the starters' and the answers between bots (LC29c, bridge_chains.h). A turn
// takes its place when it opens; from when its line goes out the place holds for the window, so no minute hears more
// than CHATTER_PER_MINUTE lines. World thread only.
class Chatter
{
public:
    // cause: the starter's sentence; empty for an answer between bots
    void Opened(std::string const& scope, uint32_t bot, std::string const& cause, uint64_t nowMs)
    {
        Forget(nowMs);
        _places.push_back({scope, bot, cause, nowMs, false});
    }

    void WentOut(std::string const& scope, uint32_t bot, uint64_t nowMs)
    {
        for (Place& place : _places)
            if (!place.out && place.bot == bot && place.scope == scope)
            {
                place.out = true;
                place.atMs = nowMs;
                return;
            }
    }

    uint32_t Count(std::string const& scope, uint64_t nowMs) const
    {
        return static_cast<uint32_t>(
            std::count_if(_places.begin(), _places.end(), [&](Place const& place)
                          { return place.scope == scope && nowMs < place.atMs + CHATTER_WINDOW_MS; }));
    }

    bool Spoken(std::string const& scope, std::string const& cause, uint64_t nowMs) const
    {
        return std::any_of(_places.begin(), _places.end(), [&](Place const& place)
                           { return place.scope == scope && place.cause == cause && nowMs < place.atMs + STALE_MS; });
    }

private:
    struct Place
    {
        std::string scope;
        uint32_t bot;
        std::string cause;
        uint64_t atMs;  // opened, then went out
        bool out;
    };

    void Forget(uint64_t nowMs)
    {
        std::erase_if(_places, [nowMs](Place const& place) { return nowMs >= place.atMs + CHATTER_WINDOW_MS; });
    }

    std::vector<Place> _places;  // at most CHATTER_PER_MINUTE per scope
};

// Each listener's high-water mark (the inbox's sequence number of the last entry looked at). World thread only.
class Reader
{
public:
    uint64_t Mark(uint64_t listener) const
    {
        auto const found = _marks.find(listener);
        return found == _marks.end() ? 0 : found->second;
    }

    // entries: the listener's entries after its mark, oldest first; inFlight: the module's cause turns not yet
    // answered; cap: the most at once; busy(bot): the bot's conversation holds a turn; scope(where): the listener's
    // scope key; waits(key): a person's line in that scope waits for its answer; open(turn): submits the turn, false
    // when it cannot. Only an opened turn counts against the cap and the budget. Every entry is looked at once
    template <class Busy, class Scope, class Waits, class Open>
    Pass Take(uint64_t listener, std::vector<StarterRules::Entry> const& entries, uint64_t nowMs, uint32_t inFlight,
              uint32_t cap, Busy const& busy, Scope const& scope, Waits const& waits, Open const& open)
    {
        Pass pass;
        std::vector<StarterRules::Entry const*> asking;
        std::vector<StarterRules::Entry const*> chatter;
        uint64_t& mark = _marks[listener];
        for (StarterRules::Entry const& entry : entries)
        {
            if (entry.Seq <= mark)
                continue;

            mark = entry.Seq;
            if (nowMs > entry.AtMs + STALE_MS)
                ++pass.stale;
            else
                (Asking(entry.StarterKind) ? asking : chatter).push_back(&entry);
        }

        auto const speak = [&](StarterRules::Entry const& entry)
        {
            bool const again = std::any_of(pass.turns.begin(), pass.turns.end(),
                                           [&entry](Turn const& turn) { return turn.bot == entry.Bot; });
            if (again || busy(entry.Bot))
            {
                ++pass.busy;
                return false;
            }

            if (inFlight + pass.turns.size() >= cap)
            {
                ++pass.capped;
                return false;
            }

            Turn turn{entry.Bot, entry.Where, Cause(entry)};
            if (!open(turn))
                return false;

            pass.turns.push_back(std::move(turn));
            return true;
        };

        for (StarterRules::Entry const* entry : asking)
            speak(*entry);

        for (StarterRules::Entry const* entry : chatter)
        {
            std::string const key = scope(entry->Where);
            if (waits(key))
            {
                ++pass.waiting;
                continue;
            }

            std::string const cause = Cause(*entry);
            if (_said.Spoken(key, cause, nowMs))
                ++pass.grouped;
            else if (_said.Count(key, nowMs) >= CHATTER_PER_MINUTE)
                ++pass.budgeted;
            else if (speak(*entry))
                _said.Opened(key, entry->Bot, cause, nowMs);
        }

        return pass;
    }

    // The budget the answers between bots share
    Chatter& Said() { return _said; }

    // Keep the marks of the listeners online only
    void Retain(std::vector<uint64_t> const& listeners)
    {
        for (auto it = _marks.begin(); it != _marks.end();)
            if (std::find(listeners.begin(), listeners.end(), it->first) == listeners.end())
                it = _marks.erase(it);
            else
                ++it;
    }

private:
    std::unordered_map<uint64_t, uint64_t> _marks;
    Chatter _said;
};
}  // namespace OllamaStarters

#endif  // MOD_OLLAMA_CHAT_BRIDGE_STARTERS_H
