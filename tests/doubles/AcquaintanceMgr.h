#ifndef MOD_OLLAMA_CHAT_TEST_DOUBLE_ACQUAINTANCEMGR_H
#define MOD_OLLAMA_CHAT_TEST_DOUBLE_ACQUAINTANCEMGR_H

#include <cstdint>

// Test double of mod-playerbots' AcquaintanceMgr for the selftests that compile the bridge adapter: nobody knows anybody.
// Whom a guild line reaches by its score is proven by bridge-route-selftest.
class AcquaintanceMgr
{
public:
    static AcquaintanceMgr& Instance()
    {
        static AcquaintanceMgr instance;
        return instance;
    }
    uint32_t GetScore(uint32_t, uint32_t) const { return 0; }
};

#endif
