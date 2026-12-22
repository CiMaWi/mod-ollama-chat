#include "mod-ollama-chat_expression.h"
#include "mod-ollama-chat_config.h"
#include "mod-ollama-chat_world.h"
#include "mod-ollama-chat_governor.h"
#include "mod-ollama-chat_dispatch.h"

#include "DBCStores.h"
#include "Log.h"
#include "MotionMaster.h"
#include "UnitDefines.h"
#include "ObjectAccessor.h"
#include "Opcodes.h"
#include "Player.h"
#include "Random.h"
#include "SharedDefines.h"
#include "WorldPacket.h"

#include "PlayerbotAI.h"
#include "PlayerbotMgr.h"

#include <algorithm>
#include <string>

namespace
{
    // Undoes whatever posture an emote left the bot in.
    //
    // Two separate things can stick:
    //
    //   UNIT_NPC_EMOTESTATE  set by HandleTextEmoteOpcode for dance. The only
    //                        thing that clears it for a real player is
    //                        MovementHandler.cpp:667, the handler for a
    //                        movement packet from the client. Bots move through
    //                        MotionMaster server-side and never send one.
    //
    //   stand state          set by us for sit/sleep/kneel (see below). Same
    //                        problem: nothing stands the bot back up.
    //
    // `standState` is the posture we applied, and it is only reverted when the
    // bot is still in exactly that posture -- so this never yanks a bot out of
    // a sit its own AI chose later, or interrupts eating and drinking.
    class BotClearEmoteStateEvent : public BasicEvent
    {
    public:
        BotClearEmoteStateEvent(ObjectGuid botGuid, uint8 standState, uint32 emoteState)
            : _botGuid(botGuid), _standState(standState), _emoteState(emoteState) { }

        bool Execute(uint64 /*time*/, uint32 /*diff*/) override
        {
            Player* bot = ObjectAccessor::FindConnectedPlayer(_botGuid);
            if (!bot || !bot->IsInWorld())
                return true;

            if (_emoteState != 0 &&
                bot->GetUInt32Value(UNIT_NPC_EMOTESTATE) == _emoteState)
            {
                bot->SetUInt32Value(UNIT_NPC_EMOTESTATE, EMOTE_ONESHOT_NONE);
            }

            if (_standState != UNIT_STAND_STATE_STAND &&
                bot->getStandState() == _standState)
            {
                bot->SetStandState(UNIT_STAND_STATE_STAND);
            }

            return true;
        }

    private:
        ObjectGuid _botGuid;
        uint8      _standState;
        uint32     _emoteState;
    };

    // sit / sleep / kneel reach HandleTextEmoteOpcode's `break` case: it
    // broadcasts the social line and then does nothing at all, so the bot
    // announced it was sitting down while standing there. A real client posts
    // the emote AND changes posture; this is the posture half.
    //
    // Returns UNIT_STAND_STATE_STAND when the emote is not a posture emote.
    uint8 StandStateForEmoteAnim(uint32 emoteAnim)
    {
        switch (emoteAnim)
        {
            case EMOTE_STATE_SIT:   return UNIT_STAND_STATE_SIT;
            case EMOTE_STATE_SLEEP: return UNIT_STAND_STATE_SLEEP;
            case EMOTE_STATE_KNEEL: return UNIT_STAND_STATE_KNEEL;
            default:                return UNIT_STAND_STATE_STAND;
        }
    }

    // A one-shot event so the gesture lands just after the chat line rather
    // than at the same instant, which reads as mechanical.
    class BotExpressionEvent : public BasicEvent
    {
    public:
        BotExpressionEvent(ObjectGuid botGuid, ObjectGuid targetGuid, uint32_t emoteId)
            : _botGuid(botGuid), _targetGuid(targetGuid), _emoteId(emoteId) { }

        bool Execute(uint64 /*time*/, uint32 /*diff*/) override
        {
            Player* bot = ObjectAccessor::FindConnectedPlayer(_botGuid);
            if (!bot || !bot->IsInWorld())
                return true;

            Player* target = ObjectAccessor::FindConnectedPlayer(_targetGuid);
            const bool targetUsable = target && target->IsInWorld() &&
                                      target->GetMapId() == bot->GetMapId();

            if (g_EnableBotFacing && targetUsable && IsSafeForFacing(bot))
            {
                if (g_BotFacingMaxDistance <= 0.0f ||
                    bot->GetDistance(target) <= g_BotFacingMaxDistance)
                {
                    bot->SetFacingToObject(target);
                }
            }

            if (_emoteId && g_EnableBotEmotes)
                BotPlayTextEmote(bot, _emoteId, targetUsable ? target->GetGUID() : ObjectGuid::Empty);

            return true;
        }

    private:
        ObjectGuid _botGuid;
        ObjectGuid _targetGuid;
        uint32_t   _emoteId;
    };
}

// --------------------------------------------------------------------------

