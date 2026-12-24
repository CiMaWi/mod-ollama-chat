#include "mod-ollama-chat_dispatch.h"
#include "mod-ollama-chat_api.h"
#include "mod-ollama-chat_bridge_listener.h"
#include "mod-ollama-chat_config.h"
#include "mod-ollama-chat_reply_split.h"
#include "mod-ollama-chat_response.h"
#include "mod-ollama-chat_world.h"

#include "CellImpl.h"
#include "CryptoRandom.h"
#include "Channel.h"
#include "ChannelMgr.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Guild.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"

#include "ChatCommandLine.h"
#include "PlayerbotAI.h"
#include "PlayerbotMgr.h"
#include "ThreadCheck.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    // LC25b: a question to the router. Workers fill the result; only the world thread calls done.
    struct RouteWork
    {
        OllamaBridge::RouteRequest request;
        OllamaRouteDone done;
        OllamaBridge::RouteResult result;
    };

    struct Task
    {
        OllamaBridge::DispatchSlot bridgeSlot;
        OllamaChatRequest request;       // Of a route only bridgeGeneration and bridgeSettings.
        std::optional<RouteWork> route;  // Set: a route, no generation.
    };

    struct Completion
    {
        OllamaBridge::DispatchSlot bridgeSlot;
        OllamaBridge::WorldOutcome bridgeOutcome = OllamaBridge::WorldOutcome::Cancelled;
        bool bridgeFinished = false;  // Its route is closed and its words are final: once, however often it is tried.
        bool bridgePrepared = false;
        bool waits = false;  // Its people are away: tried again at deliverAt.
        OllamaChatRequest request;
        std::optional<RouteWork> route;
        std::string       text;
        std::string secondText;  // LC10: the bridge reply's second chat message, empty for one message.
        Clock::time_point deliverAt;
    };

    // --- shared state -----------------------------------------------------

    std::mutex              g_queueMutex;
    std::condition_variable g_queueCv;
    std::deque<Task>        g_queue;
    bool                    g_running = false;

    std::mutex             g_doneMutex;
    std::deque<Completion> g_done;

    std::vector<std::thread> g_workers;

// Policy and selection are world-thread only; worker counters/tags carry no game references.
OllamaBridge::WorldPolicy g_bridgeWorld;
OllamaBridgeObserver g_bridgeObserver = nullptr;
OllamaBridge::CommandStats g_loggedCommands;  // World-thread: the counters in the last watchlist line.
uint64_t g_bridgeSilent = 0;  // World-thread: delivered action-only answers (DS.14), in the commands line.
uint64_t g_loggedSilent = 0;  // World-thread: the silent count in the last watchlist line.
uint64_t g_bridgeSplit = 0;   // World-thread: replies delivered as two chat messages (LC10), in the commands line.
uint64_t g_bridgeRefusedLong = 0;  // World-thread: replies refused for needing three messages (LC10), the same.
uint64_t g_loggedSplit = 0;
uint64_t g_loggedRefusedLong = 0;
std::map<std::string_view, uint64_t> g_lostAnswers;  // World-thread: by reason, for the status.
Clock::time_point g_nextCommandsLog{};
OllamaBridge::WatchCounters g_loggedWatches;  // World-thread: the watch counters in the last watchlist line (J6e-c).
Clock::time_point g_nextWatchesLog{};
OllamaBridge::WorldChannel g_bridgeChannel(
    g_bridgeWorld,
    [](OllamaBridge::WorldTicket const& ticket, OllamaBridge::DispatchGuard& guard)
    {
        OllamaBridge::CaptureMiss miss;
        return g_bridgeObserver && g_bridgeObserver(ticket, guard, miss);
    },
    OllamaBridge::Now, &OllamaChat_BridgeQuerySource(), &OllamaChat_BridgeCommandExecutor());
    std::atomic<uint64_t> g_bridgeGeneration{0};
    std::atomic<uint32_t> g_bridgeInFlight{0};

    std::atomic<uint32_t> g_inFlight{ 0 };
    std::atomic<uint64_t> g_totalSubmitted{ 0 };
    std::atomic<uint64_t> g_totalDelivered{ 0 };
    std::atomic<uint64_t> g_droppedQueueFull{ 0 };
    std::atomic<uint64_t> g_totalFailed{ 0 };

    std::mutex  g_errorMutex;
    std::string g_lastError;

    void RecordError(const std::string& what)
    {
        ++g_totalFailed;
        std::lock_guard<std::mutex> lock(g_errorMutex);
        g_lastError = what;
    }

    // --- worker -----------------------------------------------------------

    OllamaBridge::WorldOutcome BridgeOutcome(OllamaApiResult const& api)
    {
        using OllamaBridge::WorldOutcome;
        if (api.ok)
            return api.silent ? WorldOutcome::Silent : api.text.empty() ? WorldOutcome::Empty : WorldOutcome::Success;
        if (api.error == "bridge_expired_or_invalid_request")
            return WorldOutcome::Cancelled;
        if (api.error == "bridge_invalid_response")
            return WorldOutcome::Malformed;
        return WorldOutcome::Unavailable;
    }

    // Dropped when the bridge was retired meanwhile.
    void Publish(Completion completion)
    {
        std::lock_guard<std::mutex> lock(g_doneMutex);
        if (completion.request.bridgeGeneration == g_bridgeGeneration.load())
            g_done.push_back(std::move(completion));
    }

    // Always publishes, so the name check runs when the router fails.
    void PublishRoute(Task& task, OllamaBridge::RouteResult result)
    {
        Completion completion;
        completion.bridgeSlot = std::move(task.bridgeSlot);
        completion.request = std::move(task.request);
        completion.route = std::move(task.route);
        completion.route->result = std::move(result);
        completion.deliverAt = Clock::now();
        Publish(std::move(completion));
    }

    void RunRouteTask(Task& task)
    {
        if (task.request.bridgeGeneration != g_bridgeGeneration.load())
            return;
        OllamaBridge::RouteResult result;
        try
        {
            result = QueryOllamaRoute(task.request.bridgeSettings, task.route->request);
        }
        catch (...)
        {
            result = {};
            result.error = "bridge_unavailable";
        }
        PublishRoute(task, std::move(result));
    }

