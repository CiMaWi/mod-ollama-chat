#ifndef MOD_OLLAMA_CHAT_BRIDGE_ADAPTER_H
#define MOD_OLLAMA_CHAT_BRIDGE_ADAPTER_H

#include <string>
#include <vector>

#include "mod-ollama-chat_handler.h"

class Player;
namespace OllamaBridge
{
struct Watch;
}

// A connected human in the world: only a human's line, a starter or a bot's line a human hears opens a bridge request.
bool BridgeHuman(Player* player);

// World thread, LC25b: a human's line that these bots could hear. It goes straight to the one it is meant for (a
// whisper, a named bot, the only listener); otherwise the router is asked, and its names are submitted when it
// answers. language (Language): who does not understand a say or yell is no listener.
void BridgeHeard(Player* speaker, ChatChannelSourceLocal source, uint32_t language, std::string const& text,
                 std::vector<Player*> const& bots);

// World thread: a human's line to a bot (or a fired watch's wake) opens a bridge generation on the conversation's
// binding; routeReason is the router's (LC25b), empty when it was not asked; false when the bridge does not take it.
// The rest of the adapter is declared in mod-ollama-chat_dispatch.h.
bool BridgeSubmit(Player* bot, Player* speaker, ChatChannelSourceLocal source, std::string const& text, bool addressed,
                  std::string const& scopeKey, OllamaBridge::Watch const* wake = nullptr,
                  std::string const& routeReason = {});

// World thread, LC29c: another bot's line to a bot, which the hearer (a human) hears in say, yell or their party: a
// turn of speech only, unaddressed, with the speaking bot as the partner. How often is the caller's to ask first
// (OllamaChains::Talk, bridge_chains.h).
bool BridgeBotLine(Player* bot, Player* speaker, Player* hearer, ChatChannelSourceLocal source, std::string const& text,
                   std::string const& scopeKey);

#endif  // MOD_OLLAMA_CHAT_BRIDGE_ADAPTER_H
