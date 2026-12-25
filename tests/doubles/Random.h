#ifndef MOD_OLLAMA_CHAT_TEST_DOUBLE_RANDOM_H
#define MOD_OLLAMA_CHAT_TEST_DOUBLE_RANDOM_H

#include <cstdint>

// Test double of the core's Random.h: every draw is the lowest, so equal members keep the order of their guids.
inline uint32_t urand(uint32_t min, uint32_t) { return min; }

#endif
