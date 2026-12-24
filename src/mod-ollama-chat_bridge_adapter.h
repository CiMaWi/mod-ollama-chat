#ifndef MOD_OLLAMA_CHAT_BRIDGE_ADAPTER_H
#define MOD_OLLAMA_CHAT_BRIDGE_ADAPTER_H

#include <string>
#include <vector>

#include "ChatCommandLine.h"
#include "mod-ollama-chat_bridge.h"
#include "mod-ollama-chat_bridge_chains.h"
#include "mod-ollama-chat_handler.h"

class Player;
namespace OllamaBridge
{
struct Watch;
}

// A connected human in the world: only a human's line, a starter or a bot's line a human hears opens a bridge request.
bool BridgeHuman(Player* player);

// ChatChannels.dbc: the built-in channels a player reads (LC27).
constexpr uint32_t GENERAL_CHANNEL = 1;
constexpr uint32_t TRADE_CHANNEL = 2;
constexpr uint32_t LOCAL_DEFENSE_CHANNEL = 22;

// The chat a bot may answer a person in. channelId: the built-in channel's, 0 for a custom one and for no channel.
inline bool BridgeTakes(ChatChannelSourceLocal source, uint32_t channelId)
{
    switch (source)
    {
        case SRC_WHISPER_LOCAL:
        case SRC_PARTY_LOCAL:
        case SRC_SAY_LOCAL:
        case SRC_YELL_LOCAL:
        case SRC_GUILD_LOCAL:
        case SRC_BATTLEGROUND_LOCAL:
            return true;
        case SRC_GENERAL_LOCAL:
            return channelId == GENERAL_CHANNEL || channelId == TRADE_CHANNEL || channelId == LOCAL_DEFENSE_CHANNEL;
        default:
            return false;
    }
}

// A line with the command indicator is for playerbots' own chat hooks (the same rule, ChatCommandLine.h). Say and yell
// have no such hook, so there it stays chat.
inline bool BridgeCommandLine(ChatChannelSourceLocal source, std::string const& text)
{
    std::string command;
    return source != SRC_SAY_LOCAL && source != SRC_YELL_LOCAL && PlayerbotBridge::ExtractChatCommand(text, command);
}

// World thread, LC25b: a human's line that these bots could hear. It goes straight to the one it is meant for (a
// whisper, a named bot, the only listener); otherwise the router is asked, and its names are submitted when it
// answers. language (Language): who does not understand a say, yell or channel line is no listener. A guild or channel
// line (place) reaches those of the bots who are in that guild or channel, and the bots the speaker talked with lately.
// A battleground line goes to one bot of the side (OllamaRouter::RankSide), so the router is never asked.
void BridgeHeard(Player* speaker, ChatChannelSourceLocal source, uint32_t language, std::string const& text,
                 std::vector<Player*> const& bots, OllamaBridge::ChannelPlace const& place = {});

// World thread: a human's line to a bot (or a fired watch's wake) opens a bridge generation on the conversation's
// binding; routeReason is the router's (LC25b), empty when it was not asked; place is a channel line's channel; false
// when the bridge does not take it.
// The rest of the adapter is declared in mod-ollama-chat_dispatch.h.
bool BridgeSubmit(Player* bot, Player* speaker, ChatChannelSourceLocal source, std::string const& text, bool addressed,
                  std::string const& scopeKey, OllamaBridge::Watch const* wake = nullptr,
                  std::string const& routeReason = {}, OllamaBridge::ChannelPlace const& place = {});

// World thread, LC29c: another bot's line to a bot, which the hearer (a human) hears in say, yell or their party: a
// turn of speech only, unaddressed, with the speaking bot as the partner. chain: the lines up to that one, whose scope
// key is the turn's. How often is the caller's to ask first (OllamaChains::Talk, bridge_chains.h).
bool BridgeBotLine(Player* bot, Player* speaker, Player* hearer, ChatChannelSourceLocal source, std::string const& text,
                   OllamaChains::Chain const& chain);

#endif  // MOD_OLLAMA_CHAT_BRIDGE_ADAPTER_H
