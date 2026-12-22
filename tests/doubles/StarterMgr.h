#ifndef MOD_OLLAMA_CHAT_TEST_DOUBLE_STARTERMGR_H
#define MOD_OLLAMA_CHAT_TEST_DOUBLE_STARTERMGR_H

#include <cstdint>
#include <vector>

#include "ObjectGuid.h"
#include "StarterRules.h"

// Test double of mod-playerbots' StarterMgr (groups-2 GR21) for the selftests that compile the bridge adapter: nobody
// is online, so OllamaChat_BridgeStarters reads nothing. The reader itself is proven by bridge-starters-selftest.
class StarterMgr
{
public:
    static StarterMgr& Instance()
    {
        static StarterMgr instance;
        return instance;
    }

    bool Online() const { return false; }
    std::vector<ObjectGuid> Listeners() const { return {}; }
    std::vector<StarterRules::Entry> Since(ObjectGuid, uint64_t) const { return {}; }
};

#endif