void RunBridgeTask(Task& task)
{
    if (task.route)
    {
        RunRouteTask(task);
        return;
    }
    Completion completion;
    completion.bridgeSlot = std::move(task.bridgeSlot);
    completion.request = std::move(task.request);
    task.request = {};  // No retained payload can outlive publication under the transferred slot.
    completion.deliverAt = Clock::now();
    try
    {
        if (completion.request.bridgeGeneration != g_bridgeGeneration.load())
            return;
        auto api = QueryOllamaBridge(completion.request.bridgeSettings, completion.request.bridgeTicket.request);
        completion.bridgeOutcome = BridgeOutcome(api);
        completion.text = std::move(api.text);
    }
    catch (...)
    {
        completion.bridgeOutcome = OllamaBridge::WorldOutcome::Unavailable;
    }
    // No cleanup, filter, typing or reloadable config reads on this worker path.
    Publish(std::move(completion));
}

    void WorkerLoop()
    {
        for (;;)
        {
            bool bridge = false;
            {
                Task task;

                {
                    std::unique_lock<std::mutex> lock(g_queueMutex);
                    g_queueCv.wait(lock, [] { return !g_running || !g_queue.empty(); });

                    if (!g_running && g_queue.empty())
                        return;

                    task = std::move(g_queue.front());
                    g_queue.pop_front();
                    // Count before unlocking: retirement must not observe a false drain.
                    if (task.request.bridgeGeneration)
                        ++g_bridgeInFlight;
                }

                bridge = task.request.bridgeGeneration != 0;
                ++g_inFlight;

                try
                {
                    RunBridgeTask(task);
                }
                catch (std::exception const& e)
                {
                    RecordError(e.what());
                    LOG_ERROR("module.ollamachat", "[Ollama Chat] Worker exception: {}", e.what());
                }
                catch (...)
                {
                    RecordError("unknown exception");
                    LOG_ERROR("module.ollamachat", "[Ollama Chat] Unknown worker exception.");
                }
            }  // Destroy task payload before releasing its slot or reporting actual worker drain.
            --g_inFlight;
            if (bridge)
                --g_bridgeInFlight;  // Real worker cleanup, independent of policy cancellation.
        }
    }

    // --- delivery (world thread only) -------------------------------------

// How long an answer whose people are away waits for its next capture.
constexpr std::chrono::milliseconds AwayRetry{250};

// An answer that nobody gets: counted by reason and logged without its words. One without words loses nothing.
void CountLost(Completion const& c, char const* reason)
{
    if (c.bridgeOutcome == OllamaBridge::WorldOutcome::Silent)
        return;

    ++g_lostAnswers[reason];
    LOG_INFO("module.ollamachat", "[Ollama Chat] Answer lost: bot {} to {}, {}", c.request.botGuid,
             c.request.targetGuid, reason);
}

// One fresh capture of the reply's conversation against the one it was asked in: who hears, sees and commands the bot
// now. A reply is captured twice (CN4b): when it is prepared and when it is due. Between a capture and the effects it
// allows only plain code of the same world tick runs. False: the answer waits for people who are away (c.waits), until
// the turn's deadline, or it is lost.
bool BridgeCurrent(Completion& c)
{
    bool const waited = std::exchange(c.waits, false);
    if (!g_bridgeObserver || c.request.bridgeGeneration != g_bridgeGeneration.load())
        return false;

    auto const& ticket = c.request.bridgeTicket;
    if (OllamaBridge::Expired(ticket.request.deadline, OllamaBridge::Now()))
    {
        CountLost(c, waited ? "away" : "late");
        return false;
    }
    OllamaBridge::DispatchGuard current;
    OllamaBridge::CaptureMiss miss;
    if (!g_bridgeObserver(ticket, current, miss))
    {
        c.waits = miss.away;
        if (c.waits)
            c.deliverAt = Clock::now() + AwayRetry;
        else
            CountLost(c, miss.reason);
        return false;
    }
    auto const now = OllamaBridge::Now();
    if (g_bridgeWorld.Current(ticket, now) &&
        OllamaBridge::DispatchGuardCurrent(ticket, c.request.bridgeGuard, current, now))
        return true;

    CountLost(c, "changed");
    return false;
}

