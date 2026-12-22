#include "mod-ollama-chat_governor.h"
#include "mod-ollama-chat_config.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <unordered_map>

namespace
{
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    std::mutex g_mutex;

    struct ScopeState
    {
        TimePoint lastHuman{};
    };

    std::unordered_map<std::string, ScopeState> g_scopes;

    GovernorStats g_stats{};

    inline double SecondsSince(TimePoint t, TimePoint now)
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(now - t).count() / 1000.0;
    }
}

// --------------------------------------------------------------------------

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

// --- the audience rule ----------------------------------------------------

void Governor_NoteHumanMessage(const std::string& scopeKey)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_scopes[scopeKey].lastHuman = Clock::now();
}

bool Governor_HasRecentHuman(const std::string& scopeKey)
{
    if (!g_RequireRecentHuman)
        return true;

    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_scopes.find(scopeKey);
    if (it == g_scopes.end())
    {
        ++g_stats.blockedNoAudience;
        return false;
    }

    if (SecondsSince(it->second.lastHuman, Clock::now()) <= double(g_HumanWindowSeconds))
        return true;

    ++g_stats.blockedNoAudience;
    return false;
}

// --- open conversations ---------------------------------------------------

bool Governor_InConversation(ObjectGuid /*botGuid*/, ObjectGuid /*playerGuid*/, const std::string& /*scopeKey*/)
{
    return false;
}

// --- the ceiling's count --------------------------------------------------

void Governor_NoteRateBlocked()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_stats.blockedRate;
}

// --- maintenance ----------------------------------------------------------

void Governor_Update()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    const TimePoint now = Clock::now();
    const double staleAfter = std::max(600.0, double(g_HumanWindowSeconds));
    std::erase_if(g_scopes, [&](auto const& scope) { return SecondsSince(scope.second.lastHuman, now) > staleAfter; });
}

GovernorStats Governor_GetStats()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    GovernorStats out = g_stats;
    out.trackedScopes = static_cast<uint32_t>(g_scopes.size());
    return out;
}
