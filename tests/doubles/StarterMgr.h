#ifndef MOD_OLLAMA_CHAT_TEST_DOUBLE_STARTERMGR_H
#define MOD_OLLAMA_CHAT_TEST_DOUBLE_STARTERMGR_H

#include <cstdint>
#include <vector>

#include "ObjectGuid.h"
#include "StarterRules.h"

// Test double of mod-playerbots' StarterMgr (groups-2 GR21) for the selftests that compile the bridge adapter: nobody
// is online unless a test lists a listener and queues its entries (GR28b). The reader itself is proven by
// bridge-starters-selftest.
class StarterMgr
{
public:
    static StarterMgr& Instance()
    {
        static StarterMgr instance;
        return instance;
    }

    bool Online() const { return !Listening.empty(); }
    std::vector<ObjectGuid> Listeners() const { return Listening; }
    std::vector<StarterRules::Entry> Since(ObjectGuid, uint64_t after) const
    {
        std::vector<StarterRules::Entry> later;
        for (StarterRules::Entry const& entry : Queue)
            if (entry.Seq > after)
                later.push_back(entry);
        return later;
    }

    inline static std::vector<ObjectGuid> Listening;
    inline static std::vector<StarterRules::Entry> Queue;  // every listener's
};

#endif