// Whether a failed answer is owed the outage line: to whoever was spoken to. A bot that has an open line only because
// nobody else heard it stays silent, as when the router fails (LC.1); there only the line's name or the router tells.
bool OwesOutage(OllamaChatRequest const& request)
{
    auto const& input = request.bridgeTicket.request.input;
    return request.directAddress &&
           (!OllamaBridge::IsOpenPlace(request.bridgeGuard.source) || !input.routeReason.empty() ||
            OllamaRouter::NameAt(input.text, request.botName) != std::string_view::npos);
}

// Closes the answer's route and settles its outcome and words.
void FinishBridge(Completion& c)
{
    using namespace OllamaBridge;
    c.bridgeFinished = true;
    // DS.14: a silent answer stands only when this route did something (an authorized attempt, Applied or Failed);
    // otherwise it is no answer: the outage line for an addressed human, silence otherwise.
    bool const acted = g_bridgeChannel.Close(c.request.bridgeTicket);
    if (c.bridgeOutcome == WorldOutcome::Silent && !acted)
        c.bridgeOutcome = WorldOutcome::Empty;
    if (c.bridgeOutcome == WorldOutcome::Success)
    {
        // LC10: no clamp; a bridge reply is never cut (LC.11), only split below.
        c.text = ClientText(c.text);
        if (c.text.empty())
            c.bridgeOutcome = WorldOutcome::Empty;
        else
        {
            // Bot speech is never a playerbots command line, whoever hears it ("# Plan" -> "Plan").
            PlayerbotBridge::NeutralizeCommandIndicator(c.text);
            // LC10: over one chat line, two messages split at a sentence end; a reply that needs three, or has no
            // fitting sentence end, is refused whole (a terminal no-line outcome) and counted.
            ReplySplit split = SplitReply(c.text);
            if (split.refused)
            {
                c.bridgeOutcome = WorldOutcome::Filtered;
                ++g_bridgeRefusedLong;
            }
            else
            {
                c.text = std::move(split.first);
                c.secondText = std::move(split.second);
                PlayerbotBridge::NeutralizeCommandIndicator(c.secondText);
            }
        }
    }
}

