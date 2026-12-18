#include "rd_shared/LanguagePack.h"

#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <numeric>
#include <sstream>

#include "rd_shared/Hash.h"
#include "rd_shared/Utf8.h"
#include "rd_shared/Validator.h"

namespace rd {
    namespace {
        using nlohmann::json;

        constexpr int kSchemaVersion = 1;

        std::string LowerAscii(std::string s) {
            for (auto& c : s) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
            return s;
        }

        std::optional<std::size_t> EffectIndex(std::string_view name) {
            for (std::size_t i = 0; i < kAllEffects.size(); ++i) {
                if (Name(kAllEffects[i]) == name) return i;
            }
            return std::nullopt;
        }

        // Reads a required non-empty string. False (and `error` set) when missing or empty.
        bool ReadString(const json& obj, const char* key, std::string& out, std::string& error, bool required = true) {
            const auto it = obj.find(key);
            if (it == obj.end()) {
                if (!required) return true;
                error = std::string("\"") + key + "\" is missing";
                return false;
            }
            if (!it->is_string() || (required && it->get<std::string>().empty())) {
                error = std::string("\"") + key + "\" must be a non-empty string";
                return false;
            }
            out = it->get<std::string>();
            return true;
        }

        bool ReadStringList(const json& obj, const char* key, std::vector<std::string>& out, std::string& error,
                            bool required) {
            const auto it = obj.find(key);
            if (it == obj.end()) {
                if (!required) return true;
                error = std::string("\"") + key + "\" is missing";
                return false;
            }
            if (!it->is_array() || (required && it->empty())) {
                error = std::string("\"") + key + "\" must be a non-empty list of strings";
                return false;
            }
            for (const auto& v : *it) {
                if (!v.is_string() || v.get<std::string>().empty()) {
                    error = std::string("\"") + key + "\" must hold non-empty strings only";
                    return false;
                }
                out.push_back(LowerAscii(v.get<std::string>()));
            }
            return true;
        }

        // One value per effect: {"StaminaDrain": ..., "FrostSlow": ..., ...}; all four required.
        template <class Fn>
        bool ReadPerEffect(const json& obj, const char* key, std::string& error, Fn&& readOne) {
            const auto it = obj.find(key);
            if (it == obj.end() || !it->is_object()) {
                error = std::string("\"") + key + "\" must be an object with one entry per effect";
                return false;
            }
            std::array<bool, 4> seen{};
            for (const auto& [name, val] : it->items()) {
                const auto idx = EffectIndex(name);
                if (!idx) {
                    error = std::string("\"") + key + "\": unknown effect \"" + name +
                            "\" (use StaminaDrain, FrostSlow, MagickaDrain, FireBurning)";
                    return false;
                }
                if (!readOne(*idx, val)) {
                    error = std::string("\"") + key + "\"." + name + " is invalid";
                    return false;
                }
                seen[*idx] = true;
            }
            for (std::size_t i = 0; i < seen.size(); ++i) {
                if (!seen[i]) {
                    error = std::string("\"") + key + "\": " + std::string(Name(kAllEffects[i])) + " is missing";
                    return false;
                }
            }
            return true;
        }

        bool IsAsciiLetter(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

        // Share of words (two or more letters; placeholders <mag> and {A} skipped; digits split
        // words) found in `list`, as (matches, words).
        std::pair<std::size_t, std::size_t> WordShare(std::string_view text, const std::vector<std::string>& list) {
            std::size_t words = 0;
            std::size_t matches = 0;
            std::string cur;
            auto flush = [&] {
                if (cur.size() >= 2) {
                    ++words;
                    if (std::ranges::find(list, cur) != list.end()) ++matches;
                }
                cur.clear();
            };
            for (std::size_t i = 0; i < text.size(); ++i) {
                const char c = text[i];
                if (c == '<' || c == '{') {
                    const char close = c == '<' ? '>' : '}';
                    if (const auto end = text.find(close, i); end != std::string_view::npos) {
                        flush();
                        i = end;
                        continue;
                    }
                }
                const auto u = static_cast<unsigned char>(c);
                if (IsAsciiLetter(u) || u >= 0x80) {
                    cur += (u >= 'A' && u <= 'Z') ? static_cast<char>(u - 'A' + 'a') : c;
                } else {
                    flush();
                }
            }
            flush();
            return {matches, words};
        }

        bool InScript(char32_t c, std::string_view script) {
            if (script == "Han") {
                return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF) || (c >= 0xF900 && c <= 0xFAFF) ||
                       (c >= 0x20000 && c <= 0x2FFFF);
            }
            if (script == "Kana") return (c >= 0x3040 && c <= 0x30FF) || (c >= 0x31F0 && c <= 0x31FF);
            if (script == "Hangul") {
                return (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F);
            }
            if (script == "Cyrillic") return c >= 0x0400 && c <= 0x052F;
            if (script == "Greek") return c >= 0x0370 && c <= 0x03FF;
            return false;
        }

