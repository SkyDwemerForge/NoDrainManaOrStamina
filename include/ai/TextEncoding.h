#pragma once

// Game strings are raw bytes: UTF-8 for most English data, the Windows ANSI code page for many
// translations. The cache and the worker always use UTF-8.

#include <string>
#include <string_view>

namespace RDDM_AI {

    // UTF-8 copy of a game string. `legacy` is set when the input was not valid UTF-8 and was
    // converted from the ANSI code page.
    std::string GameToUtf8(std::string_view raw, bool& legacy);

    // Back to the game's encoding: unchanged when !legacy, else UTF-8 -> ANSI code page.
    std::string Utf8ToGame(std::string_view utf8, bool legacy);
}