bool PrepareBridge(Completion& c)
{
    using namespace OllamaBridge;
    if (!c.bridgeFinished)
        FinishBridge(c);

    auto const action = DispatchTerminal(c.bridgeOutcome, OwesOutage(c.request));
    bool const silent = c.bridgeOutcome == WorldOutcome::Silent;  // No line, yet completed and delivered.
    // Nothing to say waits for nobody and loses nothing
    if (action == TerminalAction::Silence && !silent)
        return false;

    if (!BridgeCurrent(c) || !g_bridgeWorld.Complete(c.request.bridgeTicket, c.bridgeOutcome, Now()))
        return false;

    if (action == TerminalAction::Outage)
        c.text = DispatchOutageText();
    uint64_t delayMs = 0;
    if (g_EnableTypingSimulation && !silent)
    {
        // The whole reply is typed, both messages.
        std::size_t const typed = c.text.size() + (c.secondText.empty() ? 0 : 1 + c.secondText.size());
        delayMs = g_TypingSimulationBaseDelay + static_cast<uint64_t>(typed) * g_TypingSimulationDelayPerChar;
        if (g_TypingSimulationMaxDelay)
            delayMs = std::min(delayMs, static_cast<uint64_t>(g_TypingSimulationMaxDelay));
    }
    // Typed within the turn's life, or the due capture would drop the line
    int64_t const left = RemainingMs(c.request.bridgeTicket.request.deadline, Now()) - 250;
    delayMs = std::min(delayMs, static_cast<uint64_t>(std::max<int64_t>(left, 0)));
    c.deliverAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
    c.bridgePrepared = true;
    return true;
}

    bool AnyoneInRange(Player* bot, float distance)
    {
        if (!bot || !bot->IsInWorld() || distance <= 0.0f)
            return false;

        // Grid search: this runs on every Say/Yell delivery, and walking every
        // online character to answer "is anyone standing near me" is the kind
        // of thing that adds up on a bot-heavy realm.
        std::list<Player*> found;
        Acore::AnyPlayerInObjectRangeCheck check(bot, distance, false, true);
        Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, found, check);
        Cell::VisitObjects(bot, searcher, distance);

        for (Player* other : found)
            if (other && other != bot && other->IsInWorld())
                return true;

        return false;
    }

    // Returns true when the line actually went out.
    bool RouteMessage(Player* bot, PlayerbotAI* botAI, const Completion& c, std::string const& text,
                      const OllamaWorldSnapshot& world, Channel*& outChannel)
    {
        outChannel = nullptr;

        switch (c.request.source)
        {
            case SRC_GENERAL_LOCAL:
            {
                Channel* channel = OllamaResolveChannel(bot, c.request.channelName);
                if (!channel || !OllamaIsOnChannel(channel, bot->GetGUID()))
                    return false;

                // Checked before generating too; re-checked because the only
                // human in the channel can leave during the LLM round trip.
                if (!world.RealPlayerInChannel(channel))
                    return false;

                channel->Say(bot->GetGUID(), text, LANG_UNIVERSAL);
                outChannel = channel;
                return true;
            }

            // Guild, party and raid are re-checked here for the same reason
            // say and yell always were: the audience is validated at submit
            // time, and an LLM round trip is seconds long. Whoever the bot was
            // talking to can log out, leave the guild or drop group in that
            // window, and without this the bot announces to an empty channel.
            case SRC_GUILD_LOCAL:
            case SRC_OFFICER_LOCAL:
                if (g_DisableForGuild || !bot->GetGuild())
                    return false;
                if (!world.GuildHasRealPlayer(bot->GetGuildId()))
                    return false;
                return botAI->SayToGuild(text);

            case SRC_PARTY_LOCAL:
                if (g_DisableForParty || !bot->GetGroup())
                    return false;
                if (!OllamaGroupHasRealPlayer(bot))
                    return false;
                return botAI->SayToParty(text);

            case SRC_RAID_LOCAL:
                if (g_DisableForParty || !bot->GetGroup())
                    return false;
                if (!OllamaGroupHasRealPlayer(bot))
                    return false;
                return botAI->SayToRaid(text);

            case SRC_BATTLEGROUND_LOCAL:
                return !g_DisableForParty && OllamaSayToSide(bot, text);

            case SRC_YELL_LOCAL:
                if (g_DisableForSayYell || !AnyoneInRange(bot, g_YellDistance))
                    return false;
                return botAI->Yell(text);

            case SRC_WHISPER_LOCAL:
            {
                Player* target = ObjectAccessor::FindConnectedPlayer(ObjectGuid(c.request.targetGuid));
                if (!target)
                    return false;
                return botAI->Whisper(text, target->GetName());
            }

            case SRC_SAY_LOCAL:
            default:
                if (g_DisableForSayYell || !AnyoneInRange(bot, g_SayDistance))
                    return false;
                return botAI->Say(text);
        }
    }

    // The chat line of a consumed bridge generation. Every exit returns to DeliverBridge, which holds the claim.
    // Returns the generated text that went out; empty for none and for the outage line.
    std::string DeliverBridgeLine(Completion const& c, OllamaWorldSnapshot const& world)
    {
        if (c.bridgeOutcome == OllamaBridge::WorldOutcome::Silent)
        {
            // DS.14: the act was the answer: no line; counted and remembered as wordless.
            ++g_bridgeSilent;
            OllamaChat_BridgeRemember(c.request.bridgeTicket, {});
            return {};
        }
        // Fail closed for every text source (PrepareBridge strips generated text): a line that playerbots would parse
        // as a command is never sent, so no bot commands another bot or itself.
        std::string commandLine;
        if (PlayerbotBridge::ExtractChatCommand(c.text, commandLine) ||
            PlayerbotBridge::ExtractChatCommand(c.secondText, commandLine))
            return {};
        Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(c.request.botGuid));
        if (!bot || !bot->IsInWorld())
            return {};
        PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(bot);
        if (!botAI || !OllamaChat_BridgeMaySay(c.request))
            return {};
        // LC10: a reply in two messages is still one reply: the one-exchange memory sees what the bot said, both parts
        // joined by a space.
        std::string said = c.secondText.empty() ? c.text : c.text + ' ' + c.secondText;
        Channel* channel = nullptr;
        if (!RouteMessage(bot, botAI, c, c.text, world, channel))
        {
            CountLost(c, "not_sent");
            return {};
        }
        bool const generated = c.bridgeOutcome == OllamaBridge::WorldOutcome::Success;
        if (!c.secondText.empty())
        {
            // Only after the first message went out; once (DeliverBridge's claim).
            if (RouteMessage(bot, botAI, c, c.secondText, world, channel))
                ++g_bridgeSplit;
            else
                said = c.text;
        }
        ++g_totalDelivered;
        if (generated)
            OllamaChat_BridgeRemember(c.request.bridgeTicket, said);
        return generated ? said : std::string();
    }

    void DeliverBridge(Completion& c, OllamaWorldSnapshot const& world)
    {
        // The due capture: a conversation that changed since the reply was prepared ends the request without a line.
        if (!BridgeCurrent(c))
        {
            if (!c.waits)
                g_bridgeWorld.Cancel(c.request.bridgeTicket);
            return;
        }
        if (!g_bridgeWorld.Consume(c.request.bridgeTicket, OllamaBridge::Now()))
            return;
        std::string said;
        {
            // Keep policy authorization live through every effect, then dispose the one-shot claim on every exit.
            struct TerminalRelease
            {
                OllamaBridge::WorldTicket const& ticket;
                ~TerminalRelease() { g_bridgeWorld.Cancel(ticket); }
            } release{c.request.bridgeTicket};
            said = DeliverBridgeLine(c, world);
        }
        // After the release: until then the person's line it answers still waits.
        if (!said.empty())
            OllamaChat_BridgeWentOut(c.request, said);
    }
}