        bool KnownScript(std::string_view s) {
            return s == "Han" || s == "Kana" || s == "Hangul" || s == "Cyrillic" || s == "Greek";
        }

        // Share of letters (ASCII letters and non-ASCII code points other than punctuation;
        // placeholders skipped) that belong to `script`, as (in script, letters).
        std::pair<std::size_t, std::size_t> ScriptShare(std::string_view text, std::string_view script) {
            std::size_t letters = 0;
            std::size_t in = 0;
            for (std::size_t i = 0; i < text.size();) {
                const char c = text[i];
                if (c == '<' || c == '{') {
                    const char close = c == '<' ? '>' : '}';
                    if (const auto end = text.find(close, i); end != std::string_view::npos) {
                        i = end + 1;
                        continue;
                    }
                }
                const auto [cp, len] = DecodeUtf8At(text, i);
                i += len;
                if (cp < 0x80) {
                    if (IsAsciiLetter(static_cast<unsigned char>(cp))) ++letters;
                    continue;
                }
                if (IsUnicodePunct(cp)) continue;
                ++letters;
                if (InScript(cp, script)) ++in;
            }
            return {in, letters};
        }

        // The optional "feedback" object (contracts/language-pack-feedback.md): all or nothing.
        bool ReadFeedback(const json& j, std::optional<FeedbackWording>& out, std::string& error) {
            const auto fb = j.find("feedback");
            if (fb == j.end()) return true;
            if (!fb->is_object()) {
                error = "\"feedback\" must be an object";
                return false;
            }
            FeedbackWording w;
            const auto retry = fb->find("retry");
            if (retry == fb->end() || !retry->is_string() || retry->get<std::string>().empty()) {
                error = "\"feedback.retry\" must be a non-empty string";
                return false;
            }
            w.retry = retry->get<std::string>();
            const auto reasons = fb->find("reasons");
            if (reasons == fb->end() || !reasons->is_object()) {
                error = "\"feedback.reasons\" must be an object";
                return false;
            }
            for (const auto& [key, val] : reasons->items()) {
                const auto where = "\"feedback.reasons." + key + "\"";
                const auto reason = RejectReasonFromString(key);
                if (!reason || std::ranges::find(FeedbackReasons(), *reason) == FeedbackReasons().end()) {
                    error = where + ": unknown reason";
                    return false;
                }
                if (!val.is_string() || val.get<std::string>().empty()) {
                    error = where + " must be a non-empty string";
                    return false;
                }
                const auto text = val.get<std::string>();
                constexpr std::string_view kSlot = "{detail}";
                const auto first = text.find(kSlot);
                const bool noDetail = *reason == RejectReason::too_long || *reason == RejectReason::too_short ||
                                      *reason == RejectReason::empty || *reason == RejectReason::multi_line;
                if (noDetail && first != std::string::npos) {
                    error = where + " must not contain \"{detail}\" (this reason has no detail)";
                    return false;
                }
                if (first != std::string::npos && text.find(kSlot, first + 1) != std::string::npos) {
                    error = where + ": \"{detail}\" may appear only once";
                    return false;
                }
                w.reasons.emplace(*reason, text);
            }
            for (const auto r : FeedbackReasons()) {
                if (!w.reasons.contains(r)) {
                    error = "\"feedback.reasons." + std::string(ToString(r)) + "\" is missing";
                    return false;
                }
            }
            out = std::move(w);
            return true;
        }

        std::string ReadFile(const std::filesystem::path& p) {
            std::ifstream in(p, std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            return ss.str();
        }
    }

