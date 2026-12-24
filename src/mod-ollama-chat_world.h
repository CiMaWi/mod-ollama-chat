#ifndef MOD_OLLAMA_CHAT_WORLD_H
#define MOD_OLLAMA_CHAT_WORLD_H

#include <cstdint>
#include <unordered_set>
#include <vector>

class Channel;
class Player;

// --------------------------------------------------------------------------
// One pass over the online player list, reused for the whole of a message or
// a chatter tick.
//
// The module repeatedly asked the same questions -- "is a real player near
// this bot", "does this bot's guild have a real player online" -- and each walked
// ObjectAccessor::GetPlayers() from scratch. Asked once per candidate bot,
// inside a loop that was itself over every online player, that is quadratic in
// online characters on every single chat message.
//
// Build one of these once, then answer them in O(real players), which on
// a bot-heavy realm is a very small number.
//
// WORLD THREAD ONLY, and do not hold one across ticks: the Player pointers are
// only guaranteed valid for the tick that built it.
// --------------------------------------------------------------------------
// Whether a person plays this character: mod-playerbots' one answer (IsPersonPlayer, PlayerbotAI.h). A client's player,
// a selfbot included, or the headless test player; never a bot, also not one that is still logging in and has no AI
// yet. False for nullptr.
bool OllamaIsRealPlayer(Player* player);

// True when this player's party or raid contains at least one human. A group
// of nothing but bots is not an audience.
//
// Free rather than a snapshot method: it walks the group, not the online
// player list, so it needs no snapshot state and callers without one can use
// it.
bool OllamaGroupHasRealPlayer(Player* who);

// World thread: the bot's line in battleground chat, to the persons of its side. False when it is in no battleground's
// group or no person is there.
bool OllamaSayToSide(Player* bot, std::string const& text);

struct OllamaWorldSnapshot
{
    std::vector<Player*>        realPlayers;            // non-bot, in world
    std::unordered_set<uint32_t> guildsWithRealPlayer;

    void Build();

    bool Empty() const { return realPlayers.empty(); }

    bool GuildHasRealPlayer(uint32_t guildId) const
    {
        return guildId != 0 && guildsWithRealPlayer.count(guildId) != 0;
    }

    // The actual audience tests. Nothing may be sent to the LLM for a
    // destination unless one of these says a human would see it -- an answer
    // nobody reads still costs a full generation.
    bool RealPlayerInChannel(Channel* channel) const;
};

#endif // MOD_OLLAMA_CHAT_WORLD_H
