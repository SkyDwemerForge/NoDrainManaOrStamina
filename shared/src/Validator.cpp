#include "rd_shared/Validator.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <set>
#include <unordered_set>
#include <utility>
#include <vector>

#include "rd_shared/LanguagePack.h"
#include "rd_shared/Masking.h"
#include "rd_shared/Utf8.h"

namespace rd {
    namespace {
        constexpr std::array<std::string_view, 16> kReasonNames{"empty",
                                                                "too_short",
                                                                "too_long",
                                                                "placeholder_missing",
                                                                "placeholder_added",
                                                                "number_added",
                                                                "not_deletion_only",
                                                                "still_mentions_effect",
                                                                "removed_kept_effect",
                                                                "lost_rate",
                                                                "removed_unrelated",
                                                                "mirror_mismatch",
                                                                "multi_line",
                                                                "translation_failed",
                                                                "worker_error",
                                                                "timeout"};

        char Lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

        bool IsAsciiAlnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

        // Letters, digits and every non-ASCII byte (UTF-8 letters such as "à", "ç") are word
        // characters.
        bool IsWordChar(char c) { return IsAsciiAlnum(c) || static_cast<unsigned char>(c) >= 0x80; }

        bool IsClauseMark(char32_t c) {
            switch (c) {
                case ',':
                case '.':
                case ';':
                case ':':
                case '!':
                case '?':
                case 0x3001:  // 、
                case 0x3002:  // 。
                case 0xFF01:  // ！
                case 0xFF0C:  // ，
                case 0xFF0E:  // ．
                case 0xFF1A:  // ：
                case 0xFF1B:  // ；
                case 0xFF1F:  // ？
                    return true;
                default:
                    return false;
            }
        }

        std::string LowerCopy(std::string_view s) {
            std::string out(s);
            for (auto& c : out) c = Lower(c);
            return out;
        }

        // In "words" mode a keyword must start a word ("slow" matches "slows", not "snowslow").
        // In "characters" mode only an ASCII keyword glued to ASCII letters is refused.
        // Position of the first match, or npos.
        std::size_t FindAtWordStart(std::string_view lowerHay, std::string_view needle, Tokenization mode) {
            if (needle.empty()) return std::string_view::npos;
            std::size_t pos = 0;
            while ((pos = lowerHay.find(needle, pos)) != std::string_view::npos) {
                if (pos == 0) return pos;
                const char prev = lowerHay[pos - 1];
                const bool glued =
                    mode == Tokenization::Words ? IsWordChar(prev) : IsAsciiAlnum(prev) && IsAsciiAlnum(needle.front());
                if (!glued) return pos;
                ++pos;
            }
            return std::string_view::npos;
        }

        bool ContainsAtWordStart(std::string_view lowerHay, std::string_view needle, Tokenization mode) {
            return FindAtWordStart(lowerHay, needle, mode) != std::string_view::npos;
        }

        // The text of `text` where a keyword matched, as written there. In "words" mode the match
        // runs on to the end of the word ("stamina" found in "Stamina's" gives "Stamina").
        std::string MatchedText(std::string_view text, std::size_t pos, std::size_t len, Tokenization mode) {
            std::size_t end = pos + len;
            if (mode == Tokenization::Words) {
                while (end < text.size() && IsAsciiAlnum(text[end])) ++end;
                while (end < text.size() && static_cast<unsigned char>(text[end]) >= 0x80 &&
                       !IsUnicodePunct(DecodeUtf8At(text, end).first)) {
                    end += DecodeUtf8At(text, end).second;
                }
            }
            return std::string(text.substr(pos, end - pos));
        }

        // First keyword of an effect of `among` found in `text`, as written there; empty if none.
        std::string FirstKeyword(std::string_view text, ZeroSet among, const LanguagePack& lang) {
            const auto lower = LowerCopy(text);
            for (const auto e : kAllEffects) {
                if (!Has(among, e)) continue;
                for (const auto& kw : lang.Keywords(e)) {
                    if (const auto pos = FindAtWordStart(lower, kw, lang.tokenization); pos != std::string_view::npos) {
                        return MatchedText(text, pos, kw.size(), lang.tokenization);
                    }
                }
            }
            return {};
        }