bool IsSafeForFacing(Player* bot)
{
    if (!bot || !bot->IsInWorld() || !bot->IsAlive())
        return false;
    if (!bot->IsStopped() || bot->IsInCombat())
        return false;
    if (bot->IsInFlight() || bot->GetTransport())
        return false;
    if (bot->IsBeingTeleported())
        return false;
    if (bot->IsNonMeleeSpellCast(false))
        return false;

    MotionMaster* mm = bot->GetMotionMaster();
    return mm && mm->GetMotionSlotType(MOTION_SLOT_CONTROLLED) == NULL_MOTION_TYPE;
}

void BotPlayTextEmote(Player* bot, uint32_t textEmoteId, ObjectGuid targetGuid)
{
    if (!bot || !textEmoteId || !bot->IsInWorld() || !bot->IsAlive())
        return;

    WorldSession* session = bot->GetSession();
    if (!session)
        return;

    // Hand the core a client-shaped packet and let WorldSession do the rest.
    // This is what mod-playerbots' PlayerbotAI::PlayEmote does, and it gets us
    // the animation, the localized broadcast, the correct per-race/gender
    // variant number, achievement criteria and CreatureAI::ReceiveEmote for
    // free -- none of which a hand-built SMSG_TEXT_EMOTE would carry.
    WorldPacket data(CMSG_TEXT_EMOTE, 4 + 4 + 8);
    data << uint32(textEmoteId);
    data << uint32(0);              // emoteNum; the core recomputes the variant
    data << targetGuid;

    session->HandleTextEmoteOpcode(data);

    // Posture emotes. The core broadcast the line and stopped, so do the half
    // it leaves out -- but only from standing, so a bot already eating,
    // drinking or sitting on a chair is left alone.
    //
    // Gated on the duration being set: applying a posture we have no intention
    // of taking back off would leave the bot sitting forever, which is the bug
    // this whole block exists to avoid.
    uint8 appliedStand = UNIT_STAND_STATE_STAND;
    if (EmotesTextEntry const* em =
            g_StateEmoteDurationMs > 0 ? sEmotesTextStore.LookupEntry(textEmoteId) : nullptr)
    {
        const uint8 wanted = StandStateForEmoteAnim(em->textid);
        if (wanted != UNIT_STAND_STATE_STAND &&
            bot->getStandState() == UNIT_STAND_STATE_STAND)
        {
            bot->SetStandState(wanted);
            appliedStand = wanted;
        }
    }

    // Anything left stuck? UNIT_NPC_EMOTESTATE is read back rather than
    // re-deriving the core's switch, so this keeps working whatever the core
    // decides is a state emote. The value is carried into the event so the
    // clear only undoes this emote, not one something else set meanwhile.
    const uint32 emoteState = bot->GetUInt32Value(UNIT_NPC_EMOTESTATE);

    if (g_StateEmoteDurationMs > 0 &&
        (emoteState != 0 || appliedStand != UNIT_STAND_STATE_STAND))
    {
        bot->m_Events.AddEvent(
            new BotClearEmoteStateEvent(bot->GetGUID(), appliedStand, emoteState),
            bot->m_Events.CalculateTime(g_StateEmoteDurationMs));
    }
}

void ScheduleBotExpression(Player* bot, ObjectGuid targetGuid,
                           uint32_t textEmoteId, uint32_t delayMs)
{
    if (!bot)
        return;

    const bool wantFacing = g_EnableBotFacing && !targetGuid.IsEmpty();
    const bool wantEmote  = g_EnableBotEmotes && textEmoteId != 0;
    if (!wantFacing && !wantEmote)
        return;

    bot->m_Events.AddEvent(
        new BotExpressionEvent(bot->GetGUID(), targetGuid, textEmoteId),
        bot->m_Events.CalculateTime(delayMs));
}

// --------------------------------------------------------------------------

uint32_t GetMirrorEmote(uint32_t inbound)
{
    switch (inbound)
    {
        case TEXT_EMOTE_WAVE:         return TEXT_EMOTE_WAVE;
        case TEXT_EMOTE_HELLO:        return TEXT_EMOTE_HELLO;
        case TEXT_EMOTE_GREET:        return TEXT_EMOTE_GREET;
        case TEXT_EMOTE_HAIL:         return TEXT_EMOTE_WAVE;
        case TEXT_EMOTE_BOW:          return TEXT_EMOTE_BOW;
        case TEXT_EMOTE_CURTSEY:      return TEXT_EMOTE_BOW;
        case TEXT_EMOTE_SALUTE:       return TEXT_EMOTE_SALUTE;
        case TEXT_EMOTE_NOD:          return TEXT_EMOTE_NOD;
        case TEXT_EMOTE_AGREE:        return TEXT_EMOTE_AGREE;
        case TEXT_EMOTE_CHEER:        return TEXT_EMOTE_CHEER;
        case TEXT_EMOTE_APPLAUD:      return TEXT_EMOTE_CLAP;
        case TEXT_EMOTE_CLAP:         return TEXT_EMOTE_CLAP;
        case TEXT_EMOTE_LAUGH:        return TEXT_EMOTE_CHUCKLE;
        case TEXT_EMOTE_DANCE:        return TEXT_EMOTE_DANCE;
        case TEXT_EMOTE_THANK:        return TEXT_EMOTE_BOW;
        case TEXT_EMOTE_CONGRATULATE: return TEXT_EMOTE_THANK;
        case TEXT_EMOTE_HUG:          return TEXT_EMOTE_HUG;
        case TEXT_EMOTE_HIGHFIVE:     return TEXT_EMOTE_HIGHFIVE;
        case TEXT_EMOTE_TOAST:        return TEXT_EMOTE_TOAST;
        case TEXT_EMOTE_BYE:          return TEXT_EMOTE_WAVE;
        default:                      return 0;
    }
}

