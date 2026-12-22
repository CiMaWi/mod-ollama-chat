#ifndef MOD_OLLAMA_CHAT_BRIDGE_INTENT_H
#define MOD_OLLAMA_CHAT_BRIDGE_INTENT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "BridgeIntentEffect.h"
#include "BridgeTexts.h"

namespace OllamaBridge
{
// WT18b: a place the planner knows by name (go_to, meet_at); the channel checked it is text, not blank.
constexpr std::size_t ChannelMaxPlaceName = 64;

constexpr uint32_t ChannelMaxCount = 1000;  // playerbots' and the hub's MAX_COUNT.

struct ChannelCommand
{
    std::string commandId;
    uint64_t issuerGuid = 0;
    uint64_t botGuid = 0;
    // LC3: 1..maxSteps steps, run as one order. The parser fills what the act takes: a unit and a quest by id or name
    // (exactly one), a place as given; the executor adds the bot, partner and group. playerbots checks the rest.
    std::vector<PlayerbotBridge::Order> steps;
};

// J5e: the module's own refusals, so the bot can turn one into its own in-world reply; a playerbots refusal keeps the
// words of playerbots' table. The wire carries the code and the sentence (fixed ASCII, no quotes or backslashes, the
// bot speaking to its conversation partner).
enum class CommandRefusal : uint8_t
{
    None,
    TooSoon,
    Unavailable,
    NotFighting,  // J6e-c watch refusals.
    NotBusy,
    WaitTooShort,
    WaitTooLong,
    PutOff,
    CannotNow,
    Failed
};

struct CommandRefusalWords
{
    char const* code;
    char const* text;
};

inline CommandRefusalWords DescribeRefusal(CommandRefusal refusal)
{
    switch (refusal)
    {
        case CommandRefusal::None:
            return {"", ""};
        case CommandRefusal::TooSoon:
            return {"too_soon", BridgeTexts::Refusals::TOO_SOON};
        case CommandRefusal::Unavailable:
            return {"unavailable", BridgeTexts::Refusals::UNAVAILABLE};
        case CommandRefusal::NotFighting:
            return {"not_fighting", BridgeTexts::Refusals::NOT_FIGHTING};
        case CommandRefusal::NotBusy:
            return {"not_busy", BridgeTexts::Refusals::NOT_BUSY};
        case CommandRefusal::WaitTooShort:
            return {"wait_too_short", BridgeTexts::Refusals::WAIT_TOO_SHORT};
        case CommandRefusal::WaitTooLong:
            return {"wait_too_long", BridgeTexts::Refusals::WAIT_TOO_LONG};
        case CommandRefusal::PutOff:
            return {"put_off", BridgeTexts::Refusals::PUT_OFF};
        case CommandRefusal::CannotNow:
            return {"cannot_now", BridgeTexts::Refusals::CANNOT_NOW};
        case CommandRefusal::Failed:
            return {"failed", BridgeTexts::Refusals::FAILED};
    }
    return {"cannot_now", BridgeTexts::Refusals::CANNOT_NOW};
}
}  // namespace OllamaBridge

#endif