// --------------------------------------------------------------------------

OllamaBridge::WorldPolicy& OllamaDispatch_BridgeWorld() { return g_bridgeWorld; }

OllamaBridge::ChannelError OllamaDispatch_ChannelReceive(std::string_view route, std::string_view body,
                                                         std::shared_ptr<OllamaBridge::ChannelAnswer> const& answer)
{
    return g_bridgeChannel.Receive(route, body, answer);
}

void OllamaDispatch_BridgeWatchLogout(uint64_t guid)
{
    // J5g: the watch table is world-thread only (no mutex). Off the world thread the edit is skipped and reported
    // once (playerbots' world-thread test, set on every world update); the 500 ms scan drops a watch whose bot or
    // partner has gone.
    if (!PlayerbotThreadCheck::IsWorldThread())
    {
        static std::atomic<bool> reported{false};
        PlayerbotThreadCheck::ReportWrongThread(reported, "OllamaChat watch logout (skipped)", __FILE__, __LINE__);
        return;
    }
    g_bridgeChannel.Watches().Cancel(guid);
}

namespace
{
// J5d transport on 127.0.0.1: its threads call only the I/O-safe Receive above (C3). Defined after the channel, so
// static destruction stops it first.
OllamaBridge::ChannelListener g_bridgeListener(OllamaDispatch_ChannelReceive,
                                               [](bool warning, std::string const& line)
                                               {
                                                   if (warning)
                                                       LOG_WARN("module.ollamachat", "{}", line);
                                                   else
                                                       LOG_INFO("module.ollamachat", "{}", line);
                                               });
}  // namespace

void OllamaDispatch_BridgeListen(uint32_t port)
{
    OllamaEndpointSettings const settings = OllamaConfig_Snapshot();
    bool const wanted = OllamaBridge::BridgeUsable(g_Enable, settings.bridge);
    g_bridgeListener.Configure(wanted, port, wanted ? settings.bridge.token : std::string());
}

void OllamaDispatch_SetBridgeObserver(OllamaBridgeObserver observer)
{
    // Rebinding cannot make work captured by a previous adapter eligible.
    OllamaDispatch_BridgeConfigured();
    g_bridgeObserver = observer;
}

static void RetireBridgeWork()
{
    g_bridgeGeneration = 0;
    g_bridgeChannel.Retire();
    OllamaChat_BridgeReset();
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        std::erase_if(g_queue, [](Task const& task) { return task.request.bridgeGeneration != 0; });
    }
    {
        std::lock_guard<std::mutex> lock(g_doneMutex);
        std::erase_if(g_done, [](Completion const& item) { return item.request.bridgeGeneration != 0; });
    }
    g_bridgeWorld.Shutdown();
}

void OllamaDispatch_BridgeConfigured()
{
    RetireBridgeWork();
    g_bridgeChannel.Configure(true);  // LCB6b: the channel runs whenever the bridge does (no ChannelEnabled).
    OllamaEndpointSettings const settings = OllamaConfig_Snapshot();
    std::string epoch;
    bool const usable = OllamaBridge::BridgeUsable(g_Enable, settings.bridge);
    if (usable)
    {
        // Core cryptographic entropy; never process id/time/CLI/model-provided authority.
        auto const bytes = Acore::Crypto::GetRandomBytes<32>();
        char const hex[] = "0123456789abcdef";
        epoch.reserve(bytes.size() * 2);
        for (auto byte : bytes)
        {
            epoch.push_back(hex[byte >> 4]);
            epoch.push_back(hex[byte & 15]);
        }
    }
    g_bridgeWorld.Configured(g_Enable, settings.bridge, std::move(epoch));
    // Workers start with the first usable bridge settings (start-up or reload) and live until shutdown; an idle
    // module has none. Start is idempotent; reload never joins workers.
    if (usable)
        OllamaDispatch_Start();
}

void OllamaDispatch_Start()
{
    std::lock_guard<std::mutex> lock(g_queueMutex);
    if (g_running)
        return;

    g_running = true;
    g_OllamaHttpStop = false;
    g_bridgeObserver = OllamaChat_BridgeObserve;
    OllamaChat_BridgeInstallAbilities();

    uint32_t count = g_DispatchWorkerThreads;
    if (count == 0)
        count = 4;
    if (count > 64)
        count = 64;

    g_workers.reserve(count);
    for (uint32_t i = 0; i < count; ++i)
        g_workers.emplace_back(WorkerLoop);

    LOG_INFO("module.ollamachat", "[Ollama Chat] Dispatcher started with {} worker threads.", count);
}

