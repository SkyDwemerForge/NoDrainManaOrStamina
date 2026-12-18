#pragma once

// Automatic check of a rewrite (spec FR-010, research.md R6). Pure functions; used by the
// worker before returning a result and by the plugin when it loads or receives one.

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "rd_shared/ZeroSet.h"

namespace rd {

    struct LanguagePack;

    enum class RejectReason {
        empty,
        too_short,
        too_long,
        placeholder_missing,
        placeholder_added,
        number_added,
        not_deletion_only,
        still_mentions_effect,
        removed_kept_effect,
        lost_rate,
        removed_unrelated,
        mirror_mismatch,
        multi_line,
        translation_failed,
        worker_error,
        timeout,
    };

    std::string_view ToString(RejectReason r) noexcept;
    std::optional<RejectReason> RejectReasonFromString(std::string_view s) noexcept;

    // Effects of `among` that the text mentions, with the keywords of `lang`.
    ZeroSet MentionedEffects(std::string_view text, ZeroSet among, const LanguagePack& lang);

    // First failing rule, or nullopt when the candidate is acceptable. Both texts are masked.
    // `englishRewrite` is the English rewrite of a translated text; when absent the candidate
    // itself is checked for keywords, and every non-zeroed effect the original mentions must
    // still be mentioned (removed_kept_effect). For translated texts that last check runs on the
    // English pair, which the worker validates first. Likewise an original that says "per second"
    // (the pack's rate phrase) keeps saying it (lost_rate): the rate belongs to the main damage,
    // not to the removed clause. And every stretch of words deleted from the original names a
    // zeroed effect and is more than that effect's keyword alone (removed_unrelated), so no
    // unrelated sentence goes and no "and"/"plus" is left dangling.
    // `lang` is the pack of the original's language on the direct path; on the round trip it is
    // the English pack, whose keywords are looked for in the English rewrite. Its tokenization,
    // keywords, rate phrase, connectives and damage words drive every rule above.
    std::optional<RejectReason> Validate(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                         std::optional<std::string_view> englishRewrite, ZeroSet zero,
                                         const LanguagePack& lang);

    // Round trip only: the edit of the original-language text must delete about as much as the
    // English edit did (between half and 1.5 times the share of characters, plus 10 points), so an
    // untouched or over-cut original is not accepted (mirror_mismatch).
    std::optional<RejectReason> ValidateMirror(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                               std::string_view maskedEnglish, std::string_view maskedEnglishRewrite);

    // A failed check with the words involved, used to tell the model what to fix on a retry
    // (specs/002-validator-feedback-retry research R2). `detail` is masked text like the inputs:
    //   still_mentions_effect  the zeroed effect's keyword found
    //   removed_kept_effect    the kept effect's keyword the original has
    //   lost_rate              the pack's rate phrase
    //   removed_unrelated      the first deleted stretch that is not about a zeroed effect
    //   not_deletion_only      up to 5 words the original does not have, comma-separated
    //   number_added           the number
    //   placeholder_missing    the first placeholder of the original, e.g. {A}
    //   placeholder_added      the first placeholder the original does not have (as many times)
    //   any other reason       empty
    // Never longer than kMaxDetailBytes, cut at a UTF-8 boundary.
    struct Rejection {
        RejectReason reason{RejectReason::worker_error};
        std::string detail;
    };

    inline constexpr std::size_t kMaxDetailBytes = 120;

    // Same rules, order and outcome as Validate / ValidateMirror: Validate(...) equals
    // Check(...)->reason, and both are nullopt for the same inputs.
    std::optional<Rejection> Check(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                   std::optional<std::string_view> englishRewrite, ZeroSet zero,
                                   const LanguagePack& lang);
    std::optional<Rejection> CheckMirror(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                         std::string_view maskedEnglish, std::string_view maskedEnglishRewrite);

    // The whole round-trip check of an edit of the original: Check with the English pack (keywords
    // on the English rewrite), then, when the original's language has a pack (`own`, a text that
    // fell back from the direct path), the direct check with that pack, so the edit itself names no
    // zeroed effect and keeps the rate and every unrelated word, then CheckMirror.
    std::optional<Rejection> CheckRoundTrip(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                            std::string_view maskedEnglish, std::string_view maskedEnglishRewrite,
                                            ZeroSet zero, const LanguagePack& english, const LanguagePack* own);
}
