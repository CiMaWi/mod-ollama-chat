// What ClientText does to a bot's line (LC.71): no word changes; only what the client cannot draw goes.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "mod-ollama-chat_response.h"

namespace
{
int g_checks = 0;

void Check(std::string const& input, std::string const& expected, std::string const& what)
{
    ++g_checks;
    std::string const got = ClientText(input);
    if (got != expected)
    {
        std::printf("FAIL: %s: got '%s'\n", what.c_str(), got.c_str());
        std::exit(1);
    }
}

void Unchanged(std::string const& line) { Check(line, line, line); }
}  // namespace

int main()
{
    Unchanged("yes/no");
    Unchanged("and/or");
    Unchanged("the server poured ale");
    Unchanged("a patch of moss");
    Unchanged("He said \"run\" and I ran.");
    // Accented Latin letters stay (e acute, n tilde, o umlaut).
    Unchanged(
        "\xC3\x89lan, ma\xC3\xB1"
        "ana, K\xC3\xB6nig");

    Check("\xE2\x80\x98one\xE2\x80\x99 \xE2\x80\x9Ctwo\xE2\x80\x9D", "'one' \"two\"", "curly quotes become plain");
    Check("wait\xE2\x80\x93no\xE2\x80\x94stop", "wait-no-stop", "long dashes become plain");
    Check("a well\xE2\x80\x91known road", "a well-known road", "a non-breaking hyphen becomes a plain one");
    Check("3\xE2\x80\x92" "5", "3-5", "a figure dash becomes plain");
    Check("ten\xE2\x80\x89gold", "ten gold", "a thin space stays a space");
    Check("\xE2\x80\x9Eso\xE2\x80\x9D", "\"so\"", "a low opening quote becomes plain");
    Check("well\xE2\x80\xA6", "well...", "the ellipsis becomes three dots");
    Check("Hail \xF0\x9F\x8D\xBA friend,\r\nwell met", "Hail friend, well met", "an emoji and a line break go");
    Check("\xF0\x9F\x8D\xBA \xF0\x9F\x98\x80", "", "only emoji gives empty text");

    std::printf("PASS %d client text checks\n", g_checks);
    return 0;
}