    std::span<const RejectReason> FeedbackReasons() noexcept {
        static constexpr std::array<RejectReason, 12> kReasons{RejectReason::empty,
                                                               RejectReason::too_short,
                                                               RejectReason::too_long,
                                                               RejectReason::placeholder_missing,
                                                               RejectReason::placeholder_added,
                                                               RejectReason::number_added,
                                                               RejectReason::not_deletion_only,
                                                               RejectReason::still_mentions_effect,
                                                               RejectReason::removed_kept_effect,
                                                               RejectReason::lost_rate,
                                                               RejectReason::removed_unrelated,
                                                               RejectReason::multi_line};
        return kReasons;
    }

    bool IsCorrectable(RejectReason r) noexcept {
        return r == RejectReason::mirror_mismatch || std::ranges::find(FeedbackReasons(), r) != FeedbackReasons().end();
    }

    const FeedbackWording& BuiltInFeedback() {
        static const FeedbackWording kWording{
            "Write the corrected description only.",
            {
                {RejectReason::still_mentions_effect, "Your answer still mentions \"{detail}\". Remove that part."},
                {RejectReason::removed_kept_effect, "You removed \"{detail}\", which must stay."},
                {RejectReason::lost_rate, "You lost \"{detail}\". Keep it."},
                {RejectReason::removed_unrelated,
                 "You deleted \"{detail}\", which is unrelated to the removed effect. Keep it."},
                {RejectReason::not_deletion_only, "You added words: {detail}. Only delete words."},
                {RejectReason::number_added, "You added the number {detail}."},
                {RejectReason::placeholder_missing, "You dropped {detail}. Keep every marker like {A}."},
                {RejectReason::placeholder_added, "You created {detail}. Use only the markers of the original."},
                {RejectReason::too_long, "Your answer is longer than the original. Only delete words."},
                {RejectReason::too_short, "You deleted too much. Remove only the part about the effect."},
                {RejectReason::empty, "Your answer was empty."},
                {RejectReason::multi_line, "Answer in one line that ends like the original."},
                {RejectReason::mirror_mismatch, "Delete the same part the English edit deleted, nothing more."},
            }};
        return kWording;
    }

    const FeedbackWording& FeedbackFor(const LanguagePack& pack) {
        return pack.feedback ? *pack.feedback : BuiltInFeedback();
    }

    std::string FeedbackMessage(const FeedbackWording& wording, const Rejection& rejection) {
        auto it = wording.reasons.find(rejection.reason);
        const FeedbackWording* source = &wording;
        if (it == wording.reasons.end()) {
            source = &BuiltInFeedback();
            it = source->reasons.find(rejection.reason);
        }
        std::string out;
        if (it != source->reasons.end()) {
            const std::string& tmpl = it->second;
            constexpr std::string_view kSlot = "{detail}";
            if (const auto at = tmpl.find(kSlot); at != std::string::npos) {
                out = tmpl.substr(0, at) + rejection.detail + tmpl.substr(at + kSlot.size());
            } else {
                out = tmpl;
            }
        }
        const auto& retry = wording.retry.empty() ? BuiltInFeedback().retry : wording.retry;
        if (!out.empty()) out += ' ';
        out += retry;
        return out;
    }

    const std::vector<std::string>& LanguagePack::Keywords(ScaledEffect e) const noexcept {
        for (std::size_t i = 0; i < kAllEffects.size(); ++i) {
            if (kAllEffects[i] == e) return keywords[i];
        }
        return keywords[0];
    }

    std::string LanguagePack::RewriteRequest(ZeroSet remove, std::string_view maskedText) const {
        std::string effects;
        for (std::size_t i = 0; i < kAllEffects.size(); ++i) {
            if (!Has(remove, kAllEffects[i])) continue;
            if (!effects.empty()) effects += effectSeparator;
            effects += effectPhrases[i];
        }
        std::string out = removeLabel;
        out += ' ';
        out += effects;
        out += '\n';
        out += descriptionLabel;
        out += ' ';
        out += maskedText;
        return out;
    }

