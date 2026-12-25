#ifndef MOD_OLLAMA_CHAT_ROUTER_H
#define MOD_OLLAMA_CHAT_ROUTER_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

// LC25b: who reacts to a line (LC.1). Plain owned values and rules only; the request goes out through
// OllamaDispatch_Route and the wire is OllamaBridge::BuildRoute and ParseRoute.
namespace OllamaRouter
{
// How long a line waits for the router before the name check answers in its place.
constexpr int64_t BudgetMs = 6000;
constexpr std::size_t MaxListeners = 12;  // The wire's bound (bridge/claude/route.mjs MAX_LISTENERS).

constexpr std::string_view Addressed = "addressed";
constexpr std::string_view Reasons[] = {Addressed, "asked_group", "open_invitation", "overheard"};

inline bool IsReason(std::string_view word)
{
    return std::find(std::begin(Reasons), std::end(Reasons), word) != std::end(Reasons);
}

enum class Where : uint8_t
{
    Whisper,  // Never routed.
    Party,
    Nearby,
    Channel
};

enum class EventKind : uint8_t
{
    Line,
    Starter,
    BotLine
};

struct Listener
{
    uint64_t guid = 0;
    std::string name;
    std::string people;
    std::string calling;
    std::vector<std::string> traits;
    bool isBusy = false;
    bool isNear = false;
    float distance = 0.0f;
    int64_t lastSpokenMs = 0;  // When the speaker last spoke with it, 0 = never.
    bool isAlive = true;
};

struct Ask
{
    Where where = Where::Party;
    EventKind kind = EventKind::Line;
    uint64_t controllerGuid = 0;  // The player whose scope it is: the router keeps one session per player.
    uint64_t speakerGuid = 0;
    std::string speakerName;
    std::string text;
    std::vector<Listener> listeners;
};

struct Pick
{
    uint64_t guid = 0;
    std::string reason;

    bool operator==(Pick const& other) const = default;
};

// Those last spoken with first, the latest at the front, then the nearest.
inline auto Closeness(Listener const& listener)
{
    return std::make_tuple(-listener.lastSpokenMs, listener.distance, listener.guid);
}

// At most MaxListeners, the closest.
inline void Bound(std::vector<Listener>& listeners)
{
    std::sort(listeners.begin(), listeners.end(),
              [](Listener const& left, Listener const& right) { return Closeness(left) < Closeness(right); });
    if (listeners.size() > MaxListeners)
        listeners.resize(MaxListeners);
}

// Whether the UTF-8 character that holds this byte continues a word. Beyond ASCII all do but the blocks of
// punctuation a chat line has (lead bytes C2 and E2: quotes, dashes, the ellipsis).
inline bool InWord(std::string_view text, std::size_t at)
{
    while (at && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80)
        --at;
    unsigned char const c = text[at];
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= 0x80 && c != 0xC2 && c != 0xE2);
}

// Where the line holds the name as a whole word, in any (ASCII) case; npos when it does not.
inline std::size_t NameAt(std::string_view line, std::string_view name)
{
    if (name.empty())
        return std::string_view::npos;
    auto const lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
    auto const same = [&](char left, char right) { return lower(left) == lower(right); };
    for (auto from = line.begin();; ++from)
    {
        from = std::search(from, line.end(), name.begin(), name.end(), same);
        if (from == line.end())
            return std::string_view::npos;
        std::size_t const at = from - line.begin();
        std::size_t const end = at + name.size();
        if ((!at || !InWord(line, at - 1)) && (end == line.size() || !InWord(line, end)))
            return at;
    }
}

// An online bot member of the guild a line was said in.
struct Member
{
    uint64_t guid = 0;
    std::string name;
    uint32_t score = 0;  // How well it knows the speaker.
    uint32_t draw = 0;
    bool mayListen = false;
};

// The members a guild line is offered to, at most MaxListeners of those who may hear it: whom the line names, in the
// order of the names, then those who know the speaker best, then by the draw.
inline std::vector<uint64_t> PickMembers(std::string_view line, std::vector<Member> members)
{
    std::erase_if(members, [](Member const& member) { return !member.mayListen; });
    auto const order = [line](Member const& member)
    { return std::make_tuple(NameAt(line, member.name), ~member.score, member.draw, member.guid); };
    std::sort(members.begin(), members.end(),
              [&order](Member const& left, Member const& right) { return order(left) < order(right); });
    std::vector<uint64_t> picked;
    for (std::size_t i = 0; i < members.size() && i < MaxListeners; ++i)
        picked.push_back(members[i].guid);
    return picked;
}

