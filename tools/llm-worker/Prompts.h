#pragma once

// Prompts (research.md R4/R5). The rewrite prompt of each language comes from its language pack
// (shared/languages/*.json, contracts/language-pack.md); the two round-trip prompts below serve
// every language without a pack. All text is masked: game values appear only as placeholders
// {A}, {B}, ... Bump kPromptVersion whenever anything here or in the way prompts are built
// changes; the language packs' hash is appended to it, so editing a pack also regenerates every
// cached rewrite. The built-in feedback sentences of the retries (BuiltInFeedback() in
// shared/src/LanguagePack.cpp) are part of the prompts too: changing them also requires a bump.

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "rd_shared/LanguagePack.h"

namespace rdw {

    inline constexpr std::string_view kPromptVersion = "2026-12-18.8";

    struct ShotView {
        std::string_view user;
        std::string_view assistant;
    };

    struct Shot {
        std::string user;
        std::string assistant;
    };

    // System prompt and few-shot turns; `key` names the prompt for the engine's prefix cache.
    struct ChatPrompt {
        std::string key;
        std::string system;
        std::vector<Shot> shots;
    };

    // ---- translate_to_en: description in another language -> English ----

    inline constexpr std::string_view kTranslateSystem =
        "You translate spell descriptions from the game Skyrim into English. Keep every placeholder such as {A} "
        "exactly as written, each one exactly once. Use the usual English game terms (Health, Magicka, Stamina). "
        "Answer with the English translation only, on one line.";

    inline constexpr std::array<ShotView, 3> kTranslateShots{{
        {"Um feitiço que causa {A} pontos de dano de gelo por segundo à Vida e ao Vigor.",
         "A spell that does {A} points of frost damage per second to Health and Stamina."},
        {"Um raio que causa {A} pontos de dano elétrico à Vida e metade disso à Magia.",
         "A lightning bolt that does {A} points of shock damage to Health and half that to Magicka."},
        {"Uma explosão de fogo que causa {A} pontos de dano num raio de {B} pés. Alvos em chamas sofrem dano "
         "adicional.",
         "A fiery explosion that does {A} points of damage in a {B} foot radius. Targets on fire take extra "
         "damage."},
    }};

    // ---- apply_to_original: mirror an English deletion in the original language ----

    inline constexpr std::string_view kApplySystem =
        "You edit spell descriptions from the game Skyrim written in any language. The user gives the original "
        "description, its English translation and an edited English version where some words were deleted. "
        "Delete from the original description the words that correspond to the deleted English words, and "
        "nothing else. Keep every other word of the original exactly as written, in the original language, and "
        "keep every placeholder such as {A}. Only fix the grammar the deletion breaks. Answer with the edited "
        "original description only, on one line.";

    inline constexpr std::array<ShotView, 2> kApplyShots{{
        {"Original: Um feitiço que causa {A} pontos de dano de gelo por segundo à Vida e ao Vigor.\n"
         "English: A spell that does {A} points of frost damage per second to Health and Stamina.\n"
         "Edited English: A spell that does {A} points of frost damage per second to Health.",
         "Um feitiço que causa {A} pontos de dano de gelo por segundo à Vida."},
        {"Original: Uma explosão de fogo que causa {A} pontos de dano num raio de {B} pés. Alvos em chamas sofrem "
         "dano adicional.\n"
         "English: A fiery explosion that does {A} points of damage in a {B} foot radius. Targets on fire take "
         "extra damage.\n"
         "Edited English: A fiery explosion that does {A} points of damage in a {B} foot radius.",
         "Uma explosão de fogo que causa {A} pontos de dano num raio de {B} pés."},
    }};

    // One line, no line breaks (GBNF).
    inline constexpr std::string_view kSingleLineGrammar = R"(root ::= [^\r\n]+)";

    template <std::size_t N>
    ChatPrompt MakePrompt(std::string key, std::string_view system, const std::array<ShotView, N>& shots) {
        ChatPrompt p{std::move(key), std::string(system), {}};
        for (const auto& s : shots) p.shots.push_back({std::string(s.user), std::string(s.assistant)});
        return p;
    }

    inline ChatPrompt TranslatePrompt() { return MakePrompt("translate_to_en", kTranslateSystem, kTranslateShots); }

    inline ChatPrompt ApplyPrompt() { return MakePrompt("apply_to_original", kApplySystem, kApplyShots); }

    // Deletes the clauses of the listed effects from a description in the pack's language.
    inline ChatPrompt RewritePrompt(const rd::LanguagePack& pack) {
        ChatPrompt p{"rewrite:" + pack.id, pack.system, {}};
        for (const auto& e : pack.examples) p.shots.push_back({pack.RewriteRequest(e.remove, e.description), e.answer});
        return p;
    }
}
