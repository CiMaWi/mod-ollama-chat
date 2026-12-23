#ifndef MOD_OLLAMA_CHAT_ROLEPLAY_H
#define MOD_OLLAMA_CHAT_ROLEPLAY_H

class Player;

// True when the two players could not understand each other in-game and
// roleplay mode is configured to respect that.
bool Roleplay_IsLanguageBarrier(Player* speaker, Player* listener);

#endif // MOD_OLLAMA_CHAT_ROLEPLAY_H
