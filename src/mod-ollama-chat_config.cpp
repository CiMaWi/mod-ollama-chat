#include "mod-ollama-chat_config.h"
#include "Config.h"
#include "Log.h"
#include "mod-ollama-chat_api.h"
#include "mod-ollama-chat_bridge_listener.h"
#include "mod-ollama-chat_dispatch.h"

// --------------------------------------------
// Distance/Range Configuration
// --------------------------------------------
float      g_SayDistance       = 30.0f;
float      g_YellDistance      = 100.0f;

// --------------------------------------------
// Bridge link
// --------------------------------------------
OllamaBridge::Settings g_OllamaBridgeSettings;

// --------------------------------------------
// Feature Toggles & Core Settings
// --------------------------------------------
bool        g_Enable                          = true;
bool        g_DisableRepliesInCombat          = true;
bool        g_EnableWhisperReplies            = false;
uint32_t    g_StarterTurns                    = 2;
bool        g_DebugEnabled                    = false;

uint32_t g_DispatchWorkerThreads  = 4;
uint32_t g_MaxQueueDepth          = 64;

// --------------------------------------------
// Conversation governor
// --------------------------------------------
uint8_t  g_MaxChainDepth                 = 2;
uint32_t g_GlobalMessagesPerMinute       = 40;

// --------------------------------------------
// Roleplay mode
// --------------------------------------------
bool        g_RoleplayEnable                = false;
bool        g_RoleplayCrossFactionGibberish = true;

// --------------------------------------------
// Channel Disable Settings
// --------------------------------------------
bool g_DisableForSayYell = false;
bool g_DisableForGuild = false;
bool g_DisableForParty = false;

// --------------------------------------------
// Typing Simulation Settings
// --------------------------------------------
bool g_EnableTypingSimulation = false;
uint32_t g_TypingSimulationBaseDelay = 1000;     // 1000ms base delay
uint32_t g_TypingSimulationDelayPerChar = 250;
uint32_t g_TypingSimulationMaxDelay     = 8000;   // 250ms per character (4 chars/sec)


void LoadOllamaChatConfig()
{
    g_SayDistance                     = sConfigMgr->GetOption<float>("OllamaChat.SayDistance", 30.0f);
    g_YellDistance                    = sConfigMgr->GetOption<float>("OllamaChat.YellDistance", 100.0f);

    g_OllamaBridgeSettings.instance = sConfigMgr->GetOption<std::string>("OllamaChat.Bridge.Instance", "");
    g_OllamaBridgeSettings.provider = "claude";  // The wire's provider field: the one bridge there is.
    g_OllamaBridgeSettings.endpoint = sConfigMgr->GetOption<std::string>("OllamaChat.Bridge.Endpoint", "");
    g_OllamaBridgeSettings.token = sConfigMgr->GetOption<std::string>("OllamaChat.Bridge.Token", "");

    g_Enable                          = sConfigMgr->GetOption<bool>("OllamaChat.Enable", true);
    g_DisableRepliesInCombat          = sConfigMgr->GetOption<bool>("OllamaChat.DisableRepliesInCombat", true);
    g_EnableWhisperReplies            = sConfigMgr->GetOption<bool>("OllamaChat.EnableWhisperReplies", false);
    g_StarterTurns                    = sConfigMgr->GetOption<uint32_t>("OllamaChat.StarterTurns", 2);

    g_DebugEnabled                    = sConfigMgr->GetOption<bool>("OllamaChat.DebugEnabled", false);

    g_DispatchWorkerThreads = sConfigMgr->GetOption<uint32_t>("OllamaChat.WorkerThreads", 4);
    g_MaxQueueDepth                   = sConfigMgr->GetOption<uint32_t>("OllamaChat.MaxQueueDepth", 64);

    // --- Conversation governor -------------------------------------------
    g_MaxChainDepth                   = static_cast<uint8_t>(sConfigMgr->GetOption<uint32_t>("OllamaChat.BotConversation.MaxChainDepth", 2));
    g_GlobalMessagesPerMinute         = sConfigMgr->GetOption<uint32_t>("OllamaChat.RateLimit.GlobalPerMinute", 40);

    // --- Roleplay --------------------------------------------------------
    g_RoleplayEnable                  = sConfigMgr->GetOption<bool>("OllamaChat.Roleplay.Enable", false);
    g_RoleplayCrossFactionGibberish   = sConfigMgr->GetOption<bool>("OllamaChat.Roleplay.CrossFactionGibberish", true);

    // Typing Simulation
    g_EnableTypingSimulation          = sConfigMgr->GetOption<bool>("OllamaChat.EnableTypingSimulation", false);
    g_TypingSimulationBaseDelay       = sConfigMgr->GetOption<uint32_t>("OllamaChat.TypingSimulationBaseDelay", 1000);
    g_TypingSimulationDelayPerChar    = sConfigMgr->GetOption<uint32_t>("OllamaChat.TypingSimulationDelayPerChar", 250);
    g_TypingSimulationMaxDelay        = sConfigMgr->GetOption<uint32_t>("OllamaChat.TypingSimulationMaxDelay", 8000);

    // Publish the bridge settings for worker threads. They must never read
    // g_OllamaBridgeSettings directly -- reassigning it here would free the
    // buffers under a worker mid-request.
    OllamaConfig_Publish();
    // Explicit world-thread load/reload notification also retires work when the module is disabled.
    OllamaDispatch_BridgeConfigured();
    // J5d: the mailbox's 127.0.0.1 transport; a reload restarts it only when the port or the token changed.
    OllamaDispatch_BridgeListen(
        sConfigMgr->GetOption<uint32_t>("OllamaChat.Bridge.ChannelPort", OllamaBridge::DefaultListenerPort));
    if (g_Enable && !OllamaBridge::BridgeUsable(g_Enable, g_OllamaBridgeSettings))
        LOG_INFO("module.ollamachat",
                 "[Ollama Chat] Enabled without valid bridge settings (OllamaChat.Bridge.Instance, "
                 "Endpoint, Token): idle, no listener, no workers, nothing is generated.");

    // Channel disable settings
    g_DisableForSayYell = sConfigMgr->GetOption<bool>("OllamaChat.DisableForSayYell", false);
    g_DisableForGuild = sConfigMgr->GetOption<bool>("OllamaChat.DisableForGuild", false);
    g_DisableForParty = sConfigMgr->GetOption<bool>("OllamaChat.DisableForParty", false);

}

// Definition of the configuration WorldScript.
OllamaChatConfigWorldScript::OllamaChatConfigWorldScript() : WorldScript("OllamaChatConfigWorldScript") { }

void OllamaChatConfigWorldScript::OnStartup()
{
    LoadOllamaChatConfig();
}

void OllamaChatConfigWorldScript::OnShutdown()
{
    // Stop accepting work and join the workers before anything they touch goes
    // away. Detached threads had no such guarantee.
    OllamaDispatch_Stop();
}
