// Selftest stand-in for the core's ObjectMgr.h: the languages the module's units look up, with the core's values.
#ifndef OLLAMA_SELFTEST_OBJECT_MGR_H
#define OLLAMA_SELFTEST_OBJECT_MGR_H

#include <cstdint>

#include "SharedDefines.h"

struct LanguageDesc
{
    Language lang_id;
    uint32_t spell_id;
    uint32_t skill_id;
};

inline LanguageDesc const* GetLanguageDescByID(uint32_t lang)
{
    static LanguageDesc const languages[] = {
        {LANG_UNIVERSAL, 0, 0}, {LANG_ORCISH, 669, 109}, {LANG_DWARVISH, 672, 111}, {LANG_COMMON, 668, 98}};
    for (LanguageDesc const& language : languages)
        if (static_cast<uint32_t>(language.lang_id) == lang)
            return &language;
    return nullptr;
}

#endif  // OLLAMA_SELFTEST_OBJECT_MGR_H