    std::optional<LanguagePack> ParseLanguagePack(std::string_view text, std::string& error) {
        try {
            const json j = json::parse(text, nullptr, false);
            if (j.is_discarded() || !j.is_object()) {
                error = "not valid JSON";
                return std::nullopt;
            }
            if (j.value("schemaVersion", 0) != kSchemaVersion) {
                error = "\"schemaVersion\" must be 1";
                return std::nullopt;
            }

            LanguagePack p;
            if (!ReadString(j, "id", p.id, error)) return std::nullopt;
            for (auto& c : p.id) {
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            }
            p.name = j.value("name", p.id);

            // detect
            const auto det = j.find("detect");
            if (det == j.end() || !det->is_object()) {
                error = "\"detect\" must be an object";
                return std::nullopt;
            }
            if (!ReadStringList(*det, "words", p.detectWords, error, false)) return std::nullopt;
            if (!ReadString(*det, "script", p.detectScript, error, false)) return std::nullopt;
            if (p.detectWords.empty() == p.detectScript.empty()) {
                error = "\"detect\" needs either \"words\" or \"script\"";
                return std::nullopt;
            }
            if (!p.detectScript.empty() && !KnownScript(p.detectScript)) {
                error = "\"detect\".script must be Han, Kana, Hangul, Cyrillic or Greek";
                return std::nullopt;
            }
            if (const auto ms = det->find("minShare"); ms != det->end()) {
                if (!ms->is_number() || ms->get<double>() <= 0.0 || ms->get<double>() > 1.0) {
                    error = "\"detect\".minShare must be a number in (0, 1]";
                    return std::nullopt;
                }
                p.minShare = ms->get<double>();
            }

            // tokenize
            const auto tok = j.value("tokenize", std::string{"words"});
            if (tok == "words") {
                p.tokenization = Tokenization::Words;
            } else if (tok == "characters") {
                p.tokenization = Tokenization::Characters;
            } else {
                error = "\"tokenize\" must be \"words\" or \"characters\"";
                return std::nullopt;
            }

            // validation
            const auto val = j.find("validation");
            if (val == j.end() || !val->is_object()) {
                error = "\"validation\" must be an object";
                return std::nullopt;
            }
            std::string inner;
            if (!ReadPerEffect(*val, "keywords", error, [&](std::size_t i, const json& v) {
                    json wrap{{"k", v}};
                    return ReadStringList(wrap, "k", p.keywords[i], inner, true);
                })) {
                return std::nullopt;
            }
            if (!ReadString(*val, "ratePhrase", p.ratePhrase, error, false)) return std::nullopt;
            p.ratePhrase = LowerAscii(p.ratePhrase);
            if (!ReadStringList(*val, "connectives", p.connectives, error, false)) return std::nullopt;
            if (!ReadStringList(*val, "damageWords", p.damageWords, error, false)) return std::nullopt;

            // prompt
            const auto pr = j.find("prompt");
            if (pr == j.end() || !pr->is_object()) {
                error = "\"prompt\" must be an object";
                return std::nullopt;
            }
            if (!ReadString(*pr, "system", p.system, error)) return std::nullopt;
            if (!ReadString(*pr, "removeLabel", p.removeLabel, error)) return std::nullopt;
            if (!ReadString(*pr, "descriptionLabel", p.descriptionLabel, error)) return std::nullopt;
            if (const auto sep = pr->find("effectSeparator"); sep != pr->end()) {
                if (!sep->is_string() || sep->get<std::string>().empty()) {
                    error = "\"effectSeparator\" must be a non-empty string";
                    return std::nullopt;
                }
                p.effectSeparator = sep->get<std::string>();
            }
            if (!ReadPerEffect(*pr, "effects", error, [&](std::size_t i, const json& v) {
                    if (!v.is_string() || v.get<std::string>().empty()) return false;
                    p.effectPhrases[i] = v.get<std::string>();
                    return true;
                })) {
                return std::nullopt;
            }
            const auto ex = pr->find("examples");
            if (ex == pr->end() || !ex->is_array() || ex->empty()) {
                error = "\"examples\" must be a non-empty list";
                return std::nullopt;
            }
            for (std::size_t n = 0; n < ex->size(); ++n) {
                const auto& e = (*ex)[n];
                const auto where = "example " + std::to_string(n + 1) + ": ";
                if (!e.is_object()) {
                    error = where + "must be an object";
                    return std::nullopt;
                }
                LanguageExample le;
                const auto rem = e.find("remove");
                if (rem == e.end() || !rem->is_array() || rem->empty()) {
                    error = where + "\"remove\" must list one or more effects";
                    return std::nullopt;
                }
                for (const auto& r : *rem) {
                    const auto idx = r.is_string() ? EffectIndex(r.get<std::string>()) : std::nullopt;
                    if (!idx) {
                        error = where + "\"remove\" holds an unknown effect";
                        return std::nullopt;
                    }
                    le.remove |= Bit(kAllEffects[*idx]);
                }
                if (!ReadString(e, "description", le.description, error) ||
                    !ReadString(e, "answer", le.answer, error)) {
                    error = where + error;
                    return std::nullopt;
                }
                p.examples.push_back(std::move(le));
            }
            if (!ReadFeedback(j, p.feedback, error)) return std::nullopt;
            return p;
        } catch (const std::exception& ex) {
            error = ex.what();
            return std::nullopt;
        } catch (...) {
            error = "unknown error";
            return std::nullopt;
        }
    }