        // At most kMaxDetailBytes, cut at a UTF-8 boundary and never inside a placeholder.
        std::string CapDetail(std::string s) {
            if (s.size() <= kMaxDetailBytes) return s;
            std::size_t cut = kMaxDetailBytes;
            while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
            s.resize(cut);
            if (const auto open = s.rfind('{'); open != std::string::npos && s.find('}', open) == std::string::npos) {
                s.resize(open);
            }
            while (!s.empty() && s.back() == ' ') s.pop_back();
            return s;
        }

        std::optional<Rejection> Fail(RejectReason r, std::string detail = {}) {
            return Rejection{r, CapDetail(std::move(detail))};
        }

        std::string_view Trim(std::string_view s) {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
            return s;
        }

        struct Token {
            std::string text;
            int clause;  // index of the clause the token is in (split at , . ; : ! ? and CJK marks)
            bool operator==(const Token& o) const { return text == o.text; }
        };

        // Lower-cased units with placeholders such as {A} kept as tokens of their own.
        std::vector<Token> Tokens(std::string_view masked, Tokenization mode) {
            std::vector<Token> out;
            std::string cur;
            int clause = 0;
            auto flush = [&] {
                if (!cur.empty()) out.push_back({std::exchange(cur, {}), clause});
            };
            for (std::size_t i = 0; i < masked.size();) {
                const char c = masked[i];
                if (c == '{') {
                    if (const auto close = masked.find('}', i); close != std::string_view::npos) {
                        flush();
                        out.push_back({std::string(masked.substr(i, close - i + 1)), clause});
                        i = close + 1;
                        continue;
                    }
                }
                if (mode == Tokenization::Characters && static_cast<unsigned char>(c) >= 0x80) {
                    const auto [cp, len] = DecodeUtf8At(masked, i);
                    flush();
                    if (IsUnicodePunct(cp)) {
                        if (IsClauseMark(cp)) ++clause;
                    } else {
                        out.push_back({std::string(masked.substr(i, len)), clause});
                    }
                    i += len;
                    continue;
                }
                if (IsWordChar(c)) {
                    cur += Lower(c);
                } else {
                    flush();
                    if (IsClauseMark(static_cast<unsigned char>(c))) ++clause;
                }
                ++i;
            }
            flush();
            return out;
        }

        std::vector<std::string> TokenTexts(std::string_view s, Tokenization mode) {
            std::vector<std::string> out;
            for (auto& t : Tokens(s, mode)) out.push_back(std::move(t.text));
            return out;
        }

        // Lower-cased words, placeholders removed.
        std::vector<std::string> Words(std::string_view masked, Tokenization mode) {
            if (mode == Tokenization::Characters) {
                std::vector<std::string> out;
                for (auto& t : Tokens(masked, mode)) {
                    if (!t.text.starts_with('{')) out.push_back(std::move(t.text));
                }
                return out;
            }
            std::string text(masked);
            for (const auto& ph : Placeholders(masked)) {
                for (auto p = text.find(ph); p != std::string::npos; p = text.find(ph, p)) {
                    text.replace(p, ph.size(), " ");
                }
            }
            std::vector<std::string> out;
            std::string cur;
            for (const char c : text) {
                if (IsWordChar(c)) {
                    cur += Lower(c);
                } else if (!cur.empty()) {
                    out.push_back(std::move(cur));
                    cur.clear();
                }
            }
            if (!cur.empty()) out.push_back(std::move(cur));
            return out;
        }

        bool Contains(const std::vector<std::string>& list, const std::string& t) {
            return std::ranges::find(list, t) != list.end();
        }

