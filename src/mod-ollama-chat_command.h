#ifndef MOD_OLLAMA_CHAT_COMMAND_H
#define MOD_OLLAMA_CHAT_COMMAND_H

#include "ScriptMgr.h"
#include "Chat.h"

namespace PlayerbotBridge
{
class PostMapJoin;
}

class OllamaChatConfigCommand : public CommandScript
{
public:
    OllamaChatConfigCommand();
    Acore::ChatCommands::ChatCommandTable GetCommands() const override;

    static bool HandleOllamaReloadCommand(ChatHandler* handler);
    static bool HandleOllamaLabLogoutCommand(ChatHandler* handler, Optional<std::string> botName);
    static bool HandleOllamaLabActCommand(ChatHandler* handler, std::string botName, std::string partnerName,
                                          std::string act, Optional<std::string> choice);

    // Diagnostics. Half of what was wrong with this module was invisible
    // because there was no way to ask it what it thought it was doing.
    static bool HandleOllamaStatusCommand(ChatHandler* handler);
};

// The orders `.ollama lab act` left, run in the world tick's post-map-join phase.
void OllamaChat_RunLabOrders(PlayerbotBridge::PostMapJoin const& join);

#endif // MOD_OLLAMA_CHAT_COMMAND_H