    LanguagePacks LanguagePacks::LoadDirectory(const std::filesystem::path& dir, LoadReport& report) {
        LanguagePacks out;
        try {
            std::error_code ec;
            std::vector<std::filesystem::path> files;
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                auto ext = entry.path().extension().string();
                if (LowerAscii(ext) == ".json") files.push_back(entry.path());
            }
            std::ranges::sort(files);
            for (const auto& f : files) {
                const auto name = f.filename().string();
                const auto content = ReadFile(f);
                std::string error;
                auto pack = ParseLanguagePack(content, error);
                if (!pack) {
                    report.errors.push_back(name + ": " + error);
                    continue;
                }
                pack->file = name;
                for (const auto& w : CheckExamples(*pack)) report.warnings.push_back(name + ": " + w);
                const auto id = pack->id;
                if (!out.Add(std::move(*pack), content)) {
                    report.errors.push_back(name + ": language id " + id + " already loaded from another file");
                }
            }
        } catch (const std::exception& ex) {
            report.errors.push_back(std::string("languages folder: ") + ex.what());
        } catch (...) {
            report.errors.push_back("languages folder could not be read");
        }
        return out;
    }

    bool LanguagePacks::Add(LanguagePack pack, std::string_view content) {
        if (Find(pack.id)) return false;
        // English first: it wins ties in Detect().
        const bool english = pack.id == kEnglishId;
        packs_.insert(english ? packs_.begin() : packs_.end(), std::move(pack));
        contents_.insert(english ? contents_.begin() : contents_.end(), std::string(content));
        return true;
    }

    const LanguagePack* LanguagePacks::Find(std::string_view id) const noexcept {
        for (const auto& p : packs_) {
            if (p.id == id) return &p;
        }
        return nullptr;
    }

    std::string LanguagePacks::Detect(std::string_view text) const {
        static const std::vector<std::string> kNone;
        if (WordShare(text, kNone).second == 0) return std::string(kEnglishId);

        const LanguagePack* best = nullptr;
        double bestShare = -1.0;
        for (const auto& p : packs_) {
            const auto [hits, total] =
                p.detectScript.empty() ? WordShare(text, p.detectWords) : ScriptShare(text, p.detectScript);
            if (total == 0) continue;
            const double share = static_cast<double>(hits) / static_cast<double>(total);
            if (share + 1e-9 < p.minShare) continue;
            if (share > bestShare) {
                best = &p;
                bestShare = share;
            }
        }
        return best ? best->id : std::string{};
    }

    std::uint64_t LanguagePacks::Hash() const noexcept {
        std::vector<std::size_t> order(packs_.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::ranges::sort(order, [&](std::size_t a, std::size_t b) { return packs_[a].id < packs_[b].id; });
        std::string all;
        for (const auto i : order) {
            all += packs_[i].id;
            all += '\n';
            all += contents_[i];
            all += '\n';
        }
        return Fnv1a64(all);
    }

    std::vector<std::string> CheckExamples(const LanguagePack& pack) {
        std::vector<std::string> out;
        for (std::size_t n = 0; n < pack.examples.size(); ++n) {
            const auto& e = pack.examples[n];
            const auto where = "example " + std::to_string(n + 1) + ": ";
            if (MentionedEffects(e.description, e.remove, pack) != e.remove) {
                out.push_back(where + "the description does not name every effect to remove with the pack's keywords");
                continue;
            }
            if (const auto why = Validate(e.description, e.answer, std::nullopt, e.remove, pack)) {
                out.push_back(where + "the answer fails the validator (" + std::string(ToString(*why)) + ")");
            }
        }
        return out;
    }

    std::string EffectivePromptVersion(std::string_view base, const LanguagePacks& packs) {
        if (base.empty()) return {};
        return std::string(base) + "+" + ToHex16(packs.Hash());
    }
}
