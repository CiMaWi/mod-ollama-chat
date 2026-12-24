#include "mod-ollama-chat_world.h"

#include "Channel.h"
#include "Chat.h"
#include "Group.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "mod-ollama-chat_dispatch.h"

bool OllamaIsRealPlayer(Player* player) { return IsPersonPlayer(player); }

void OllamaWorldSnapshot::Build()
{
    realPlayers.clear();
    guildsWithRealPlayer.clear();

    auto const& all = ObjectAccessor::GetPlayers();
    realPlayers.reserve(16);

    for (auto const& pair : all)
    {
        Player* player = pair.second;
        if (!player || !player->IsInWorld())
            continue;

        if (!OllamaIsRealPlayer(player))
            continue;

        realPlayers.push_back(player);

        if (uint32_t guildId = player->GetGuildId())
            guildsWithRealPlayer.insert(guildId);
    }
}

bool OllamaWorldSnapshot::RealPlayerInChannel(Channel* channel) const
{
    if (!channel)
        return false;

    for (Player* player : realPlayers)
        if (OllamaIsOnChannel(channel, player->GetGUID()))
            return true;

    return false;
}

bool OllamaGroupHasRealPlayer(Player* who)
{
    Group* group = who ? who->GetGroup() : nullptr;
    if (!group)
        return false;

    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (OllamaIsRealPlayer(ref->GetSource()))
            return true;

    return false;
}

bool OllamaSayToSide(Player* bot, std::string const& text)
{
    Group* group = bot->GetGroup();
    if (!group || !group->isBGGroup())
        return false;

    WorldPacket packet;
    ChatHandler::BuildChatPacket(packet, CHAT_MSG_BATTLEGROUND, LANG_UNIVERSAL, bot->GetGUID(), {}, text, CHAT_TAG_NONE,
                                 bot->GetName());
    bool heard = false;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        if (Player* reader = ref->GetSource(); OllamaIsRealPlayer(reader))
        {
            reader->SendDirectMessage(&packet);
            heard = true;
        }

    return heard;
}