void OllamaDispatch_Stop()
{
    // Revoke before the terminal worker join. Reload/tick never joins workers.
    g_bridgeGeneration = 0;
    g_bridgeListener.Stop();  // Bounded join of the 127.0.0.1 listener before the channel it feeds is revoked.
    g_bridgeChannel.Configure(false);
    OllamaChat_BridgeReset();
    g_bridgeWorld.Shutdown();
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        if (!g_running)
            return;
        g_running = false;
        g_queue.clear();
    }

    g_OllamaHttpStop = true;  // A worker waiting for an answer gives it up: the join below waits for it.
    g_queueCv.notify_all();

    for (auto& worker : g_workers)
        if (worker.joinable())
            worker.join();

    g_workers.clear();

    {
        std::lock_guard<std::mutex> lock(g_doneMutex);
        g_done.clear();
    }

    LOG_INFO("module.ollamachat", "[Ollama Chat] Dispatcher stopped.");
}

bool OllamaDispatch_SubmitBridge(OllamaChatRequest request, OllamaBridge::WorldScope const& scope,
                                 OllamaBridge::Context input, OllamaBridge::DispatchGuard guard, int64_t lifetimeMs)
{
    using namespace OllamaBridge;
    if (!g_bridgeObserver || request.botGuid != scope.botGuid || request.targetGuid != input.speakerGuid ||
        request.botName.size() > 128 || request.scopeKey.size() > 256 || request.directAddress != input.directAddress)
        return false;
    DispatchSource source = DispatchSource::Unsupported;
    switch (request.source)
    {
        case SRC_WHISPER_LOCAL:
            source = DispatchSource::Whisper;
            break;
        case SRC_SAY_LOCAL:
            source = DispatchSource::Say;
            break;
        case SRC_YELL_LOCAL:
            source = DispatchSource::Yell;
            break;
        case SRC_PARTY_LOCAL:
            source = DispatchSource::Party;
            break;
        case SRC_GUILD_LOCAL:
            source = DispatchSource::Guild;
            break;
        case SRC_GENERAL_LOCAL:
            source = DispatchSource::Channel;
            break;
        case SRC_BATTLEGROUND_LOCAL:
            source = DispatchSource::Battleground;
            break;
        default:
            return false;
    }
    // An open line that is not addressed needs a reason to be answered: the router's, a wake, a cause, a bot's line
    if (guard.source != source || (IsOpenPlace(source) && !input.directAddress && input.routeReason.empty() &&
                                   input.wakeCondition.empty() && input.cause.empty() && input.speakerBot.empty()))
        return false;
    auto settings = OllamaConfig_Snapshot();
    Identity const identity{settings.bridge.instance, settings.bridge.provider, settings.bridge.endpoint, scope.epoch};
    if (settings.bridge.token != g_bridgeWorld.Snapshot().token || !(identity == g_bridgeWorld.Selected()))
        return false;
    auto slot = DispatchSlot::Acquire();
    auto ticket = g_bridgeWorld.Reserve(scope, std::move(input), Now(), lifetimeMs);
    if (!ticket.generation)
        return false;
    request.bridgeGeneration = ticket.generation;
    request.bridgeSettings = std::move(settings);
    request.bridgeTicket = ticket;
    request.channelName = guard.place.name;
    request.channelId = guard.place.id;
    request.bridgeGuard = std::move(guard);
    Completion pending;
    pending.request = std::move(request);
    pending.bridgeSlot = std::move(slot);
    // Register captures the conversation afresh and refuses one that differs from the guard.
    if (ticket.generation != g_bridgeGeneration.load() ||
        !g_bridgeChannel.Register(ticket, pending.request.bridgeGuard))
    {
        g_bridgeWorld.Cancel(ticket);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        if (!g_running)
        {
            g_bridgeChannel.Close(ticket);
            g_bridgeWorld.Cancel(ticket);
            return false;
        }
        if (g_MaxQueueDepth > 0 && g_queue.size() >= g_MaxQueueDepth)
        {
            ++g_droppedQueueFull;
            pending.bridgeOutcome = WorldOutcome::QueueFull;
            pending.deliverAt = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> doneLock(g_doneMutex);
            g_done.push_back(std::move(pending));
            return true;  // Accepted one terminal outage, not another provider attempt.
        }
        if (!g_bridgeWorld.MarkQueued(ticket, Now()))
        {
            g_bridgeChannel.Close(ticket);
            g_bridgeWorld.Cancel(ticket);
            return false;
        }
        Task task;
        task.request = std::move(pending.request);
        task.bridgeSlot = std::move(pending.bridgeSlot);
        g_queue.push_back(std::move(task));
    }
    ++g_totalSubmitted;
    g_queueCv.notify_one();
    return true;
}

