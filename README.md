<p align="center">
  <img src="./icon.png" alt="Ollama Chat Module" title="Ollama Chat Module Icon">
</p>

# AzerothCore + Playerbots Module: mod-ollama-chat (living-azeroth fork)

This fork started from DustinHendrickson's mod-ollama-chat and no longer follows it: since LC.42 the module's own
direct path to an LLM (its API client, prompts, memory, RAG, sentiment, personalities, random and event chatter) is
gone. Bots speak through one path, the **bridge**: the module sends a bounded, game-bound request to a local bridge
process on `127.0.0.1`, and the bridge answers with a validated line (and optional typed intents). Upstream is
reference only.

> [!IMPORTANT]
> To keep Playerbots' own chatter from interfering, set in `playerbots.conf`:
> `AiPlayerbot.EnableBroadcasts = 0`, `AiPlayerbot.RandomBotTalk = 0`, `AiPlayerbot.RandomBotEmote = 0`,
> `AiPlayerbot.RandomBotSuggestDungeons = 0`, `AiPlayerbot.EnableGreet = 0`, `AiPlayerbot.GuildFeedback = 0`,
> `AiPlayerbot.RandomBotSayWithoutMaster = 0`.

## Overview

- **Bridge only.** `OllamaChat.Enable` switches the bridge path on. An enabled module without valid bridge settings
  (`OllamaChat.Bridge.Instance`, `Endpoint`, `Token`) is idle: it logs one line at config load, listens on no port,
  starts no workers and generates nothing. The wire format is `docs/bridge-channel-v1.md`.
- **Replies to people.** When a player speaks in say, yell, party, guild chat, a whisper or the General, Trade or
  LocalDefense channel, a bot answers that the line is meant for: a whisper's receiver, the bot it names, the only bot
  that hears it. For any other line the bridge's router names who of those who hear and understand it answers, if
  anybody; without its answer nobody does. Of a guild or channel the bots near the player and those the player talked
  with in the last minutes count as hearing it. The answer goes where the line was said. When the bridge fails, whoever
  was spoken to says a fixed line; a bot that got an open line only because no other heard it says nothing.
- **Embodiment.** Bots face whoever they answer, and mirror or counter emotes aimed at them (no bridge call).
- **Roleplay voice.** Race and class voices and faction attitude shape the bridge's voice instruction.

## Installation

