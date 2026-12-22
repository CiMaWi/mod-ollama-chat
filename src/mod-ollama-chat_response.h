#ifndef MOD_OLLAMA_CHAT_RESPONSE_H
#define MOD_OLLAMA_CHAT_RESPONSE_H

#include <string>

// A bot says the line the model wrote (LC.71): no word is changed here; the hub's guard judges a reply. This only
// makes the text one the 3.3.5 client can show: smart punctuation folds to ASCII, symbols and emoji it cannot draw
// are dropped (accented Latin letters stay), and line breaks and runs of space become single spaces. Returns an
// empty string when nothing is left.
std::string ClientText(std::string const& text);

#endif // MOD_OLLAMA_CHAT_RESPONSE_H
