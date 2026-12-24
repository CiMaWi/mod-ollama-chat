#ifndef MOD_OLLAMA_CHAT_DISPATCH_H
#define MOD_OLLAMA_CHAT_DISPATCH_H

#include "mod-ollama-chat_handler.h"
#include "mod-ollama-chat_bridge_chains.h"
#include "mod-ollama-chat_bridge_world.h"
#include "mod-ollama-chat_bridge_query.h"
#include "mod-ollama-chat_api.h"

#include "ObjectGuid.h"
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Player;
class Channel;

namespace PlayerbotBridge
{
class PostMapJoin;
}

// --------------------------------------------------------------------------
// Central dispatcher.
//
// THE RULE THIS FILE EXISTS TO ENFORCE:
//   worker threads do HTTP and string work only.
//   every read or write of a Player, Channel, Guild, Group or Map happens on
//   the world thread.
//
// Previously each candidate bot spawned its own detached std::thread which
// then called ObjectAccessor, Channel::Say, botAI->Say and re-entered the
// whole eligibility scan -- all racing Map::Update, and all unbounded.
//
// Now: the caller builds the prompt on the world thread and submits. A fixed
// pool of workers performs the generation. Completions come back through a
// queue that OllamaDispatch_Update() drains on the world thread, which is the
// only place delivery happens.
// --------------------------------------------------------------------------

// Is this guid a member of this exact channel instance?
//
// The playerbots fork dropped Player::IsInChannel. Channel::HasMember
// (map-chunks MC33) reads the member set under the channel's lock, so
// membership stays exact, including custom (unnumbered) channels, from any
// thread.
bool OllamaIsOnChannel(Channel const* channel, ObjectGuid guid);
// The channel of this full name on the player's side, null for none.
Channel* OllamaResolveChannel(Player* player, std::string const& name);

struct OllamaChatRequest
{
    // Set by SubmitBridge, the only way in.
    uint64_t bridgeGeneration = 0;
    OllamaEndpointSettings bridgeSettings;
    OllamaBridge::WorldTicket bridgeTicket;
    OllamaBridge::DispatchGuard bridgeGuard;
    // Who speaks, and to whom.
    uint64_t botGuid    = 0;
    uint64_t targetGuid = 0;      // 0 when there is no specific addressee

    // Where the line goes.
    ChatChannelSourceLocal source = SRC_SAY_LOCAL;
    std::string            channelName;
    uint32_t               channelId = 0;

    // The conversation space the line belongs to (Governor_MakeScopeKey).
    std::string scopeKey;

    // This line was aimed at this bot in particular -- whispered, named, or
    // said in a small party it belongs to -- rather than said to the room.
    // Decided on the world thread at submit time, where the Group is live, and
    // carried here so delivery does not have to guess it back from `source`:
    // a failed answer to a direct address says the outage line, any other is
    // silent.
    bool directAddress = false;

    // LC29c: the lines before this one, when it answers another bot.
    std::optional<OllamaChains::Chain> chain;
    // A starter that asks the person something or tells them what comes next (OllamaStarters::Announces).
    bool announcement = false;

    // Resolved on the world thread before submission so the worker never has
    // to touch a Player to know these.
    std::string botName;
};

// World-only adapter. Null by default: b2a cannot produce effects until b2b supplies real game validation.
// Called afresh when a request is registered, when its reply is prepared and when it is due (CN4b); must not cache game
// pointers or accept wire-authored authority. False sets the miss: an answer waits for people who are only away.
using OllamaBridgeObserver = bool (*)(OllamaBridge::WorldTicket const&, OllamaBridge::DispatchGuard&,
                                      OllamaBridge::CaptureMiss&);
void OllamaDispatch_SetBridgeObserver(OllamaBridgeObserver observer);
bool OllamaDispatch_SubmitBridge(OllamaChatRequest request, OllamaBridge::WorldScope const& scope,
                                 OllamaBridge::Context input, OllamaBridge::DispatchGuard guard, int64_t lifetimeMs);

// LC25b, world thread: asks the router who reacts to a line, a starter or a bot's line, off the world thread. done runs
// once, in a later OllamaDispatch_Update and at most about OllamaRouter::BudgetMs later, with the bots to submit: the
// router's, or on any failure the one the text names. It must capture owned values only and look its players up again.
// False when no bridge is selected; a reload or shutdown drops the request. In both cases done never runs, and no
// request could be submitted either.
using OllamaRouteDone = std::function<void(std::vector<OllamaRouter::Pick> const&)>;
bool OllamaDispatch_Route(OllamaRouter::Ask ask, OllamaRouteDone done);

// World-thread game adapter and bounded, audience-scoped conversation memory. No legacy memory is imported.
bool OllamaChat_BridgeObserve(OllamaBridge::WorldTicket const& ticket, OllamaBridge::DispatchGuard& guard,
                              OllamaBridge::CaptureMiss& miss);