1. AzerothCore with mod-playerbots (this fork's core: the playerbots fork). Dependencies: fmt; nlohmann/json and
   cpp-httplib are bundled.
2. Put the module under `modules/`, re-run CMake and build.
3. Copy `conf/mod_ollama_chat.conf.dist` to your server's `modules` config folder as `mod_ollama_chat.conf` and fill
   in the bridge settings. Treat that file like `worldserver.conf`: it holds the bridge token.

## Configuration Options

Every option is documented in `conf/mod_ollama_chat.conf.dist`, which is the module's real documentation surface.

## Text Commands

All commands need `SEC_ADMINISTRATOR` and also work from the console without the leading dot.

- `.ollama reload`: reloads the module's configuration (and the roleplay voices) without a restart.
- `.ollama status`: whether the bridge is configured or idle, dispatcher queue depth and workers, delivery and drop
  counters, governor state (including why replies were suppressed), and the last error. Run this first when bots go
  quiet.
- `.ollama lab logout <botName>`: lab helper; logs one bot out through the holder that owns it.
- `.ollama lab act <botName> <partnerName> <act> [<choice>]`: lab helper, console only; the bot runs one act with that
  player, a bot too, as its conversation partner.

## Conversation Control

Every bridge line has a cause the game accepted (a player's line, a fired watch, a starter), and each cause has its
own limit where it arises, so a line is not paced or scored for repetition at delivery. One ceiling stays,
`OllamaChat.RateLimit.GlobalPerMinute`: requests a minute over the whole server, asked once before the model.

Only a real player's line in say, yell, party or a whisper opens a bridge request. The bot-to-bot brake, the chain
depth `MaxChainDepth` (its rule is `src/mod-ollama-chat_bridge_chains.h`), waits for the module's router requests; no
path reaches it now.

## Roleplay Mode

Off by default (`OllamaChat.Roleplay.Enable`). Gives each race a speech register and each class a worldview, as part
of the bridge's voice instruction. `OllamaChat.Roleplay.Strictness` sets how strictly the instruction keeps a bot in
character. `OllamaChat.Roleplay.CrossFactionGibberish` stops say/yell replies across factions. Voices can be
overridden per server in the `mod_ollama_chat_voice` table.

## Body Language

- **Facing**: the bot turns toward whoever it answers, just before the line lands; skipped while moving, casting, in
  combat, in flight, on a transport or teleporting.
- **Emote reactions**: bots mirror (a wave gets a wave) or counter (a flex gets a laugh) emotes aimed at them.

## Threading Model

Worker threads do HTTP and string work only. Every read or write of a `Player`, `Channel`, `Guild`, `Group` or `Map`
happens on the world thread. Requests are built on the world thread, handed to a bounded worker pool
(`OllamaChat.WorkerThreads`) and delivered back on the world thread by a completion queue drained each tick; queue
depth is capped (`OllamaChat.MaxQueueDepth`).

## Conversation starters

A bot may speak up without anyone addressing it: mod-playerbots' starters (a quest done, a new level, a first visit,
an answer to a player's invitation, an ask to join a party) are offered to the real player who hears the bot and
kept in that player's bounded inbox (`StarterMgr`, `StarterInbox.h`; filled on the map threads). Each world tick the
module reads every player's new entries (`OllamaChat_BridgeStarters`, `mod-ollama-chat_bridge_starters.h`), and for
each picked one sends the bridge a cause turn: the starter's sentence as `input.cause`, `speechOnly`, no
`speakerGuid`. The bot says the reply in the starter's scope (say, party, a whisper to that player, yell). The
starters' cooldowns pace them; the module keeps at most `OllamaChat.StarterTurns` open at once, one per bot. A wish,
suggestion, ask or answer that cannot be said now waits up to 30 s; the other kinds are dropped after 15 s, said once
per cause, at most three a minute in one scope, and never while a person's line there waits for its answer. A cause
said aloud gathers for a second the bots that share it: two or more are one question to the router (LC28b), which names
at most one, and none or a failure is silence, for 15 s also from a bot that offers the cause later; a lone bot speaks
without a question. One scope asks at most three such questions a minute.

A bot's line that went out in say, yell or party (a reply, a starter that is no announcement, an answer to a bot) goes
to the router too, which may name one other bot to answer it (LC29c, `mod-ollama-chat_bridge_chains.h`): speech only, at
most `OllamaChat.BotConversation.MaxChainDepth` lines in a row, only while the player hears it, within the starters'
three lines a minute, and never after the player spoke. The log tells why one ended: `Bridge chain stopped: <why> (bot)`.

With `OllamaChat.Enable = 0`, no bridge selected or nobody online nothing is read.
Cause turns need the bridge's API engine (the subscription engine refuses them).

## Stored data

The direct path's tables (`mod_ollama_chat_personality`, `mod_ollama_chat_personality_templates`,
`mod_ollama_chat_history`, `mod_ollama_chat_bot_player_sentiments`, `mod_ollama_chat_memories`,
`mod_ollama_chat_relationships`) keep their SQL files and rows, but nothing reads or writes them any more.
`mod_ollama_chat_voice` (roleplay voices) is still read at startup. The persona card table is dropped by
`data/sql/characters/updates/2026_11_18_drop_persona_cards.sql`.

## License

Released under the GNU GPL v3, consistent with AzerothCore's licensing. Originally developed by Dustin Hendrickson.
