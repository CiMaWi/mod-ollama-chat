#ifndef MOD_OLLAMA_CHAT_CEILING_H
#define MOD_OLLAMA_CHAT_CEILING_H

#include <cstddef>
#include <cstdint>
#include <deque>

// GR28a (GR.20): the one ceiling on lines with a cause, a number per minute over the whole server, asked once before
// the model, so a line that was paid for is never thrown away. Pure: the caller's clock and limit; world thread only.
namespace OllamaBridge
{
class LineCeiling
{
public:
    // Takes a place in the last 60 s; false when `perMinute` are taken. 0 = no ceiling.
    bool Take(int64_t nowMs, uint32_t perMinute)
    {
        if (Full(nowMs, perMinute))
            return false;
        taken.push_back(nowMs);
        return true;
    }

    bool Full(int64_t nowMs, uint32_t perMinute)
    {
        Trim(nowMs);
        return perMinute && taken.size() >= perMinute;
    }

    std::size_t LastMinute(int64_t nowMs)
    {
        Trim(nowMs);
        return taken.size();
    }

private:
    void Trim(int64_t nowMs)
    {
        while (!taken.empty() && nowMs - taken.front() >= 60000)
            taken.pop_front();
    }

    std::deque<int64_t> taken;
};
}  // namespace OllamaBridge

#endif  // MOD_OLLAMA_CHAT_CEILING_H
