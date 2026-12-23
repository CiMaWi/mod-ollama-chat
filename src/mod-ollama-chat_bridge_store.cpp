#include <cstdint>

#include "BotPastMgr.h"
#include "BotRecordMgr.h"
#include "CharacterCache.h"
#include "ObjectGuid.h"
#include "PlayerbotAIConfig.h"
#include "RandomPlayerbotMgr.h"
#include "mod-ollama-chat_bridge_channel.h"
#include "mod-ollama-chat_dispatch.h"

namespace
{
// LC20b: the store packet's world: copies of playerbots' in-memory past and record, writes through BotPastMgr (its
// own lock and an asynchronous write). World thread (WorldChannel::Update); no call queries the database.
class BridgeStoreWorld final : public OllamaBridge::StoreWorld
{
public:
    bool Known(uint64_t botGuid) override
    {
        // By its account: IsRandomBot is false for a bot that is offline, and a circle or an event has such bots
        ObjectGuid const guid(botGuid);
        uint32 const account = guid.IsPlayer() ? sCharacterCache->GetCharacterAccountIdByGuid(guid) : 0;
        return account && (sPlayerbotAIConfig.IsInRandomAccountList(account) ||
                           sRandomPlayerbotMgr.IsAddclassBot(guid.GetCounter()));
    }

    uint32_t SharedId(uint64_t botGuid, uint8_t ordinal) override
    {
        for (PastRules::Statement const& statement :
             BotPastMgr::Instance().Statements(ObjectGuid(botGuid).GetCounter()))
            if (statement.Ordinal == ordinal)
                return statement.SharedId;
        return 0;
    }

    bool InEvent(uint64_t botGuid, uint32_t eventId) override
    {
        for (RecordRules::Row const& row : BotRecordMgr::Instance().Rows(ObjectGuid(botGuid).GetCounter()))
            if (row.EventId == eventId)
                return true;
        return false;
    }

    // The same edit on a copy of what the bot holds.
    PastRules::Refusal Check(OllamaBridge::StoreOp op, uint32_t eventId, OllamaBridge::StoreRow const& row) override
    {
        uint32 const counter = ObjectGuid(row.botGuid).GetCounter();
        if (op == OllamaBridge::StoreOp::ColourSet)
        {
            std::optional<uint8_t> score;
            for (RecordRules::Row const& held : BotRecordMgr::Instance().Rows(counter))
                if (held.EventId == eventId)
                    score = held.Score;
            std::vector<PastRules::Colour> colours = BotPastMgr::Instance().Colours(counter);
            return PastRules::SetColour(colours, {eventId, row.text, row.version}, score);
        }
        std::vector<PastRules::Statement> statements = BotPastMgr::Instance().Statements(counter);
        return op == OllamaBridge::StoreOp::BackgroundRevise
                   ? PastRules::Revise(statements, row.ordinal, row.version, row.text)
                   : PastRules::Set(statements, {row.ordinal, row.text, row.version, row.sharedId, row.source});
    }

    PastRules::Refusal Apply(OllamaBridge::StoreOp op, uint32_t eventId, OllamaBridge::StoreRow const& row) override
    {
        uint32 const counter = ObjectGuid(row.botGuid).GetCounter();
        auto& past = BotPastMgr::Instance();
        switch (op)
        {
            case OllamaBridge::StoreOp::BackgroundSet:
                return past.SetStatement(counter, {row.ordinal, row.text, row.version, row.sharedId, row.source});
            case OllamaBridge::StoreOp::BackgroundRevise:
                return past.Revise(counter, row.ordinal, row.version, row.text);
            case OllamaBridge::StoreOp::ColourSet:
                return past.SetColour(counter, {eventId, row.text, row.version});
        }
        return PastRules::Refusal::Missing;
    }
};
}  // namespace

OllamaBridge::StoreWorld& OllamaChat_BridgeStoreWorld()
{
    static BridgeStoreWorld store;
    return store;
}
