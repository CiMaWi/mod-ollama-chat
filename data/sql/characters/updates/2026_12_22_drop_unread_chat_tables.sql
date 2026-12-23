-- consolidation 3 CN11d: the direct path's and the roleplay voices' tables. No code reads or writes them since the
-- bridge is the only path (living-conversation LC.42) and no data in them is kept (LC.52).
DROP TABLE IF EXISTS `mod_ollama_chat_bot_player_sentiments`;
DROP TABLE IF EXISTS `mod_ollama_chat_history`;
DROP TABLE IF EXISTS `mod_ollama_chat_memories`;
DROP TABLE IF EXISTS `mod_ollama_chat_personality`;
DROP TABLE IF EXISTS `mod_ollama_chat_personality_templates`;
DROP TABLE IF EXISTS `mod_ollama_chat_relationships`;
DROP TABLE IF EXISTS `mod_ollama_chat_voice`;
