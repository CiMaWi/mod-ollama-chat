#ifndef MOD_OLLAMA_CHAT_GOVERNOR_H
#define MOD_OLLAMA_CHAT_GOVERNOR_H

#include <cstdint>
#include <string>

// --------------------------------------------------------------------------
// Conversation governor.
//
// Every bridge line has a cause with its own limit, so nothing paces or scores
// a line here (how long bots may talk to each other is
// mod-ollama-chat_bridge_chains.h). The one limit is the ceiling on requests
// per minute (mod-ollama-chat_ceiling.h), asked before the model; this file
// counts what it refused, and names a conversation space.
//
// World thread only.
// --------------------------------------------------------------------------

// Build the key that identifies a conversation space. Channel messages key on
// the channel name, guild chat on the guild id, party/raid on the group, and
// say/yell on the zone.
std::string Governor_MakeScopeKey(const char* sourceName, uint32_t channelId,
                                  const std::string& channelName,
                                  uint32_t guildId, uint32_t groupOrZoneId);

// GR28a: the bridge's line ceiling refused a request.
void Governor_NoteRateBlocked();

// Snapshot for the .ollama status command.
struct GovernorStats
{
    uint32_t blockedRate;
};
GovernorStats Governor_GetStats();

#endif // MOD_OLLAMA_CHAT_GOVERNOR_H
