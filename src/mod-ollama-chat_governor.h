#ifndef MOD_OLLAMA_CHAT_GOVERNOR_H
#define MOD_OLLAMA_CHAT_GOVERNOR_H

#include "ObjectGuid.h"
#include <string>
#include <cstdint>

// --------------------------------------------------------------------------
// Conversation governor.
//
// Every bridge line has a cause with its own limit, so nothing paces or scores
// a line here. The one limit is the ceiling on requests per minute
// (mod-ollama-chat_ceiling.h), asked before the model; this file counts what it
// refused. What else is left serves the front end (ProcessChat): the scope key,
// the audience rule and open conversations.
//
// All entry points are mutex-guarded.
// --------------------------------------------------------------------------

// Build the key that identifies a conversation space. Channel messages key on
// the channel name, guild chat on the guild id, party/raid on the group, and
// say/yell on the zone.
std::string Governor_MakeScopeKey(const char* sourceName, uint32_t channelId,
                                  const std::string& channelName,
                                  uint32_t guildId, uint32_t groupOrZoneId);

// --- the audience rule ----------------------------------------------------

void Governor_NoteHumanMessage(const std::string& scopeKey);
bool Governor_HasRecentHuman(const std::string& scopeKey);

// --- open conversations ---------------------------------------------------

// Whether this bot answered this player in this scope lately. Nothing records
// an answer, so it is always false; it goes with its caller (living
// conversation's LC25c).
bool Governor_InConversation(ObjectGuid botGuid, ObjectGuid playerGuid,
                             const std::string& scopeKey);

// --- the ceiling's count --------------------------------------------------

// GR28a: the bridge's line ceiling refused a request.
void Governor_NoteRateBlocked();

// --- maintenance ----------------------------------------------------------

void Governor_Update();   // prune expired state; called from the world tick

// Snapshot for the .ollama status command.
struct GovernorStats
{
    uint32_t trackedScopes;
    uint32_t blockedRate;
    uint32_t blockedNoAudience;
};
GovernorStats Governor_GetStats();

#endif // MOD_OLLAMA_CHAT_GOVERNOR_H
