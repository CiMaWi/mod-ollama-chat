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
// GR28b (GR.22): an announcement (wish, suggest, ask, answer) that cannot be said now waits its turn; chatter (every
// other kind) is dropped. Announcements are looked at first, so chatter never takes their place under the cap.
//
// LC28b: chatter is bounded per scope (the module's conversation scope key):
// - one cause (kind and sentence) offered to several bots is one spoken turn: not said again for STALE_MS. What is said
//   aloud is gathered for GATHER_MS; several bots are then one question to the router, which names at most one of them;
//   a lone bot speaks without it. Whom nobody names, says nothing, and the cause is not asked about or said again for
//   STALE_MS either;
// - at most CHATTER_PER_MINUTE turns open in a minute, and as many questions are asked, whatever their answers;
// - none opens while a person's line in the scope waits for its answer.
// A question out holds its place in the budget and, against other chatter, under the cap.
namespace OllamaStarters
{
// An entry older than this is no longer something the bot "just" did (the world thread reads every tick)
constexpr uint64_t STALE_MS = 15000;
// How long a cause said aloud waits for the other bots that share it (the entries of one event fall in several ticks)
constexpr uint64_t GATHER_MS = 1000;
// The most bots of one cause the router is asked about (OllamaRouter::MaxListeners)
constexpr std::size_t GATHER_BOTS = 12;
// OllamaChat.StarterTurns' default: the most cause turns in flight at once
constexpr uint32_t DEFAULT_TURNS = 2;
// The most chatter turns one scope hears in CHATTER_WINDOW_MS
constexpr uint32_t CHATTER_PER_MINUTE = 3;
constexpr uint64_t CHATTER_WINDOW_MS = 60000;
// The longest a turn waits for its line; under the window, so a turn's place outlives its wait
constexpr int64_t TURN_LIFE_MS = 30000;
static_assert(static_cast<uint64_t>(TURN_LIFE_MS) < CHATTER_WINDOW_MS);
// GR.22: an announcement is offered again for this long after it was made, while it is still true
constexpr uint64_t ANNOUNCE_MS = 30000;

// Say and yell reach whoever stands near, so bots without a common group may share a cause there; in a party the game
// itself offers one bot's
inline bool Gathers(StarterRules::Scope where)
{
    return where == StarterRules::Scope::Say || where == StarterRules::Scope::Yell;
}

// An announcement asks the person something or tells what the bot does next, so it has to be heard; every other
// kind is chatter, from which nothing follows
inline bool Announces(StarterRules::Kind kind)
{
    return kind == StarterRules::Kind::Wish || kind == StarterRules::Kind::Suggest || kind == StarterRules::Kind::Ask ||
           kind == StarterRules::Kind::Answer;
}

struct Turn
{
    uint32_t bot = 0;
    StarterRules::Scope where = StarterRules::Scope::Say;  // say, party, whisper (to the listener), yell
    std::string cause;
    StarterRules::Entry entry;
    std::string scopeKey;  // the scope it was offered in; its places in the budget are that scope's
    bool ceiled = false;   // the ceiling already refused this entry: it is counted once
};

// What came of opening a turn
enum class Opening : uint8_t
{
    Opened,
    Refused,  // for good
    Later,    // for now: the bot's conversation waits for an answer, or the listener is out of hearing
    Ceiling   // for now: the server's lines per minute are used up
};

struct Pass
{
    std::vector<Turn> turns;  // the turns that opened
    uint32_t stale = 0;       // chatter older than STALE_MS
    uint32_t busy = 0;        // chatter whose bot holds a turn (its conversation, a cause turn, a turn of this pass)
    uint32_t capped = 0;      // chatter past the cap on cause turns at once
    uint32_t grouped = 0;     // chatter whose cause is already spoken for
    uint32_t budgeted = 0;    // chatter past the scope's budget
    uint32_t behind = 0;      // chatter dropped: a person's line in the scope waits for its answer
    uint32_t held = 0;        // chatter still gathering
    uint32_t asked = 0;       // questions sent to the router
    uint32_t settled = 0;     // causes that came to one of the ends above
    uint32_t waiting = 0;     // announcements kept for a later pass
    std::vector<StarterRules::Entry> unheard;  // announcements that ran out while still true
};

// Nothing is read with the module off, without a selected bridge or with nobody online
inline bool ShouldRead(bool moduleEnabled, bool bridgeSelected, bool online)
{
    return moduleEnabled && bridgeSelected && online;
}

// The starter's sentence (BridgeTexts::Starters), and its detail word after the kind's lead; a detail with a sentence
// of its own (groups-3 GC13) is told by that alone
inline std::string Cause(StarterRules::Entry const& entry)
{
    std::size_t const index = static_cast<std::size_t>(entry.StarterKind);
    if (index >= StarterRules::KIND_COUNT)
        return {};

    if (entry.StarterKind == StarterRules::Kind::Suggest || entry.StarterKind == StarterRules::Kind::Answer)
        if (BridgeTexts::Starters::DetailSentence const* own = BridgeTexts::Starters::SentenceOf(entry.Detail))
            return own->Sentence;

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
    // answered; cap: the most at once; busy(bot): the bot's conversation holds a turn; still(entry): what the
    // announcement says is still true; scope(where): the listener's scope key; waits(key): a person's line in that
    // scope waits for its answer; open(turn): submits the turn; ask(id, turns): drops the bots that could not speak and
    // asks the router about two or more, whose answer comes to Answer under that id, never before ask returned; false:
    // not asked, those left are opened. Only an opened turn and a question count against the cap and the budget. Every
    // entry is read once; a waiting announcement comes before any new entry
    template <class Busy, class Still, class Scope, class Waits, class Open, class Ask>
    Pass Take(uint64_t listener, std::vector<StarterRules::Entry> const& entries, uint64_t nowMs, uint32_t inFlight,
              uint32_t cap, Busy const& busy, Still const& still, Scope const& scope, Waits const& waits,
              Open const& open, Ask const& ask)
    {
        Pass pass;
        auto const taken = [&pass, &busy](uint32_t bot)
        {
            return busy(bot) || std::any_of(pass.turns.begin(), pass.turns.end(),
                                            [bot](Turn const& turn) { return turn.bot == bot; });
        };
        auto const full = [&pass, inFlight, cap] { return inFlight + pass.turns.size() >= cap; };
        auto const make = [&scope](StarterRules::Entry const& entry, bool ceiled)
        { return Turn{entry.Bot, entry.Where, Cause(entry), entry, scope(entry.Where), ceiled}; };
        auto const speak = [&pass, &open](Turn turn)
        {
            Opening const opening = open(turn);
            if (opening == Opening::Opened)
                pass.turns.push_back(std::move(turn));
            return opening;
        };

        std::vector<Waiting> kept;
        auto const announce = [&](Waiting waiting)
        {
            StarterRules::Entry const& entry = waiting.entry;
            if (!still(entry))
                return;

            if (nowMs > entry.AtMs + ANNOUNCE_MS)
            {
                pass.unheard.push_back(entry);
                return;
            }

            if (!taken(entry.Bot) && !full())
            {
                Opening const opening = speak(make(entry, waiting.ceiled));
                if (opening == Opening::Opened || opening == Opening::Refused)
                    return;

                waiting.ceiled = waiting.ceiled || opening == Opening::Ceiling;
            }
            kept.push_back(std::move(waiting));
        };

        auto const held = _waiting.find(listener);
        if (held != _waiting.end())
            for (Waiting const& waiting : held->second)
                announce(waiting);

        std::vector<Group>& groups = _groups[listener];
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
            else
                Gather(groups, make(entry, false), nowMs, pass);
        }

        auto const settle = [&](Group& group)
        {
            std::vector<Turn>& turns = group.turns;
            std::string const key = turns.front().scopeKey;
            std::string const cause = turns.front().cause;
            pass.stale += static_cast<uint32_t>(
                std::erase_if(turns, [nowMs](Turn const& turn) { return nowMs > turn.entry.AtMs + STALE_MS; }));
            uint32_t const count = static_cast<uint32_t>(turns.size());
            if (waits(key))
                pass.behind += count;
            else if (Claimed(key, cause, nowMs))
                pass.grouped += count;
            else if (_said.Count(key, nowMs) + Asked(key) >= CHATTER_PER_MINUTE)
                pass.budgeted += count;
            else
            {
                pass.busy +=
                    static_cast<uint32_t>(std::erase_if(turns, [&taken](Turn const& turn) { return taken(turn.bot); }));
                if (inFlight + pass.turns.size() + _asks.size() >= cap)
                {
                    pass.capped += static_cast<uint32_t>(turns.size());
                    return;
                }
                if (turns.size() > 1 && Questions(key, nowMs) >= CHATTER_PER_MINUTE)
                {
                    pass.budgeted += static_cast<uint32_t>(turns.size());
                    return;
                }
                if (turns.size() > 1 && ask(++_lastAsk, turns))
                {
                    std::erase_if(_put, [nowMs](Put const& put) { return nowMs >= put.atMs + CHATTER_WINDOW_MS; });
                    _put.push_back({key, cause, nowMs});
                    ++pass.asked;
                    pass.grouped += static_cast<uint32_t>(turns.size()) - 1;
                    _asks.push_back({_lastAsk, std::move(turns)});
                    return;
                }
                for (std::size_t at = 0; at < turns.size(); ++at)
                    if (speak(turns[at]) == Opening::Opened)
                    {
                        _said.Opened(key, turns[at].bot, cause, nowMs);
                        pass.grouped += static_cast<uint32_t>(turns.size() - at) - 1;
                        return;
                    }
            }
        };
        std::erase_if(groups,
                      [&](Group& group)
                      {
                          if (nowMs < group.dueMs)
                          {
                              pass.held += static_cast<uint32_t>(group.turns.size());
                              return false;
                          }
                          settle(group);
                          ++pass.settled;
                          return true;
                      });
        if (groups.empty())
            _groups.erase(listener);

        pass.waiting = static_cast<uint32_t>(kept.size());
        Keep(listener, std::move(kept));
        return pass;
    }

