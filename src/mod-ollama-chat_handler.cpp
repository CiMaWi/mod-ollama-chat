#include "mod-ollama-chat_handler.h"

#include <list>
#include <string>
#include <vector>

#include "CellImpl.h"
#include "Channel.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotMgr.h"
#include "SharedDefines.h"
#include "mod-ollama-chat_bridge_adapter.h"
#include "mod-ollama-chat_config.h"
#include "mod-ollama-chat_dispatch.h"
#include "mod-ollama-chat_roleplay.h"

const char* ChatChannelSourceLocalStr[] = {
    "Undefined",     // 0
    "Say",           // 1
    "Party",         // 2
    "Raid",          // 3
    "Guild",         // 4
    "Officer",       // 5
    "Yell",          // 6
    "Whisper",       // 7
    "Battleground",  // 8
    "Unknown9",      // 9
    "Unknown10",     // 10
    "Unknown11",     // 11
    "Unknown12",     // 12
    "Unknown13",     // 13
    "Unknown14",     // 14
    "Unknown15",     // 15
    "Unknown16",     // 16
    "General"        // 17
};

ChatChannelSourceLocal GetChannelSourceLocal(uint32_t type)
{
    switch (type)
    {
        case CHAT_MSG_SAY:
            return SRC_SAY_LOCAL;
        case CHAT_MSG_PARTY:
        case CHAT_MSG_PARTY_LEADER:
            return SRC_PARTY_LOCAL;
        case CHAT_MSG_RAID:
        case CHAT_MSG_RAID_LEADER:
        case CHAT_MSG_RAID_WARNING:
            return SRC_RAID_LOCAL;
        case CHAT_MSG_GUILD:
            return SRC_GUILD_LOCAL;
        case CHAT_MSG_OFFICER:
            return SRC_OFFICER_LOCAL;
        case CHAT_MSG_YELL:
            return SRC_YELL_LOCAL;
        case CHAT_MSG_WHISPER:
        case CHAT_MSG_WHISPER_FOREIGN:
        case CHAT_MSG_WHISPER_INFORM:
            return SRC_WHISPER_LOCAL;
        case CHAT_MSG_BATTLEGROUND:
        case CHAT_MSG_BATTLEGROUND_LEADER:
            return SRC_BATTLEGROUND_LOCAL;
        case CHAT_MSG_CHANNEL:
            return SRC_GENERAL_LOCAL;
        default:
            return SRC_UNDEFINED_LOCAL;
    }
}

bool PlayerBotChatHandler::OnPlayerCanUseChat(Player* player, uint32_t type, uint32_t lang, std::string& msg)
{
    if (!g_Enable)
        return true;

    ChatChannelSourceLocal sourceLocal = GetChannelSourceLocal(type);
    ProcessChat(player, type, lang, msg, sourceLocal, nullptr, nullptr);
    return true;
}

bool PlayerBotChatHandler::OnPlayerCanUseChat(Player* player, uint32_t type, uint32_t lang, std::string& msg, Group* /*group*/)
{
    if (!g_Enable)
        return true;

    ChatChannelSourceLocal sourceLocal = GetChannelSourceLocal(type);
    ProcessChat(player, type, lang, msg, sourceLocal, nullptr, nullptr);
    return true;
}

bool PlayerBotChatHandler::OnPlayerCanUseChat(Player* player, uint32_t type, uint32_t lang, std::string& msg, Guild* /*guild*/)
{
    if (!g_Enable)
        return true;

    ChatChannelSourceLocal sourceLocal = GetChannelSourceLocal(type);
    ProcessChat(player, type, lang, msg, sourceLocal, nullptr, nullptr);
    return true;
}

bool PlayerBotChatHandler::OnPlayerCanUseChat(Player* player, uint32_t type, uint32_t lang, std::string& msg, Channel* channel)
{
    if (!g_Enable)
        return true;

    ChatChannelSourceLocal sourceLocal = GetChannelSourceLocal(type);
    ProcessChat(player, type, lang, msg, sourceLocal, channel, nullptr);
    return true;
}

bool PlayerBotChatHandler::OnPlayerCanUseChat(Player* player, uint32_t type, uint32_t lang, std::string& msg, Player* receiver)
{
    // Only process if our module is enabled
    if (!g_Enable)
        return true;

    if (type == CHAT_MSG_WHISPER)
    {
        // Check if this is a valid whisper to a bot
        if (!receiver || !player || player == receiver)
            return true;

        // Check if sender is a bot - if so, don't trigger Ollama responses for bot-to-bot whispers
        PlayerbotAI* senderAI = PlayerbotsMgr::instance().GetPlayerbotAI(player);
        if (senderAI && senderAI->IsBotAI())
        {
            return true;
        }

        PlayerbotAI* receiverAI = PlayerbotsMgr::instance().GetPlayerbotAI(receiver);
        if (!receiverAI || !receiverAI->IsBotAI())
            return true;
    }

    if (g_DebugEnabled)
    {
        LOG_INFO("module.ollamachat", "[Ollama Chat] OnPlayerCanUseChat called: player={}, type={}, receiver={}",
            player->GetName(), type, receiver ? receiver->GetName() : "null");
    }

    // Process the chat immediately in OnPlayerCanUseChat to prevent double processing
    ChatChannelSourceLocal sourceLocal = GetChannelSourceLocal(type);
    ProcessChat(player, type, lang, msg, sourceLocal, nullptr, receiver);

    // Return false to prevent the message from being processed again in OnPlayerChat
    return true;
}