// The order in which a crowd is read, so that the first MaxListeners who can answer are the right ones: whom the line
// names, in the order of the names, then the closest.
inline void Rank(std::string_view line, std::vector<Listener>& listeners)
{
    std::vector<std::pair<std::size_t, Listener>> ranked;
    ranked.reserve(listeners.size());
    for (Listener& listener : listeners)
    {
        std::size_t const at = NameAt(line, listener.name);
        ranked.emplace_back(at, std::move(listener));
    }
    std::sort(ranked.begin(), ranked.end(),
              [](auto const& left, auto const& right)
              {
                  return std::make_pair(left.first, Closeness(left.second)) <
                         std::make_pair(right.first, Closeness(right.second));
              });
    for (std::size_t i = 0; i < ranked.size(); ++i)
        listeners[i] = std::move(ranked[i].second);
}

// The order in which a side is asked for the one bot that answers a line in battleground chat: whom the line names, in
// the order of the names, then the nearest that lives and is free, then the nearest.
inline void RankSide(std::string_view line, std::vector<Listener>& listeners)
{
    auto const place = [line](Listener const& listener)
    {
        return std::make_tuple(NameAt(line, listener.name), !listener.isAlive || listener.isBusy, listener.distance,
                               listener.guid);
    };
    std::sort(listeners.begin(), listeners.end(),
              [&place](Listener const& left, Listener const& right) { return place(left) < place(right); });
}

// The listener the line names, the one named first when it names several; 0 for none.
inline uint64_t NameCheck(std::string_view line, std::vector<Listener> const& listeners)
{
    uint64_t named = 0;
    std::size_t first = std::string_view::npos;
    for (Listener const& listener : listeners)
        if (std::size_t const at = NameAt(line, listener.name); at < first)
        {
            first = at;
            named = listener.guid;
        }
    return named;
}

// Who gets a person's line without asking, or that the router is asked; neither: nobody reacts.
struct Choice
{
    uint64_t direct = 0;
    bool route = false;

    bool operator==(Choice const& other) const = default;
};

inline Choice Choose(Where where, std::string_view line, std::vector<Listener> const& listeners)
{
    if (listeners.empty())
        return {};
    if (where == Where::Whisper)
        return {listeners.front().guid, false};
    if (uint64_t const named = NameCheck(line, listeners))
        return {named, false};
    if (listeners.size() == 1)
        return {listeners.front().guid, false};
    return {0, true};
}

// The router's names as the listeners they are; none when a name is no listener's, a name comes twice or a reason is
// not the wire's.
inline std::optional<std::vector<Pick>> Apply(std::vector<std::pair<std::string, std::string>> const& react,
                                              std::vector<Listener> const& listeners)
{
    std::vector<Pick> picks;
    for (auto const& [name, reason] : react)
    {
        auto const it = std::find_if(listeners.begin(), listeners.end(),
                                     [&](Listener const& listener) { return listener.name == name; });
        if (it == listeners.end() || !IsReason(reason) ||
            std::any_of(picks.begin(), picks.end(), [&](Pick const& pick) { return pick.guid == it->guid; }))
            return std::nullopt;
        picks.push_back({it->guid, reason});
    }
    return picks;
}

// The conversation scopes (governor keys) with a person's line whose router answer is still out. World thread.
class Waiting
{
public:
    uint64_t Add(std::string scopeKey)
    {
        _lines.emplace_back(++_last, std::move(scopeKey));
        return _last;
    }
    void Done(uint64_t id)
    {
        std::erase_if(_lines, [id](auto const& line) { return line.first == id; });
    }
    bool Has(std::string_view scopeKey) const
    {
        return std::any_of(_lines.begin(), _lines.end(),
                           [scopeKey](auto const& line) { return line.second == scopeKey; });
    }
    void Clear() { _lines.clear(); }

private:
    uint64_t _last = 0;
    std::vector<std::pair<uint64_t, std::string>> _lines;
};
}  // namespace OllamaRouter

#endif  // MOD_OLLAMA_CHAT_ROUTER_H