uint32_t GetCounterEmote(uint32_t inbound)
{
    switch (inbound)
    {
        case TEXT_EMOTE_FLEX:      return TEXT_EMOTE_LAUGH;
        case TEXT_EMOTE_RUDE:      return TEXT_EMOTE_GLARE;
        case TEXT_EMOTE_SPIT:      return TEXT_EMOTE_ANGRY;
        case TEXT_EMOTE_INSULT:    return TEXT_EMOTE_SNARL;
        case TEXT_EMOTE_MOCK:      return TEXT_EMOTE_FROWN;
        case TEXT_EMOTE_TAUNT:     return TEXT_EMOTE_THREATEN;
        case TEXT_EMOTE_THREATEN:  return TEXT_EMOTE_BRANDISH;
        case TEXT_EMOTE_CHALLENGE: return TEXT_EMOTE_READY;
        case TEXT_EMOTE_POKE:      return TEXT_EMOTE_EYEBROW;
        case TEXT_EMOTE_TICKLE:    return TEXT_EMOTE_GIGGLE;
        case TEXT_EMOTE_KISS:      return TEXT_EMOTE_BLUSH;
        case TEXT_EMOTE_FLIRT:     return TEXT_EMOTE_BASHFUL;
        case TEXT_EMOTE_CRY:       return TEXT_EMOTE_COMFORT;
        case TEXT_EMOTE_MOURN:     return TEXT_EMOTE_COMFORT;
        case TEXT_EMOTE_PLEAD:     return TEXT_EMOTE_PONDER;
        case TEXT_EMOTE_BEG:       return TEXT_EMOTE_SHRUG;
        case TEXT_EMOTE_HELPME:    return TEXT_EMOTE_READY;
        case TEXT_EMOTE_OOM:       return TEXT_EMOTE_NOD;
        case TEXT_EMOTE_PONDER:    return TEXT_EMOTE_SHRUG;
        case TEXT_EMOTE_STARE:     return TEXT_EMOTE_EYEBROW;
        case TEXT_EMOTE_ROAR:      return TEXT_EMOTE_CHEER;
        default:                   return 0;
    }
}

// --------------------------------------------------------------------------

ChatOnEmote::ChatOnEmote() : PlayerScript("ChatOnEmote", { PLAYERHOOK_ON_TEXT_EMOTE }) { }

void ChatOnEmote::OnPlayerTextEmote(Player* player, uint32 textEmote,
                                    uint32 /*emoteNum*/, ObjectGuid guid)
{
    if (!g_Enable || !g_EnableEmoteReactions || !player)
        return;

    if (guid.IsEmpty())
        return;

    // Only real players get a reaction; bot-to-bot emoting would loop.
    if (OllamaIsBotPlayer(player))
        return;

    Player* bot = ObjectAccessor::FindConnectedPlayer(guid);
    if (!bot || bot == player || !bot->IsInWorld())
        return;

    PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(bot);
    if (!botAI || !botAI->IsBotAI())
        return;

    if (g_DisableRepliesInCombat && bot->IsInCombat())
        return;

    if (player->GetMapId() != bot->GetMapId())
        return;
    if (g_SayDistance > 0.0f && bot->GetDistance(player) > g_SayDistance)
        return;

    // Debounce per (player, bot) pair so /spam cannot flood the queue.
    if (!Governor_TryConsumeEmoteReaction(bot->GetGUID(), player->GetGUID()))
        return;

    if (urand(1, 100) > g_EmoteReplyChance)
        return;

    // Pick a gesture style by configured weight.
    const uint32_t total = g_EmoteReplyMirrorWeight + g_EmoteReplyCounterWeight;
    if (total == 0)
        return;

    uint32_t const roll = urand(0, total - 1);
    uint32_t reactEmote = roll < g_EmoteReplyMirrorWeight ? GetMirrorEmote(textEmote) : GetCounterEmote(textEmote);

    // Fall back to the other table if this one had nothing for this emote.
    if (!reactEmote)
        reactEmote = GetMirrorEmote(textEmote);
    if (!reactEmote)
        reactEmote = GetCounterEmote(textEmote);
    if (!reactEmote)
        return;

    ScheduleBotExpression(bot, player->GetGUID(), reactEmote, g_BotExpressionDelayMs);

    if (g_DebugEnabled)
        LOG_INFO("module.ollamachat", "[Ollama Chat] Bot {} reacting to emote {} from {} with emote {}",
                 bot->GetName(), textEmote, player->GetName(), reactEmote);
}