        // Maximal runs of original tokens that the candidate does not keep (longest common
        // subsequence alignment), cut where the original's clause changes and before a
        // connective of the language.
        std::vector<std::vector<std::string>> DeletedRuns(const std::vector<Token>& a, const std::vector<Token>& b,
                                                          const LanguagePack& lang) {
            const auto isConnective = [&](const std::string& t) { return Contains(lang.connectives, t); };
            const std::size_t n = a.size(), m = b.size();
            std::vector<std::vector<std::uint16_t>> lcs(n + 1, std::vector<std::uint16_t>(m + 1, 0));
            for (std::size_t i = n; i-- > 0;) {
                for (std::size_t j = m; j-- > 0;) {
                    lcs[i][j] = a[i] == b[j] ? static_cast<std::uint16_t>(lcs[i + 1][j + 1] + 1)
                                             : std::max(lcs[i + 1][j], lcs[i][j + 1]);
                }
            }
            std::vector<std::vector<std::string>> runs;
            std::vector<std::string> run;
            std::size_t i = 0, j = 0;
            while (i < n) {
                // A connective that could equally be matched later is deleted with the words that
                // follow it ("Health [and Magicka] and teleports", not "Health and [Magicka and]").
                const bool deferConnective =
                    j < m && a[i] == b[j] && isConnective(a[i].text) && lcs[i + 1][j] == lcs[i][j];
                if (j < m && a[i] == b[j] && !deferConnective) {
                    if (!run.empty()) runs.push_back(std::exchange(run, {}));
                    ++i;
                    ++j;
                } else if (j < m && lcs[i][j + 1] > lcs[i + 1][j]) {
                    ++j;  // inserted candidate word
                } else {
                    if (!run.empty() && ((i > 0 && a[i - 1].clause != a[i].clause) || isConnective(a[i].text))) {
                        runs.push_back(std::exchange(run, {}));
                    }
                    run.push_back(a[i++].text);
                }
            }
            if (!run.empty()) runs.push_back(std::move(run));
            return runs;
        }

        // True when the token is a word (or character) of a zeroed effect's keyword.
        bool IsKeywordWord(const std::string& t, ZeroSet zero, const LanguagePack& lang) {
            for (const auto e : kAllEffects) {
                if (!Has(zero, e)) continue;
                for (const auto& kw : lang.Keywords(e)) {
                    for (const auto& part : TokenTexts(kw, lang.tokenization)) {
                        if (t.starts_with(part)) return true;
                    }
                }
            }
            return false;
        }

        bool IsDamageWord(const std::string& t, const LanguagePack& lang) {
            for (const auto& w : lang.damageWords) {
                if (Contains(TokenTexts(w, lang.tokenization), t)) return true;
            }
            return false;
        }

        // Tokens back to text: spaces between words; in "characters" mode none between characters.
        std::string Join(const std::vector<std::string>& run, Tokenization mode) {
            std::string joined;
            for (const auto& t : run) {
                const bool space =
                    !joined.empty() && (mode == Tokenization::Words ||
                                        (IsAsciiAlnum(joined.back()) && !t.empty() && IsAsciiAlnum(t.front())));
                if (space) joined += ' ';
                joined += t;
            }
            return joined;
        }

        // A deleted run must name a zeroed effect and hold more than that effect's keyword
        // words. After the last keyword word, a drain or burning clause may only go on with a
        // damage word: "and Stamina in a large area" / "e Vigor por {B} segundos" also take a
        // detail of the kept damage with them. The slow clause keeps its own duration.
        bool RunIsAboutZeroed(const std::vector<std::string>& run, ZeroSet zero, const LanguagePack& lang) {
            const ZeroSet named = MentionedEffects(Join(run, lang.tokenization), zero, lang);
            if (named == 0) return false;

            bool onlyKeywords = true;
            std::size_t lastKeyword = 0;
            for (std::size_t k = 0; k < run.size(); ++k) {
                if (IsKeywordWord(run[k], zero, lang)) {
                    lastKeyword = k;
                } else {
                    onlyKeywords = false;
                }
            }
            if (onlyKeywords) return false;

            if (!Has(named, ScaledEffect::FrostSlow)) {
                for (std::size_t k = lastKeyword + 1; k < run.size(); ++k) {
                    if (!IsDamageWord(run[k], lang)) return false;
                }
            }
            return true;
        }

        bool EndsWithTerminator(std::string_view s) {
            s = Trim(s);
            if (s.ends_with("\xE3\x80\x82") || s.ends_with("\xEF\xBC\x81") || s.ends_with("\xEF\xBC\x9F")) {
                return true;  // 。！？
            }
            return !s.empty() && (s.back() == '.' || s.back() == '!' || s.back() == '?');
        }

