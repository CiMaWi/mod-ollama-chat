#include "mod-ollama-chat_world.h"
#include "mod-ollama-chat_dispatch.h"

#include "Channel.h"
#include "Group.h"
#include "ObjectAccessor.h"
#include "Player.h"

#include "PlayerbotAI.h"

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

bool OllamaWorldSnapshot::RealPlayerWithin(Player* who, float distance) const
{
    if (!who || distance <= 0.0f || !who->IsInWorld())
        return false;

    for (Player* player : realPlayers)
    {
        if (player == who)
            continue;
        if (player->GetMapId() != who->GetMapId())
            continue;
        if (who->GetDistance(player) <= distance)
            return true;
    }
    return false;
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
