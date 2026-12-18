#pragma once

// Language packs (spec FR-006, contracts/language-pack.md): one JSON file per language under
// SKSE/Plugins/RemoveDrains/languages/ holds everything that differs between languages: how to
// recognize a text, how to split it into words, the terms of each effect the validator looks for,
// and the rewrite prompt with its examples. Read by the plugin (detection, validation of cached
// rewrites) and by the worker (prompts, validation). Pure data and functions; never throws.

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rd_shared/Validator.h"
#include "rd_shared/ZeroSet.h"

namespace rd {

    // How a text is cut into the units the validator compares.
    enum class Tokenization {
        Words,       // runs of letters and digits separated by spaces and punctuation
        Characters,  // every non-ASCII letter is a unit of its own (Chinese, Japanese); ASCII runs stay words
    };

    struct LanguageExample {
        ZeroSet remove{0};
        std::string description;  // masked: values appear as {A}, {B}, ...
        std::string answer;
    };

    // Sentences that tell the model why its answer was rejected, for a retry
    // (specs/002-validator-feedback-retry/contracts/language-pack-feedback.md). Each template may
    // hold "{detail}" once; it is replaced by the check's detail.
    struct FeedbackWording {
        std::string retry;                            // appended to every message
        std::map<RejectReason, std::string> reasons;  // one template per correctable reason
    };

    struct LanguagePack {
        std::string id;    // the cache's language name; the game's sLanguage value (upper case)
        std::string name;  // for logs
        std::string file;  // file name it was read from

        // Recognition: share of words found in `detectWords`, or share of letters in
        // `detectScript` ("Han", "Kana", "Hangul", "Cyrillic", "Greek"), at least `minShare`.
        std::vector<std::string> detectWords;
        std::string detectScript;
        double minShare{0.2};

        Tokenization tokenization{Tokenization::Words};

        // Validation. Keywords are lower case, matched at the start of a word (Words) or anywhere
        // (Characters), in kAllEffects order.
        std::array<std::vector<std::string>, 4> keywords;
        std::string ratePhrase;                // "per second"; empty = no lost_rate check
        std::vector<std::string> connectives;  // a deleted run is cut before these ("and")
        std::vector<std::string> damageWords;  // may follow a drain keyword in a deleted run

        // Rewrite prompt.
        std::string system;
        std::string removeLabel;       // "Remove:"
        std::string descriptionLabel;  // "Description:"
        std::string effectSeparator{"; "};
        std::array<std::string, 4> effectPhrases;  // kAllEffects order
        std::vector<LanguageExample> examples;

        // Optional retry feedback in the pack's language; absent = built-in English.
        std::optional<FeedbackWording> feedback;

        [[nodiscard]] const std::vector<std::string>& Keywords(ScaledEffect e) const noexcept;

        // "Remove: Stamina damage\nDescription: <text>", the user turn of the rewrite prompt.
        [[nodiscard]] std::string RewriteRequest(ZeroSet remove, std::string_view maskedText) const;
    };

    // The reasons a pack's `feedback` must cover: every reason the direct-path check can give.
    std::span<const RejectReason> FeedbackReasons() noexcept;

    // True for a reason a retry can fix: the FeedbackReasons() and mirror_mismatch. False for
    // translation_failed, worker_error and timeout, which have no answer to correct.
    bool IsCorrectable(RejectReason r) noexcept;

    // Built-in English sentences, used by packs without `feedback` and always on the round trip's
    // apply step (it holds mirror_mismatch too). Changing them requires a kPromptVersion bump.
    const FeedbackWording& BuiltInFeedback();

    // The pack's wording, or the built-in one.
    const FeedbackWording& FeedbackFor(const LanguagePack& pack);

    // The reason's template with "{detail}" replaced once (the detail is inserted as is and never
    // scanned again), then " " and the retry sentence. A reason the wording lacks uses the
    // built-in template.
    std::string FeedbackMessage(const FeedbackWording& wording, const Rejection& rejection);

    // Parses one file. On failure returns nullopt and sets `error`.
    std::optional<LanguagePack> ParseLanguagePack(std::string_view json, std::string& error);

    // English is the pivot of the round trip: texts in a language with no pack are translated to
    // English, rewritten with the English pack and checked with it.
    inline constexpr std::string_view kEnglishId = "ENGLISH";

    class LanguagePacks {
    public:
        struct LoadReport {
            std::vector<std::string> errors;    // a file that was skipped, and why
            std::vector<std::string> warnings;  // a pack that loaded but has a doubtful example
        };

        // Every *.json in `dir`, in file-name order. A file that does not parse, or repeats an id,
        // is skipped and reported. The English pack is placed first.
        static LanguagePacks LoadDirectory(const std::filesystem::path& dir, LoadReport& report);

        // Adds a parsed pack; `content` is the file's text, for Hash(). False if the id exists.
        bool Add(LanguagePack pack, std::string_view content);

        [[nodiscard]] const LanguagePack* Find(std::string_view id) const noexcept;
        [[nodiscard]] const LanguagePack* English() const noexcept { return Find(kEnglishId); }
        [[nodiscard]] const std::vector<LanguagePack>& All() const noexcept { return packs_; }
        [[nodiscard]] bool Empty() const noexcept { return packs_.empty(); }

        // Id of the pack that recognizes the text best (largest share at or above its minShare;
        // English wins ties). A text with no words reads as English. Empty when no pack matches.
        [[nodiscard]] std::string Detect(std::string_view text) const;

        // FNV-1a over every pack's id and file content, in id order: part of the prompt version,
        // so editing a pack regenerates the cached rewrites.
        [[nodiscard]] std::uint64_t Hash() const noexcept;

    private:
        std::vector<LanguagePack> packs_;
        std::vector<std::string> contents_;
    };

    // Checks every example of the pack with the validator; one message per example that fails.
    std::vector<std::string> CheckExamples(const LanguagePack& pack);

    // Prompt version the worker announces and the cache stores: the compiled prompts' version
    // plus the hash of the language packs. An empty base stays empty (not compared).
    std::string EffectivePromptVersion(std::string_view base, const LanguagePacks& packs);
}