        bool IsSubMultiset(const std::multiset<std::string>& sub, const std::multiset<std::string>& super) {
            for (auto it = sub.begin(); it != sub.end(); it = sub.upper_bound(*it)) {
                if (sub.count(*it) > super.count(*it)) return false;
            }
            return true;
        }
    }

    std::string_view ToString(RejectReason r) noexcept {
        const auto i = static_cast<std::size_t>(r);
        return i < kReasonNames.size() ? kReasonNames[i] : std::string_view{"worker_error"};
    }

    std::optional<RejectReason> RejectReasonFromString(std::string_view s) noexcept {
        for (std::size_t i = 0; i < kReasonNames.size(); ++i) {
            if (kReasonNames[i] == s) return static_cast<RejectReason>(i);
        }
        return std::nullopt;
    }

    ZeroSet MentionedEffects(std::string_view text, ZeroSet among, const LanguagePack& lang) {
        const auto lower = LowerCopy(text);
        ZeroSet out = 0;
        for (const auto e : kAllEffects) {
            if (!Has(among, e)) continue;
            for (const auto& kw : lang.Keywords(e)) {
                if (ContainsAtWordStart(lower, kw, lang.tokenization)) {
                    out |= Bit(e);
                    break;
                }
            }
        }
        return out;
    }

    std::optional<Rejection> Check(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                   std::optional<std::string_view> englishRewrite, ZeroSet zero,
                                   const LanguagePack& lang) {
        const auto orig = Trim(maskedOriginal);
        const auto cand = Trim(maskedCandidate);

        // (1) length
        if (cand.empty()) return Fail(RejectReason::empty);
        if (cand.size() * 10 < orig.size() * 4) return Fail(RejectReason::too_short);
        if (cand.size() > orig.size()) return Fail(RejectReason::too_long);

        // (2) placeholders: a subset of the original's, and at least one if it had any
        const auto origPh = Placeholders(orig);
        const auto candPh = Placeholders(cand);
        if (!IsSubMultiset(candPh, origPh)) {
            for (const auto& ph : candPh) {
                if (candPh.count(ph) > origPh.count(ph)) return Fail(RejectReason::placeholder_added, ph);
            }
            return Fail(RejectReason::placeholder_added);
        }
        if (!origPh.empty() && candPh.empty()) return Fail(RejectReason::placeholder_missing, *origPh.begin());

        // (3) every number must come from a placeholder
        for (std::size_t i = 0; i < cand.size(); ++i) {
            if (cand[i] < '0' || cand[i] > '9') continue;
            std::size_t end = i;
            while (end < cand.size() && ((cand[end] >= '0' && cand[end] <= '9') ||
                                         ((cand[end] == '.' || cand[end] == ',') && end + 1 < cand.size() &&
                                          cand[end + 1] >= '0' && cand[end + 1] <= '9'))) {
                ++end;
            }
            return Fail(RejectReason::number_added, std::string(cand.substr(i, end - i)));
        }

        // (4) deletion only: >= 90% of the candidate's words occur in the original
        const auto origWords = Words(orig, lang.tokenization);
        const std::unordered_set<std::string> origSet(origWords.begin(), origWords.end());
        const auto candWords = Words(cand, lang.tokenization);
        if (!candWords.empty()) {
            std::size_t known = 0;
            for (const auto& w : candWords) {
                if (origSet.contains(w)) ++known;
            }
            if (known * 10 < candWords.size() * 9) {
                std::vector<std::string> added;
                for (const auto& w : candWords) {
                    if (added.size() < 5 && !origSet.contains(w) && !Contains(added, w)) added.push_back(w);
                }
                std::string detail;
                for (const auto& w : added) detail += (detail.empty() ? "" : ", ") + w;
                return Fail(RejectReason::not_deletion_only, std::move(detail));
            }
        }

        // (5) the zeroed effects are no longer mentioned (the English rewrite on the round trip,
        // else the candidate with its own language's keywords)
        if (englishRewrite) {
            if (MentionedEffects(*englishRewrite, zero, lang) != 0) {
                return Fail(RejectReason::still_mentions_effect, FirstKeyword(*englishRewrite, zero, lang));
            }
        } else if (MentionedEffects(cand, zero, lang) != 0) {
            return Fail(RejectReason::still_mentions_effect, FirstKeyword(cand, zero, lang));
        }

        // (5b-5d) nothing else was removed (direct path only; the round trip checks the English
        // pair first and the mirror afterwards)
        if (!englishRewrite) {
            ZeroSet all = 0;
            for (const auto e : kAllEffects) all |= Bit(e);
            const auto kept = MentionedEffects(orig, Minus(all, zero), lang);
            if (const auto lostKept = Minus(kept, MentionedEffects(cand, kept, lang)); lostKept != 0) {
                return Fail(RejectReason::removed_kept_effect, FirstKeyword(orig, lostKept, lang));
            }
            const auto& rate = lang.ratePhrase;
            if (!rate.empty()) {
                const auto lowerOrig = LowerCopy(orig);
                const auto at = FindAtWordStart(lowerOrig, rate, lang.tokenization);
                if (at != std::string_view::npos && !ContainsAtWordStart(LowerCopy(cand), rate, lang.tokenization)) {
                    return Fail(RejectReason::lost_rate, std::string(orig.substr(at, rate.size())));
                }
            }
            for (const auto& run :
                 DeletedRuns(Tokens(orig, lang.tokenization), Tokens(cand, lang.tokenization), lang)) {
                if (!RunIsAboutZeroed(run, zero, lang)) {
                    return Fail(RejectReason::removed_unrelated, Join(run, lang.tokenization));
                }
            }
        }

        // (6) one line; ends like the original does
        if (cand.find_first_of("\r\n") != std::string_view::npos) return Fail(RejectReason::multi_line);
        if (EndsWithTerminator(orig) && !EndsWithTerminator(cand)) return Fail(RejectReason::multi_line);

        return std::nullopt;
    }

