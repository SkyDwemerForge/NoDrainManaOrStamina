#include "Pipeline.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <map>

#include "rd_shared/Masking.h"
#include "rd_shared/Validator.h"
#include "rd_shared/ZeroSet.h"

namespace rdw {
    namespace {
        using rd::proto::Path;
        using rd::proto::Status;
        using rd::proto::VariantResult;
        using Clock = std::chrono::steady_clock;

        std::int64_t MsSince(Clock::time_point t0) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        }

        VariantResult Rejected(rd::RejectReason r, std::int64_t ms = 0) {
            VariantResult v;
            v.status = Status::rejected;
            v.reason = r;
            v.ms = ms;
            return v;
        }

        bool HasDigit(std::string_view s) { return s.find_first_of("0123456789") != std::string_view::npos; }
    }

    Pipeline::Pipeline(LlamaEngine& engine, const rd::LanguagePacks& packs, const LogFn& log, PipelineOptions options,
                       std::function<void()> onAttempt)
        : engine_(engine),
          packs_(packs),
          log_(log),
          options_(options),
          onAttempt_(std::move(onAttempt)),
          translate_(TranslatePrompt()),
          apply_(ApplyPrompt()) {
        options_.maxRetries = std::clamp(options_.maxRetries, 0, kMaxRetries);
        for (const auto& pack : packs.All()) {
            auto prompt = RewritePrompt(pack);
            if (!engine.Fits(prompt)) {
                log(LogLevel::error, "language pack " + pack.file + " (" + pack.id + ") ignored: its prompt needs " +
                                         std::to_string(engine.PrefixTokens(prompt)) + " tokens, the context holds " +
                                         std::to_string(engine.ContextSize()) +
                                         " with room for one description; shorten its examples. Texts in this "
                                         "language use the translation round trip.");
                continue;
            }
            rewrite_.emplace(pack.id, std::move(prompt));
        }
        ready_ = rewrite_.contains(rd::kEnglishId) && engine.Fits(translate_) && engine.Fits(apply_);
    }

    bool Pipeline::Preload() {
        std::vector<ChatPrompt> order;
        if (const auto it = rewrite_.find(rd::kEnglishId); it != rewrite_.end()) order.push_back(it->second);
        order.push_back(translate_);
        order.push_back(apply_);
        for (const auto& pack : packs_.All()) {
            const auto it = rewrite_.find(pack.id);
            if (pack.id != rd::kEnglishId && it != rewrite_.end()) order.push_back(it->second);
        }
        return engine_.Preload(order);
    }

    std::optional<std::string> Pipeline::Ask(const ChatPrompt& prompt, const std::string& request, int maxNew) {
        auto answer = engine_.Generate(prompt, request, maxNew);
        if (onAttempt_) onAttempt_();
        return answer;
    }

    std::optional<rd::Rejection> Pipeline::Checked(VariantRun& run, const char* step, const char* kind,
                                                   const std::string& candidate, const CheckFn& check) {
        auto rejection = check(candidate);
        if (rejection) run.rejected.push_back(candidate);
        run.history.push_back({run.path, step, kind, candidate, rejection});
        if (log_) {
            log_(LogLevel::debug, "attempt " + *run.key + " " + std::string(rd::proto::ToString(run.path)) + " " +
                                      step + " " + kind + " " + std::to_string(1 + run.retriesUsed) + ": " +
                                      (rejection ? std::string(rd::ToString(rejection->reason)) : "accepted"));
        }
        return rejection;
    }

    std::optional<std::string> Pipeline::RetryLoop(VariantRun& run, const char* step, const ChatPrompt& prompt,
                                                   const std::string& request, int maxNew, const CheckFn& check,
                                                   const rd::FeedbackWording& wording, StepFailure& failure) {
        while (run.retriesLeft > 0 && failure.candidate) {
            if (!rd::IsCorrectable(failure.rejection.reason)) {
                ++skips_.notCorrectable;
                return std::nullopt;
            }
            const std::array<Turn, 3> conversation{{{"user", request},
                                                    {"assistant", *failure.candidate},
                                                    {"user", rd::FeedbackMessage(wording, failure.rejection)}}};
            if (!engine_.FitsConversation(prompt, conversation, maxNew, true)) {
                ++skips_.noRoom;
                return std::nullopt;
            }
            auto answer = engine_.Generate(prompt, conversation, maxNew, true);
            if (onAttempt_) onAttempt_();
            if (!answer) {
                ++skips_.generationFailed;
                return std::nullopt;
            }
            // Greedy decoding would give the same answer again.
            if (std::ranges::find(run.rejected, *answer) != run.rejected.end()) {
                ++skips_.repeated;
                return std::nullopt;
            }
            --run.retriesLeft;
            ++run.retriesUsed;
            const auto rejection = Checked(run, step, "retry", *answer, check);
            if (!rejection) return answer;
            failure = {*rejection, *answer};
        }
        return std::nullopt;
    }

    std::optional<std::string> Pipeline::RewriteStep(VariantRun& run, PathContext& ctx, rd::ZeroSet z, rd::ZeroSet need,
                                                     StepFailure& failure) {
        const auto& lang = *ctx.lang;
        const CheckFn check = [&](const std::string& c) { return rd::Check(ctx.work, c, std::nullopt, z, lang); };

        // Combinations first build on an accepted rewrite of a smaller set, so the model removes
        // one effect at a time; the result is still checked against the whole text. These tries
        // are part of the first attempt.
        for (auto it = ctx.chain.rbegin(); it != ctx.chain.rend(); ++it) {
            const rd::ZeroSet base = it->first;
            if (base == 0 || base == need || (base & need) != base) continue;
            const auto chained = Ask(*ctx.prompt, lang.RewriteRequest(rd::Minus(need, base), it->second),
                                     engine_.CountTokens(it->second) + 8);
            if (chained && !Checked(run, "rewrite", "chained", *chained, check)) return chained;
        }

        const std::string request = lang.RewriteRequest(need, ctx.work);
        const int maxNew = engine_.CountTokens(ctx.work) + 8;
        const auto first = Ask(*ctx.prompt, request, maxNew);
        if (!first) {
            failure = {{rd::RejectReason::worker_error, {}}, std::nullopt};
            return std::nullopt;
        }
        const auto rejection = Checked(run, "rewrite", "first", *first, check);
        if (!rejection) return first;
        failure = {*rejection, *first};
        return RetryLoop(run, "rewrite", *ctx.prompt, request, maxNew, check, rd::FeedbackFor(lang), failure);
    }

    VariantResult Pipeline::RunPath(PathContext& ctx, const rd::Masked& masked, rd::ZeroSet z, rd::ZeroSet need,
                                    const std::string& key) {
        VariantRun run;
        run.key = &key;
        run.path = ctx.path;
        run.retriesLeft = options_.maxRetries;  // shared by the steps of the path

        VariantResult v;
        StepFailure failure;
        const auto rewrite = RewriteStep(run, ctx, z, need, failure);
        if (!rewrite) {
            v = Rejected(failure.rejection.reason);
            v.candidate = failure.candidate;
        } else if (ctx.path == Path::direct) {
            if (auto text = rd::Unmask(*rewrite, masked.values)) {
                ctx.chain[need] = *rewrite;
                v.status = Status::accepted;
                v.text = std::move(*text);
            } else {
                v = Rejected(rd::RejectReason::placeholder_added);
            }
        } else {
            ctx.chain[need] = *rewrite;
            // Mirror the English deletion in the original language. Its check: the English
            // rewrite has no zeroed keyword, the edit passes the direct check of its own pack when
            // there is one, and it deletes about the same share.
            const CheckFn check = [&](const std::string& edited) {
                return rd::CheckRoundTrip(masked.text, edited, ctx.work, *rewrite, z, *ctx.lang, ctx.originalPack);
            };
            const std::string request =
                "Original: " + masked.text + "\nEnglish: " + ctx.work + "\nEdited English: " + *rewrite;
            const int maxNew = engine_.CountTokens(masked.text) + 8;
            std::optional<std::string> edited = Ask(apply_, request, maxNew);
            if (!edited) {
                v = Rejected(rd::RejectReason::translation_failed);
            } else {
                if (auto rejection = Checked(run, "apply", "first", *edited, check)) {
                    StepFailure applyFailure{*rejection, *edited};
                    edited =
                        RetryLoop(run, "apply", apply_, request, maxNew, check, rd::BuiltInFeedback(), applyFailure);
                    if (!edited) {
                        v = Rejected(applyFailure.rejection.reason);
                        v.candidate = applyFailure.candidate;
                    }
                }
                if (edited) {
                    if (auto text = rd::Unmask(*edited, masked.values)) {
                        v.status = Status::accepted;
                        v.text = std::move(*text);
                        v.englishRewrite = rd::Unmask(*rewrite, masked.values);
                    } else {
                        v = Rejected(rd::RejectReason::placeholder_added);
                    }
                }
            }
        }
        v.path = ctx.path;
        v.attempts = 1 + run.retriesUsed;
        v.history = std::move(run.history);
        return v;
    }

    rd::proto::ResultMsg Pipeline::Process(const rd::proto::JobMsg& job) {
        rd::proto::ResultMsg result;
        result.id = job.id;

        // Variants requested, in generation order (singletons first).
        rd::ZeroSet all = 0;
        std::map<rd::ZeroSet, std::string> keys;
        for (const auto& key : job.variants) {
            if (const auto z = rd::Parse(key)) {
                all |= *z;
                keys.emplace(*z, key);
            }
        }
        std::vector<rd::ZeroSet> order;
        for (const auto z : rd::NonEmptySubsets(all)) {
            if (keys.contains(z)) order.push_back(z);
        }

        const auto masked = rd::Mask(job.text);
        const rd::LanguagePack& english = *packs_.English();

        // Round trip: the text translated to English, masked with the original's placeholders.
        // Translated at most once per job, when a variant first needs it.
        std::optional<PathContext> roundTrip;
        bool translationTried = false;
        auto RoundTrip = [&]() -> PathContext* {
            if (roundTrip) return &*roundTrip;
            if (translationTried) return nullptr;
            translationTried = true;
            std::optional<std::string> translated;
            if (job.english) {
                auto cached = rd::MaskLike(*job.english, masked.values);
                if (rd::Placeholders(cached) == rd::Placeholders(masked.text)) translated = std::move(cached);
            }
            if (!translated) {
                const int budget = engine_.CountTokens(masked.text) * 2 + 16;
                translated = Ask(translate_, masked.text, budget);
                // Translation must keep every placeholder once and add no number.
                if (translated && (rd::Placeholders(*translated) != rd::Placeholders(masked.text) ||
                                   HasDigit(*translated) || translated->empty())) {
                    translated.reset();
                }
                if (translated) result.english = rd::Unmask(*translated, masked.values);
            }
            if (!translated) return nullptr;
            roundTrip = PathContext{Path::round_trip,       &english, &rewrite_.find(english.id)->second,
                                    std::move(*translated), 0,        {}};
            roundTrip->mentioned = rd::MentionedEffects(roundTrip->work, all, english);
            // Same rule as the plugin's revalidation: any loaded pack of the text's language.
            roundTrip->originalPack = packs_.Find(job.language);
            return &*roundTrip;
        };

        // Direct path: a language with a pack is edited in place with its own prompt and rules.
        // Other languages take the round trip through English from the start.
        std::optional<PathContext> direct;
        if (Direct(job.language)) {
            const auto* own = packs_.Find(job.language);
            direct = PathContext{Path::direct, own, &rewrite_.find(own->id)->second, masked.text, 0, {}};
            direct->mentioned = rd::MentionedEffects(masked.text, all, *own);
        } else {
            const auto t0 = Clock::now();
            if (!RoundTrip()) {
                for (const auto z : order) {
                    auto v = Rejected(rd::RejectReason::translation_failed, MsSince(t0));
                    v.path = Path::round_trip;
                    v.attempts = 1;
                    result.variants.emplace(keys[z], std::move(v));
                }
                return result;
            }
        }
        PathContext& primary = direct ? *direct : *roundTrip;

        std::map<rd::ZeroSet, VariantResult> done;
        for (const auto z : order) {
            const auto t0 = Clock::now();
            const rd::ZeroSet need = static_cast<rd::ZeroSet>(primary.mentioned & z);
            VariantResult v;

            if (need == 0) {
                // Keyword pre-check: the text never mentions these effects (no model call).
                v.status = Status::unchanged;
            } else if (need != z && done.contains(need)) {
                // Only one of the variant's effects is mentioned: same result as that singleton.
                v = done[need];
                v.ms = 0;
            } else {
                v = RunPath(primary, masked, z, need, keys[z]);
                // Second path: the round trip, when its translation mentions the same effects
                // (else its check would not cover what the direct path had to remove).
                if (v.status == Status::rejected && direct && options_.fallback) {
                    if (auto* rt = RoundTrip(); rt && (rt->mentioned & z) == need) {
                        auto second = RunPath(*rt, masked, z, need, keys[z]);
                        second.previous = rd::proto::PathOutcome{Path::direct, v.attempts.value_or(1),
                                                                 v.reason.value_or(rd::RejectReason::worker_error)};
                        second.history.insert(second.history.begin(), v.history.begin(), v.history.end());
                        v = std::move(second);
                    }
                }
                v.ms = MsSince(t0);
            }

            done[z] = v;
            result.variants.emplace(keys[z], std::move(v));
        }
        return result;
    }
}