bool OllamaDispatch_Route(OllamaRouter::Ask ask, OllamaRouteDone done)
{
    using namespace OllamaBridge;
    static uint64_t sequence = 0;  // World thread.
    uint64_t const generation = g_bridgeGeneration.load();
    std::string const epoch = g_bridgeWorld.Selected().epoch;
    if (!generation || epoch.empty())
        return false;
    OllamaRouter::Bound(ask.listeners);
    Task task;
    task.bridgeSlot = DispatchSlot::Acquire();
    task.request.bridgeGeneration = generation;
    task.request.bridgeSettings = OllamaConfig_Snapshot();
    task.route = RouteWork{{epoch, epoch + "-r" + std::to_string(++sequence),
                            CaptureDeadline(Now(), OllamaRouter::BudgetMs), std::move(ask)},
                           std::move(done),
                           {}};
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        if (!g_running)
            return false;
        if (g_MaxQueueDepth > 0 && g_queue.size() >= g_MaxQueueDepth)
        {
            ++g_droppedQueueFull;
            PublishRoute(task, {false, {}, "queue_full"});
            return true;
        }
        g_queue.push_back(std::move(task));
    }
    g_queueCv.notify_one();
    return true;
}

// A route still queued behind other work when its budget ends is answered by the name check now.
static void ExpireQueuedRoutes()
{
    auto const now = OllamaBridge::Now();
    std::lock_guard<std::mutex> lock(g_queueMutex);
    for (auto it = g_queue.begin(); it != g_queue.end();)
        if (it->route && OllamaBridge::Expired(it->route->request.deadline, now))
        {
            PublishRoute(*it, {false, {}, "queue_timeout"});
            it = g_queue.erase(it);
        }
        else
            ++it;
}

// World thread: the router's names, or the name check's when it failed.
static void AnswerRoute(Completion& c)
{
    RouteWork& route = *c.route;
    if (c.request.bridgeGeneration != g_bridgeGeneration.load())
        return;
    if (!route.result.ok)
    {
        RecordError("route: " + route.result.error);
        LOG_DEBUG("module.ollamachat", "[Ollama Chat] Route {} failed ({}): the name check decides",
                  route.request.requestId, route.result.error);
        route.result.picks.clear();
        if (uint64_t const named = OllamaRouter::NameCheck(route.request.ask.text, route.request.ask.listeners))
            route.result.picks.push_back({named, std::string(OllamaRouter::Addressed)});
    }
    try
    {
        route.done(route.result.picks);
    }
    catch (std::exception const& e)
    {
        LOG_ERROR("module.ollamachat", "[Ollama Chat] Route answer exception: {}", e.what());
    }
}

static void ActivateBridge()
{
    g_bridgeGeneration = g_bridgeWorld.Generation();
}

namespace
{
// Smoke-test watchlist: typed command counters as fixed fields, after a change and at most once a minute.
void LogBridgeCommands(Clock::time_point now)
{
    OllamaBridge::CommandStats const& stats = g_bridgeChannel.Commands();
    if (now < g_nextCommandsLog || (stats == g_loggedCommands && g_bridgeSilent == g_loggedSilent &&
                                    g_bridgeSplit == g_loggedSplit && g_bridgeRefusedLong == g_loggedRefusedLong))
        return;
    g_loggedCommands = stats;
    g_loggedSilent = g_bridgeSilent;
    g_loggedSplit = g_bridgeSplit;
    g_loggedRefusedLong = g_bridgeRefusedLong;
    g_nextCommandsLog = now + std::chrono::minutes(1);
    LOG_INFO("module.ollamachat",
             "[Ollama Chat] Bridge commands: proposed {} duplicates {} refused {} attempts {} applied {} "
             "failed {} withheld {} silent {} split {} toolong {}",
             stats.proposed, stats.duplicates, stats.refused, stats.attempts, stats.applied, stats.failed,
             stats.withheld, g_bridgeSilent, g_bridgeSplit, g_bridgeRefusedLong);
}

// Smoke-test watchlist (J6e-c): watch counters, after a change and at most once a minute.
void LogBridgeWatches(Clock::time_point now)
{
    OllamaBridge::WatchCounters const watches = g_bridgeChannel.Watches().Counters();
    if (now < g_nextWatchesLog || watches == g_loggedWatches)
        return;
    g_loggedWatches = watches;
    g_nextWatchesLog = now + std::chrono::minutes(1);
    LOG_INFO("module.ollamachat", "[Ollama Chat] Bridge watches: armed {} fired {} expired {} dropped {} rejected {}",
             watches.armed, watches.fired, watches.expired, watches.dropped, watches.rejected);
}
}  // namespace