OllamaBridge::QueryWorldSource& OllamaChat_BridgeQuerySource();
// LC20b: the store packet's world (mod-ollama-chat_bridge_store.cpp), playerbots' past and record; world thread.
OllamaBridge::StoreWorld& OllamaChat_BridgeStoreWorld();
// LC3: installs the channel's ability index from playerbots' table (world thread, once at dispatcher start).
void OllamaChat_BridgeInstallAbilities();
// World-only typed effect adapter (bridge_effect.cpp).
OllamaBridge::CommandExecutor& OllamaChat_BridgeCommandExecutor();
void OllamaChat_BridgeRefresh();
void OllamaChat_BridgeReset();
// Right after a reply was delivered, in the same call: the binding the due capture refreshed takes the exchange.
void OllamaChat_BridgeRemember(OllamaBridge::WorldTicket const& ticket, std::string const& reply);
// LC29c, world thread, at delivery: whether an answer to another bot may still be said (true for any other line); and
// what follows a generated line that went out, once its claim is released: another bot may be asked for an answer.
bool OllamaChat_BridgeMaySay(OllamaChatRequest const& request);
void OllamaChat_BridgeWentOut(OllamaChatRequest const& request, std::string const& said);
// J6e-c, world thread (post-map-join scan): opens the wake generation of a fired watch through BridgeSubmit on a fresh
// capture with the stored bot, partner and source. NoMinute: the line ceiling is reached, nothing was read; Refused:
// none opened (capture failed, context changed).
OllamaBridge::WakeOutcome OllamaChat_BridgeWake(OllamaBridge::Watch const& watch);
// Groups-2 GR21, world thread (post-map-join, OllamaBotRandomChatter::OnUpdate): reads the starters mod-playerbots
// offered each real player (StarterMgr) after the module's mark and opens a cause turn per picked starter
// (mod-ollama-chat_bridge_starters.h). Nothing with the module off, no bridge selected or nobody online.
void OllamaChat_BridgeStarters();
// GR28a, world thread only: the requests with a cause the ceiling let through in the last minute (status command).
std::size_t OllamaChat_BridgeLinesLastMinute();
// J6e-c, world thread (logout hook): ends the watches whose bot or partner is guid.
void OllamaDispatch_BridgeWatchLogout(uint64_t guid);

// Drain finished generations and deliver them. World thread only. join is the post-map-join token that only
// OllamaBotRandomChatter::OnUpdate constructs, on its stack; it is used during this call and never stored.
void OllamaDispatch_Update(uint32_t diff, PlayerbotBridge::PostMapJoin const& join);

namespace OllamaBridge
{
// The typed-effect phase. Only OllamaDispatch_Update builds one, from the post-map-join token, for its own
// WorldChannel::Update call; it is neither copied nor stored.
struct EffectPhase final
{
    EffectPhase(EffectPhase const&) = delete;
    EffectPhase& operator=(EffectPhase const&) = delete;

    PlayerbotBridge::PostMapJoin const& join;

private:
    friend void ::OllamaDispatch_Update(uint32_t, PlayerbotBridge::PostMapJoin const&);
    explicit EffectPhase(PlayerbotBridge::PostMapJoin const& token) : join(token) {}
};
}  // namespace OllamaBridge

void OllamaDispatch_Start();
void OllamaDispatch_Stop();

// Explicit world-thread lifecycle notifications. Never called by native/CLI selection or queued callbacks.
// Every publication retires old Bridge work, including bearer-only reloads. Legacy queues are untouched.
void OllamaDispatch_BridgeConfigured();
// J5d, world thread on every config load: starts, keeps or stops the 127.0.0.1 channel listener. It runs whenever the
// Bridge settings are valid (LCB6b: no ChannelEnabled), and restarts only when the port or the token changed.
void OllamaDispatch_BridgeListen(uint32_t port);
OllamaBridge::WorldPolicy& OllamaDispatch_BridgeWorld();

// Shared native-adapter boundary; the listener checked the local game-link bearer before it calls this (LCB6a).
// route is an existing game-issued generation request id, never a wire-authored world scope. None: the world thread
// answers the packet through answer (LCB6b).
OllamaBridge::ChannelError OllamaDispatch_ChannelReceive(std::string_view route, std::string_view body,
                                                         std::shared_ptr<OllamaBridge::ChannelAnswer> const& answer);

struct OllamaDispatchStats
{
    uint32_t queuedRequests;
    uint32_t inFlight;
    uint32_t pendingDeliveries;
    uint32_t workers;
    uint64_t totalSubmitted;
    uint64_t totalDelivered;
    uint64_t totalDroppedQueueFull;
    uint64_t totalFailed;
    std::map<std::string_view, uint64_t> lostAnswers;  // Answers with words that nobody got, by reason.
    std::string lastError;
};
OllamaDispatchStats OllamaDispatch_GetStats();  // World thread.

#endif // MOD_OLLAMA_CHAT_DISPATCH_H