    // The router's answer to a question: the bot it named, 0 for none or a failure. Seconds went by, so the scope, the
    // budget, the cap and the bot are asked again. The word says what came of it
    template <class Busy, class Waits, class Open>
    std::string_view Answer(uint64_t id, uint32_t bot, uint64_t nowMs, uint32_t inFlight, uint32_t cap,
                            Busy const& busy, Waits const& waits, Open const& open)
    {
        auto const asked = std::find_if(_asks.begin(), _asks.end(), [id](Question const& ask) { return ask.id == id; });
        if (asked == _asks.end())
            return "forgotten";

        std::vector<Turn> const turns = std::move(asked->turns);
        _asks.erase(asked);
        auto const named =
            std::find_if(turns.begin(), turns.end(), [bot](Turn const& turn) { return turn.bot == bot; });
        if (named == turns.end())
            return "nobody";
        if (nowMs > named->entry.AtMs + STALE_MS)
            return "stale";
        if (waits(named->scopeKey))
            return "behind";
        if (_said.Count(named->scopeKey, nowMs) >= CHATTER_PER_MINUTE)
            return "budgeted";
        if (busy(bot))
            return "busy";
        if (inFlight >= cap)
            return "capped";
        if (open(*named) != Opening::Opened)
            return "refused";

        _said.Opened(named->scopeKey, bot, named->cause, nowMs);
        return "opened";
    }

