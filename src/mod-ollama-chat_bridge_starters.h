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
// GR28b (GR.22): chatter that meets a busy bot or the cap is dropped, an announcement waits its turn.
namespace OllamaStarters
{
// An entry older than this is no longer something the bot "just" did (the world thread reads every tick)
constexpr uint64_t STALE_MS = 15000;
// OllamaChat.StarterTurns' default: the most cause turns in flight at once
constexpr uint32_t DEFAULT_TURNS = 2;
// GR.22: an announcement is offered again for this long after it was made, while it is still true
constexpr uint64_t ANNOUNCE_MS = 30000;

// An announcement asks the person something or tells what the bot does next, so it has to be heard; every other
// kind is chatter, from which nothing follows
inline bool Announces(StarterRules::Kind kind)
{
    return kind == StarterRules::Kind::Wish || kind == StarterRules::Kind::Suggest ||
           kind == StarterRules::Kind::Ask || kind == StarterRules::Kind::Answer;
}

struct Turn
{
    uint32_t bot = 0;
    StarterRules::Scope where = StarterRules::Scope::Say;  // say, party, whisper (to the listener), yell
    std::string cause;
    StarterRules::Entry entry;  // what Return takes back
    bool ceiled = false;        // the ceiling already refused this entry: it is counted once
};

struct Pass
{
    std::vector<Turn> turns;
    uint32_t stale = 0;   // older than STALE_MS
    uint32_t busy = 0;    // the bot holds a turn (its conversation, a cause turn, an earlier entry of this pass)
    uint32_t capped = 0;  // past the cap on cause turns at once
    uint32_t waiting = 0;  // announcements kept for a later pass
    std::vector<StarterRules::Entry> unheard;  // announcements that ran out while still true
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
    // answered; cap: the most at once; busy(bot): the bot's conversation holds a turn; still(entry): what the
    // announcement says is still true. Every entry is read once; a waiting announcement comes before any new entry
    template <class Busy, class Still>
    Pass Take(uint64_t listener, std::vector<StarterRules::Entry> const& entries, uint64_t nowMs, uint32_t inFlight,
              uint32_t cap, Busy const& busy, Still const& still)
    {
        Pass pass;
        auto const taken = [&pass, &busy](uint32_t bot)
        {
            return busy(bot) || std::any_of(pass.turns.begin(), pass.turns.end(),
                                            [bot](Turn const& turn) { return turn.bot == bot; });
        };
        auto const full = [&pass, inFlight, cap] { return inFlight + pass.turns.size() >= cap; };
        auto const turn = [&pass](StarterRules::Entry const& entry, bool ceiled)
        { pass.turns.push_back({entry.Bot, entry.Where, Cause(entry), entry, ceiled}); };

        std::vector<Waiting> kept;
        auto const announce = [&](Waiting const& waiting)
        {
            StarterRules::Entry const& entry = waiting.entry;
            if (!still(entry))
                return;

            if (nowMs > entry.AtMs + ANNOUNCE_MS)
                pass.unheard.push_back(entry);
            else if (taken(entry.Bot) || full())
                kept.push_back(waiting);
            else
                turn(entry, waiting.ceiled);
        };

        auto const held = _waiting.find(listener);
        if (held != _waiting.end())
            for (Waiting const& waiting : held->second)
                announce(waiting);

        uint64_t& mark = _marks[listener];
        for (StarterRules::Entry const& entry : entries)
        {
            if (entry.Seq <= mark)
                continue;

            mark = entry.Seq;
            if (Announces(entry.StarterKind))
                announce({entry, false});
            else if (nowMs > entry.AtMs + STALE_MS)
                ++pass.stale;
            else if (taken(entry.Bot))
                ++pass.busy;
            else if (full())
                ++pass.capped;
            else
                turn(entry, false);
        }

        pass.waiting = static_cast<uint32_t>(kept.size());
        Keep(listener, std::move(kept));
        return pass;
    }

    // A turn of the last pass that could not be opened for now (the bot's conversation still waits for an answer,
    // the listener is out of hearing, or atCeiling: the server's lines per minute are used up): an announcement
    // waits again, chatter is gone
    void Return(uint64_t listener, Turn const& turn, bool atCeiling)
    {
        if (!Announces(turn.entry.StarterKind))
            return;

        std::vector<Waiting>& waiting = _waiting[listener];
        auto const after = std::find_if(waiting.begin(), waiting.end(), [&turn](Waiting const& other)
                                        { return other.entry.Seq > turn.entry.Seq; });
        waiting.insert(after, {turn.entry, turn.ceiled || atCeiling});
    }

    // The listener's announcements still waiting
    std::size_t Waits(uint64_t listener) const
    {
        auto const found = _waiting.find(listener);
        return found == _waiting.end() ? 0 : found->second.size();
    }

    // Keep the marks and the waiting announcements of the listeners online only
    void Retain(std::vector<uint64_t> const& listeners)
    {
        auto const gone = [&listeners](auto const& item)
        { return std::find(listeners.begin(), listeners.end(), item.first) == listeners.end(); };
        std::erase_if(_marks, gone);
        std::erase_if(_waiting, gone);
    }

private:
    struct Waiting
    {
        StarterRules::Entry entry;
        bool ceiled = false;
    };

    void Keep(uint64_t listener, std::vector<Waiting> waiting)
    {
        if (waiting.empty())
            _waiting.erase(listener);
        else
            _waiting[listener] = std::move(waiting);
    }

    std::unordered_map<uint64_t, uint64_t> _marks;
    std::unordered_map<uint64_t, std::vector<Waiting>> _waiting;
};
}  // namespace OllamaStarters

#endif  // MOD_OLLAMA_CHAT_BRIDGE_STARTERS_H
