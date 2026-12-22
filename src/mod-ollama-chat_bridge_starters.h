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
// and submits the turns this file picks; the workers see only the request's strings and ids. The starters' own
// cooldowns pace the rate; here one bot gets at most one turn at a time and the module at most `cap` at once.
namespace OllamaStarters
{
// An entry older than this is no longer something the bot "just" did (the world thread reads every tick)
constexpr uint64_t STALE_MS = 15000;
// OllamaChat.StarterTurns' default: the most cause turns in flight at once
constexpr uint32_t DEFAULT_TURNS = 2;

struct Turn
{
    uint32_t bot = 0;
    StarterRules::Scope where = StarterRules::Scope::Say;  // say, party, whisper (to the listener), yell
    std::string cause;
};

struct Pass
{
    std::vector<Turn> turns;
    uint32_t stale = 0;   // older than STALE_MS
    uint32_t busy = 0;    // the bot holds a turn (its conversation, a cause turn, an earlier entry of this pass)
    uint32_t capped = 0;  // past the cap on cause turns at once
};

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
    // answered; cap: the most at once; busy(bot): the bot's conversation holds a turn. Every entry is looked at once
    template <class Busy>
    Pass Take(uint64_t listener, std::vector<StarterRules::Entry> const& entries, uint64_t nowMs, uint32_t inFlight,
              uint32_t cap, Busy const& busy)
    {
        Pass pass;
        uint64_t& mark = _marks[listener];
        for (StarterRules::Entry const& entry : entries)
        {
            if (entry.Seq <= mark)
                continue;

            mark = entry.Seq;
            if (nowMs > entry.AtMs + STALE_MS)
            {
                ++pass.stale;
                continue;
            }

            bool const again = std::any_of(pass.turns.begin(), pass.turns.end(),
                                           [&entry](Turn const& turn) { return turn.bot == entry.Bot; });
            if (again || busy(entry.Bot))
            {
                ++pass.busy;
                continue;
            }

            if (inFlight + pass.turns.size() >= cap)
            {
                ++pass.capped;
                continue;
            }

            pass.turns.push_back({entry.Bot, entry.Where, Cause(entry)});
        }

        return pass;
    }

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
};
}  // namespace OllamaStarters

#endif  // MOD_OLLAMA_CHAT_BRIDGE_STARTERS_H