static bool IsBot(Player* player)
{
    PlayerbotAI* ai = player && player->IsInWorld() ? PlayerbotsMgr::instance().GetPlayerbotAI(player) : nullptr;
    return ai && ai->IsBotAI();
}

std::vector<Player*> BotsWhoHear(Player* speaker, ChatChannelSourceLocal source)
{
    std::vector<Player*> bots;
    if (source == SRC_PARTY_LOCAL || source == SRC_BATTLEGROUND_LOCAL)
    {
        Group* group = speaker->GetGroup();
        if (!group || (source == SRC_PARTY_LOCAL ? group->isRaidGroup() : !group->isBGGroup()))
            return bots;

        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            if (ref->GetSource() != speaker && IsBot(ref->GetSource()))
                bots.push_back(ref->GetSource());
        return bots;
    }

    float const distance = source == SRC_SAY_LOCAL ? g_SayDistance : g_YellDistance;
    std::list<Player*> around;
    Acore::AnyPlayerInObjectRangeCheck check(speaker, distance, false);
    Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(speaker, around, check);
    Cell::VisitObjects(speaker, searcher, distance);
    // The other faction hears gibberish on its client.
    for (Player* bot : around)
        if (bot != speaker && IsBot(bot) && !Roleplay_IsLanguageBarrier(speaker, bot))
            bots.push_back(bot);
    return bots;
}

void PlayerBotChatHandler::ProcessChat(Player* player, uint32_t /*type*/, uint32_t lang, std::string& msg,
                                       ChatChannelSourceLocal sourceLocal, Channel* channel, Player* receiver)
{
    if (player == nullptr) {
        LOG_ERROR("module.ollamachat", "[Ollama Chat] ProcessChat: player is null");
        return;
    }
    if (msg.empty()) {
        return;
    }
    if (lang == LANG_ADDON) return;
    // Only a human's line opens a bridge request. A bot's own replies (BridgeHuman false) and bot chains never do,
    // so generated speech cannot feed back into the bridge or start a bot-to-bot loop.
    OllamaBridge::ChannelPlace place;
    if (channel)
        place = {channel->GetChannelId(), channel->GetName()};
    if (!g_Enable || !BridgeHuman(player) || !BridgeTakes(sourceLocal, place.id))
        return;
    // A command line takes no request and no budget.
    if (BridgeCommandLine(sourceLocal, msg))
    {
        if (g_DebugEnabled)
            LOG_INFO("module.ollamachat", "[Ollama Chat] Command line (indicator): no model reply.");
        return;
    }
    std::string receiverName = (receiver != nullptr) ? receiver->GetName() : "None";
    if (g_DebugEnabled)
    {
        LOG_INFO(
            "server.loading",
            "[Ollama Chat] Player {} sent msg: '{}' | Source: {} | Receiver: {}",
            player->GetName(), msg, (int)sourceLocal, receiverName);
    }

    // Only the command indicator above decides; no word list silences a line.

    // Check if this channel type is disabled
    if ((sourceLocal == SRC_SAY_LOCAL || sourceLocal == SRC_YELL_LOCAL) && g_DisableForSayYell)
    {
        if (g_DebugEnabled)
        {
            LOG_INFO("module.ollamachat", "[Ollama Chat] Say/Yell channels are disabled, skipping");
        }
        return;
    }

    if ((sourceLocal == SRC_PARTY_LOCAL || sourceLocal == SRC_BATTLEGROUND_LOCAL) && g_DisableForParty)
    {
        if (g_DebugEnabled)
        {
            LOG_INFO("module.ollamachat", "[Ollama Chat] Party channels are disabled, skipping");
        }
        return;
    }

    if (sourceLocal == SRC_GUILD_LOCAL && g_DisableForGuild)
    {
        if (g_DebugEnabled)
            LOG_INFO("module.ollamachat", "[Ollama Chat] Guild channels are disabled, skipping");
        return;
    }

    if (sourceLocal == SRC_WHISPER_LOCAL && !g_EnableWhisperReplies)
    {
        if (g_DebugEnabled)
            LOG_INFO("module.ollamachat", "[Ollama Chat] Whisper replies are disabled, skipping");
        return;
    }

    // Who could hear it: a whisper's receiver, the party's or the side's bots, else the bots around. BridgeHeard keeps
    // those of the guild or channel for a line said there.
    std::vector<Player*> bots;
    if (sourceLocal != SRC_WHISPER_LOCAL)
        bots = BotsWhoHear(player, sourceLocal);
    else if (receiver != player && IsBot(receiver))
        bots.push_back(receiver);

    BridgeHeard(player, sourceLocal, lang, msg, bots, place);
}

// --------------------------------------------------------------------------
// Maintenance
// --------------------------------------------------------------------------

void OllamaChatMaintenance::OnPlayerLogout(Player* player)
{
    if (!player)
        return;

    // J6e-c: its watches (as bot or partner) end now.
    OllamaDispatch_BridgeWatchLogout(player->GetGUID().GetRawValue());
}
