#include "mod-ollama-chat_response.h"

#include <cstdint>

namespace
{
    inline bool IsSpace(unsigned char c)
    {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    }

    // Decode one UTF-8 sequence at position i. Advances i past it.
    // Returns the codepoint, or 0xFFFD for malformed input (advancing by 1).
    uint32_t DecodeUtf8(std::string const& s, size_t& i, size_t& seqLen)
    {
        unsigned char c = static_cast<unsigned char>(s[i]);
        seqLen = 1;

        if (c <= 0x7F)
        {
            ++i;
            return c;
        }

        auto cont = [&](size_t off) -> bool
        {
            return i + off < s.size() &&
                   (static_cast<unsigned char>(s[i + off]) & 0xC0) == 0x80;
        };

        if ((c & 0xE0) == 0xC0 && cont(1))
        {
            uint32_t cp = ((c & 0x1Fu) << 6) |
                          (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            i += 2;
            seqLen = 2;
            return cp;
        }
        if ((c & 0xF0) == 0xE0 && cont(1) && cont(2))
        {
            uint32_t cp = ((c & 0x0Fu) << 12) |
                          ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                          (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            i += 3;
            seqLen = 3;
            return cp;
        }
        if ((c & 0xF8) == 0xF0 && cont(1) && cont(2) && cont(3))
        {
            uint32_t cp = ((c & 0x07u) << 18) |
                          ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                          ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                          (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            i += 4;
            seqLen = 4;
            return cp;
        }

        ++i;
        return 0xFFFD;
    }

    void AppendUtf8(std::string& out, uint32_t cp)
    {
        if (cp <= 0x7F)
        {
            out.push_back(static_cast<char>(cp));
        }
        else if (cp <= 0x7FF)
        {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else if (cp <= 0xFFFF)
        {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        // Anything above the BMP is decoration we drop anyway.
    }

    std::string CollapseWhitespace(std::string const& text)
    {
        std::string out;
        out.reserve(text.size());

        bool pendingSpace = false;
        for (char ch : text)
        {
            if (IsSpace(static_cast<unsigned char>(ch)))
            {
                pendingSpace = !out.empty();
                continue;
            }
            if (pendingSpace)
            {
                out.push_back(' ');
                pendingSpace = false;
            }
            out.push_back(ch);
        }

        return out;
    }

    std::string StripDecorativeUnicode(std::string const& text)
    {
        std::string out;
        out.reserve(text.size());

        size_t i = 0;
        while (i < text.size())
        {
            size_t seqLen = 1;
            uint32_t cp = DecodeUtf8(text, i, seqLen);
            // The width of a space is nothing the client draws
            if ((cp >= 0x2000 && cp <= 0x200A) || cp == 0x3000)
                cp = 0x00A0;

            // Fold smart punctuation the model likes to emit down to ASCII.
            switch (cp)
            {
                case 0x2018: case 0x2019: case 0x201A: case 0x201B:
                    out.push_back('\'');
                    continue;
                case 0x201C: case 0x201D: case 0x201E: case 0x201F:
                    out.push_back('"');
                    continue;
                case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212:
                    out.push_back('-');
                    continue;
                case 0x2026:
                    out.append("...");
                    continue;
                case 0x00A0: case 0x202F:
                    out.push_back(' ');
                    continue;
                default:
                    break;
            }

            if (cp == 0xFFFD)
                continue;

            // Keep ASCII and the Latin-1 / Latin Extended-A range so accented
            // names survive; drop arrows, dingbats, emoji and CJK.
            if (cp <= 0x7F || (cp >= 0xA0 && cp <= 0x24F))
            {
                AppendUtf8(out, cp);
                continue;
            }

            // Everything else is decoration the 3.3.5 client renders as boxes.
        }

        return out;
    }
}

std::string ClientText(std::string const& text)
{
    // Dropped symbols leave double spaces behind, so the spaces are collapsed afterwards.
    return CollapseWhitespace(StripDecorativeUnicode(text));
}
