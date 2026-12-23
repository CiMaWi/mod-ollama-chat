#include "mod-ollama-chat_roleplay.h"
#include "mod-ollama-chat_config.h"

#include "Player.h"

bool Roleplay_IsLanguageBarrier(Player* speaker, Player* listener)
{
    if (!g_RoleplayEnable || !g_RoleplayCrossFactionGibberish)
        return false;
    if (!speaker || !listener)
        return false;

    // The client renders cross-faction say/yell as gibberish anyway, so a
    // fluent reply is the single most immersion-breaking thing the module can
    // do. Skipping the call fixes the immersion and saves a round trip.
    return speaker->GetTeamId() != listener->GetTeamId();
}