    // The questions out are dropped with the bridge and never answered; their causes may be asked about again
    void ForgetQuestions()
    {
        _asks.clear();
        _put.clear();
    }

    // The budget the answers between bots share
    Chatter& Said() { return _said; }

    // The listener's announcements still waiting
    std::size_t Waits(uint64_t listener) const
    {
        auto const found = _waiting.find(listener);
        return found == _waiting.end() ? 0 : found->second.size();
    }

    // Whether a cause of the listener is still gathering
    bool Gathering(uint64_t listener) const { return _groups.count(listener) != 0; }

    // Keep the marks, the waiting announcements and the gathering chatter of the listeners online only
    void Retain(std::vector<uint64_t> const& listeners)
    {
        auto const gone = [&listeners](auto const& item)
        { return std::find(listeners.begin(), listeners.end(), item.first) == listeners.end(); };
        std::erase_if(_marks, gone);
        std::erase_if(_waiting, gone);
        std::erase_if(_groups, gone);
    }

private:
    struct Waiting
    {
        StarterRules::Entry entry;
        bool ceiled = false;
    };

    // One cause in one scope: the bots that may speak it
    struct Group
    {
        uint64_t dueMs = 0;  // 0: at once
        std::vector<Turn> turns;
    };

    struct Question
    {
        uint64_t id = 0;
        std::vector<Turn> turns;
    };

