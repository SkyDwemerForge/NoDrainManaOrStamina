#pragma once

// One job: mask, (translate), keyword pre-check, rewrite, (apply to original), validate.
// A text whose language has a pack is edited directly with that pack's prompt and rules; any
// other language takes the round trip through English (spec FR-006).
//
// A rejected answer is asked again in the same chat, with one feedback sentence built from the
// check's reason and the words involved (specs/002-validator-feedback-retry). The check is
// unchanged and stays the only judge. A text whose language has a pack and whose direct path
// ends rejected then tries the round trip before giving up.

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "LlamaEngine.h"
#include "rd_shared/LanguagePack.h"
#include "rd_shared/Masking.h"
#include "rd_shared/Protocol.h"

namespace rdw {

    // Feedback retries per path at most (research R4): three checked answers per path.
    inline constexpr int kMaxRetries = 2;

    struct PipelineOptions {
        int maxRetries{kMaxRetries};  // clamped to 0..kMaxRetries
        bool fallback{true};          // direct path rejected -> try the round trip
    };

    // Why a retry was not made (eval report "retriesSkipped").
    struct RetrySkips {
        std::size_t repeated{0};          // the answer equals an earlier rejected one of the variant's path
        std::size_t noRoom{0};            // the retry conversation does not fit
        std::size_t notCorrectable{0};    // the reason has no answer to correct
        std::size_t generationFailed{0};  // the model returned nothing
    };

    class Pipeline {
    public:
        // `engine` must be loaded; `packs` must outlive the pipeline. A pack whose prompt does not
        // fit the context size is left out with an error log: its language takes the round
        // trip, like a language without a pack. `onAttempt` is called after every model answer
        // (the worker sends "progress" from it).
        Pipeline(LlamaEngine& engine, const rd::LanguagePacks& packs, const LogFn& log, PipelineOptions options = {},
                 std::function<void()> onAttempt = {});

        // False when the English pack is missing or its prompt, or a round-trip prompt, does not
        // fit: nothing can be rewritten.
        [[nodiscard]] bool Ready() const noexcept { return ready_; }

        // Evaluates the prompts in the order jobs usually need them: the English rewrite, the
        // two round-trip prompts, then the other languages.
        bool Preload();

        // True when texts in this language are edited directly with its pack.
        [[nodiscard]] bool Direct(std::string_view language) const { return rewrite_.contains(language); }

        rd::proto::ResultMsg Process(const rd::proto::JobMsg& job);

        [[nodiscard]] const PipelineOptions& Options() const noexcept { return options_; }
        [[nodiscard]] const RetrySkips& Skips() const noexcept { return skips_; }

    private:
        // The text one path works on.
        struct PathContext {
            rd::proto::Path path{rd::proto::Path::direct};
            const rd::LanguagePack* lang{nullptr};     // own pack (direct) or English (round trip)
            const ChatPrompt* prompt{nullptr};         // that pack's rewrite prompt
            std::string work;                          // masked text the deletion is asked on
            rd::ZeroSet mentioned{0};                  // effects `work` mentions
            std::map<rd::ZeroSet, std::string> chain;  // accepted masked rewrites of `work`, by set
            // Round trip of a text whose language has a pack: the apply step's edit must also pass
            // that pack's direct check.
            const rd::LanguagePack* originalPack{nullptr};
        };

        // One variant on one path.
        struct VariantRun {
            const std::string* key{nullptr};
            rd::proto::Path path{rd::proto::Path::direct};
            int retriesLeft{0};
            int retriesUsed{0};
            std::vector<std::string> rejected;  // every answer rejected on this path
            std::vector<rd::proto::Attempt> history;
        };

        using CheckFn = std::function<std::optional<rd::Rejection>(const std::string&)>;

        // The last answer of a step that did not pass.
        struct StepFailure {
            rd::Rejection rejection;
            std::optional<std::string> candidate;
        };

        // A model call; calls onAttempt afterwards.
        std::optional<std::string> Ask(const ChatPrompt& prompt, const std::string& request, int maxNew);

        // Checks one answer and records it in the run's history.
        std::optional<rd::Rejection> Checked(VariantRun& run, const char* step, const char* kind,
                                             const std::string& candidate, const CheckFn& check);

        // While the last answer is rejected and retries are left, asks again in the same chat:
        // [request, last rejected answer, feedback]. Returns the accepted answer, or nullopt with
        // `failure` updated to the last rejection.
        std::optional<std::string> RetryLoop(VariantRun& run, const char* step, const ChatPrompt& prompt,
                                             const std::string& request, int maxNew, const CheckFn& check,
                                             const rd::FeedbackWording& wording, StepFailure& failure);

        // Rewrite step: chained tries on accepted smaller sets (part of the first attempt), the
        // plain request, then retries. Returns the accepted masked rewrite of `ctx.work`.
        std::optional<std::string> RewriteStep(VariantRun& run, PathContext& ctx, rd::ZeroSet z, rd::ZeroSet need,
                                               StepFailure& failure);

        // The whole path for one variant: the rewrite and, on the round trip, the apply step.
        rd::proto::VariantResult RunPath(PathContext& ctx, const rd::Masked& masked, rd::ZeroSet z, rd::ZeroSet need,
                                         const std::string& key);

        LlamaEngine& engine_;
        const rd::LanguagePacks& packs_;
        LogFn log_;
        PipelineOptions options_;
        std::function<void()> onAttempt_;
        std::map<std::string, ChatPrompt, std::less<>> rewrite_;  // usable packs, by language id
        ChatPrompt translate_;
        ChatPrompt apply_;
        bool ready_{false};
        RetrySkips skips_;
    };
}