// DS.14 (c), J6e-c: one watch scan. Each watch costs one fresh read of its own bot; a fired watch opens at most one
// wake, which gets no authority of its own (BridgeSubmit, then the full command path on its route).
static void ScanBridgeWatches()
{
    auto& watches = g_bridgeChannel.Watches();
    std::vector<OllamaBridge::Watch> due;
    watches.Scan(
        OllamaBridge::Now(), [](OllamaBridge::Watch const& watch, OllamaBridge::WatchFacts& facts)
        { return OllamaChat_BridgeQuerySource().ReadWatch(watch.botGuid, watch.partnerGuid, facts); }, due);
    for (auto& watch : due)
    {
        OllamaBridge::WakeOutcome const outcome = OllamaChat_BridgeWake(watch);
        if (outcome == OllamaBridge::WakeOutcome::Refused)
            LOG_DEBUG("module.ollamachat", "[Ollama Chat] Bridge wake dropped: bot {} watch {}", watch.botGuid,
                      watch.id);
        watches.Woke(std::move(watch), outcome, OllamaBridge::Now());
    }
}

// The bridge lifecycle part of the world tick: a retirement made by a reload is proven drained once no generation,
// slot or channel work is left; then the selection. Nothing runs with the module disabled.
static void UpdateBridgeLifecycle()
{
    if (!g_Enable)
        return;
    g_bridgeWorld.Expire(OllamaBridge::Now());
    OllamaChat_BridgeRefresh();
    if (g_bridgeWorld.ObserveDrain(g_bridgeInFlight.load() == 0 && OllamaBridge::DispatchSlot::Used() == 0 &&
                                   g_bridgeChannel.Drained()))
        ActivateBridge();
}

void OllamaDispatch_Update(uint32_t /*diff*/, PlayerbotBridge::PostMapJoin const& join)
{
    // Typed effects get the post-map-join phase for this call only.
    OllamaBridge::EffectPhase const phase(join);
    UpdateBridgeLifecycle();
    // The reload that disabled the module may have dropped watches: their counters line stays visible.
    LogBridgeWatches(Clock::now());
    if (!g_Enable)
        return;  // Disabled: nothing else (OnUpdate calls this tick in that state too).
    // Bounded independent reverse lane; no HTTP, waits or generation-worker dependency.
    g_bridgeListener.Tend();
    g_bridgeChannel.Update(&phase);
    // DS.14 (c), J6e-c: watches, post-map-join, at most every 500 ms and nothing at all while none exists.
    if (g_bridgeChannel.Watches().Due(OllamaBridge::Now()))
        ScanBridgeWatches();
    ExpireQueuedRoutes();
    const auto now = Clock::now();
    LogBridgeCommands(now);

    // Move due completions out under the lock, then deliver without it: a completion that is not due yet goes
    // back under the lock.
    std::vector<Completion> due;

    {
        std::lock_guard<std::mutex> lock(g_doneMutex);

        for (auto it = g_done.begin(); it != g_done.end(); )
        {
            if (it->deliverAt <= now)
            {
                due.push_back(std::move(*it));
                it = g_done.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    for (Completion& c : due)
        if (c.route)
            AnswerRoute(c);
    std::erase_if(due, [](Completion const& c) { return c.route.has_value(); });
    if (due.empty())
        return;

    // One pass over the online player list for the whole tick, rather than one
    // per delivery.
    OllamaWorldSnapshot world;
    world.Build();

    for (Completion& c : due)
    {
        if (c.request.bridgeGeneration != g_bridgeGeneration.load())
            continue;
        try
        {
            bool const ready = c.bridgePrepared || PrepareBridge(c);
            // One look at the clock: an answer falling due between two would be neither said nor kept
            bool const isDue = ready && c.deliverAt <= Clock::now();
            if (isDue)
                DeliverBridge(c, world);
            if (c.waits || (ready && !isDue))
                Publish(std::move(c));
            else if (!ready)
                g_bridgeWorld.Cancel(c.request.bridgeTicket);
        }
        catch (const std::exception& e)
        {
            LOG_ERROR("module.ollamachat", "[Ollama Chat] Delivery exception: {}", e.what());
        }
    }
}

OllamaDispatchStats OllamaDispatch_GetStats()
{
    OllamaDispatchStats stats{};

    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        stats.queuedRequests = static_cast<uint32_t>(g_queue.size());
        stats.workers        = static_cast<uint32_t>(g_workers.size());
    }
    {
        std::lock_guard<std::mutex> lock(g_doneMutex);
        stats.pendingDeliveries = static_cast<uint32_t>(g_done.size());
    }
    {
        std::lock_guard<std::mutex> lock(g_errorMutex);
        stats.lastError = g_lastError;
    }

    stats.inFlight = g_inFlight.load();
    stats.totalSubmitted = g_totalSubmitted.load();
    stats.totalDelivered = g_totalDelivered.load();
    stats.totalDroppedQueueFull = g_droppedQueueFull.load();
    stats.totalFailed = g_totalFailed.load();
    stats.lostAnswers = g_lostAnswers;

    return stats;
}

Channel* OllamaResolveChannel(Player* player, std::string const& name)
{
    ChannelMgr* mgr = player && !name.empty() ? ChannelMgr::forTeam(player->GetTeamId()) : nullptr;
    return mgr ? mgr->GetChannel(name, player, false) : nullptr;
}

bool OllamaIsOnChannel(Channel const* channel, ObjectGuid guid)
{
    return channel && channel->HasMember(guid);
}
