#include "mod-ollama-chat_governor.h"

namespace
{
    GovernorStats g_stats{};
}

std::string Governor_MakeScopeKey(const char* sourceName, uint32_t channelId,
                                  const std::string& channelName,
                                  uint32_t guildId, uint32_t groupOrZoneId)
{
    std::string key = sourceName ? sourceName : "unknown";

    if (!channelName.empty())
    {
        key += "#";
        key += channelName;
        key += ":";
        key += std::to_string(channelId);
    }
    else if (guildId)
    {
        key += "#g";
        key += std::to_string(guildId);
    }
    else
    {
        key += "#z";
        key += std::to_string(groupOrZoneId);
    }

    return key;
}

void Governor_NoteRateBlocked() { ++g_stats.blockedRate; }

GovernorStats Governor_GetStats() { return g_stats; }