    // A question of the last minute, answered or not
    struct Put
    {
        std::string scope;
        std::string cause;
        uint64_t atMs;
    };

    // Whether the cause has its speaker, or the router is choosing one or just did, also when it chose nobody
    bool Claimed(std::string const& key, std::string const& cause, uint64_t nowMs) const
    {
        return _said.Spoken(key, cause, nowMs) ||
               std::any_of(_put.begin(), _put.end(), [&](Put const& put)
                           { return put.scope == key && put.cause == cause && nowMs < put.atMs + STALE_MS; }) ||
               std::any_of(_asks.begin(), _asks.end(), [&](Question const& ask)
                           { return ask.turns.front().scopeKey == key && ask.turns.front().cause == cause; });
    }

    uint32_t Questions(std::string const& key, uint64_t nowMs) const
    {
        return static_cast<uint32_t>(
            std::count_if(_put.begin(), _put.end(),
                          [&](Put const& put) { return put.scope == key && nowMs < put.atMs + CHATTER_WINDOW_MS; }));
    }

    // The questions out in the scope
    uint32_t Asked(std::string const& key) const
    {
        return static_cast<uint32_t>(std::count_if(
            _asks.begin(), _asks.end(), [&key](Question const& ask) { return ask.turns.front().scopeKey == key; }));
    }

    void Gather(std::vector<Group>& groups, Turn turn, uint64_t nowMs, Pass& pass) const
    {
        if (!Gathers(turn.where))
        {
            groups.push_back({0, {std::move(turn)}});
            return;
        }
        // Not only when it is due: a question may have ended by then, and its cause must not come back
        if (Claimed(turn.scopeKey, turn.cause, nowMs))
        {
            ++pass.grouped;
            return;
        }
        uint64_t const dueMs = turn.entry.AtMs + GATHER_MS;
        for (Group& group : groups)
        {
            Turn const& first = group.turns.front();
            if (!group.dueMs || first.scopeKey != turn.scopeKey || first.cause != turn.cause)
                continue;

            group.dueMs = std::min(group.dueMs, dueMs);
            if (group.turns.size() >= GATHER_BOTS ||
                std::any_of(group.turns.begin(), group.turns.end(),
                            [&turn](Turn const& other) { return other.bot == turn.bot; }))
                ++pass.grouped;
            else
                group.turns.push_back(std::move(turn));
            return;
        }
        groups.push_back({dueMs, {std::move(turn)}});
    }

    void Keep(uint64_t listener, std::vector<Waiting> waiting)
    {
        if (waiting.empty())
            _waiting.erase(listener);
        else
            _waiting[listener] = std::move(waiting);
    }

    std::unordered_map<uint64_t, uint64_t> _marks;
    std::unordered_map<uint64_t, std::vector<Waiting>> _waiting;
    std::unordered_map<uint64_t, std::vector<Group>> _groups;
    std::vector<Question> _asks;
    std::vector<Put> _put;  // at most CHATTER_PER_MINUTE per scope
    uint64_t _lastAsk = 0;
    Chatter _said;
};
}  // namespace OllamaStarters

#endif  // MOD_OLLAMA_CHAT_BRIDGE_STARTERS_H