    std::optional<RejectReason> Validate(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                         std::optional<std::string_view> englishRewrite, ZeroSet zero,
                                         const LanguagePack& lang) {
        if (const auto r = Check(maskedOriginal, maskedCandidate, englishRewrite, zero, lang)) return r->reason;
        return std::nullopt;
    }

    std::optional<Rejection> CheckMirror(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                         std::string_view maskedEnglish, std::string_view maskedEnglishRewrite) {
        auto removedShare = [](std::string_view before, std::string_view after) {
            const auto b = static_cast<double>(Trim(before).size());
            const auto a = static_cast<double>(Trim(after).size());
            return b <= 0.0 ? 0.0 : std::max(0.0, 1.0 - a / b);
        };
        const double en = removedShare(maskedEnglish, maskedEnglishRewrite);
        const double orig = removedShare(maskedOriginal, maskedCandidate);
        if (Trim(maskedOriginal) == Trim(maskedCandidate)) return Fail(RejectReason::mirror_mismatch);
        if (orig < en * 0.5 || orig > en * 1.5 + 0.10) return Fail(RejectReason::mirror_mismatch);
        return std::nullopt;
    }

    std::optional<Rejection> CheckRoundTrip(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                            std::string_view maskedEnglish, std::string_view maskedEnglishRewrite,
                                            ZeroSet zero, const LanguagePack& english, const LanguagePack* own) {
        if (auto r = Check(maskedOriginal, maskedCandidate, maskedEnglishRewrite, zero, english)) return r;
        if (own) {
            if (auto r = Check(maskedOriginal, maskedCandidate, std::nullopt, zero, *own)) return r;
        }
        return CheckMirror(maskedOriginal, maskedCandidate, maskedEnglish, maskedEnglishRewrite);
    }

    std::optional<RejectReason> ValidateMirror(std::string_view maskedOriginal, std::string_view maskedCandidate,
                                               std::string_view maskedEnglish, std::string_view maskedEnglishRewrite) {
        if (const auto r = CheckMirror(maskedOriginal, maskedCandidate, maskedEnglish, maskedEnglishRewrite)) {
            return r->reason;
        }
        return std::nullopt;
    }
}
