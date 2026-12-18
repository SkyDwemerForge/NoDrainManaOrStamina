#pragma once

// llama.cpp wrapper: CPU only, greedy, one-line output. The system prompt and examples of a
// prompt (its prefix) are evaluated once into one of a few KV-cache slots and reused; when a
// prompt is needed and every slot is taken, the least recently used one is replaced, so memory
// does not grow with the number of language packs.

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Prompts.h"

struct llama_model;
struct llama_context;
struct llama_sampler;
struct llama_vocab;

namespace rdw {

    enum class LogLevel { debug, info, warn, error };
    using LogFn = std::function<void(LogLevel, const std::string&)>;

    // One chat turn after the prompt's examples: "user" or "assistant".
    struct Turn {
        std::string role;
        std::string text;
    };

    class LlamaEngine {
    public:
        explicit LlamaEngine(LogFn log);
        ~LlamaEngine();
        LlamaEngine(const LlamaEngine&) = delete;
        LlamaEngine& operator=(const LlamaEngine&) = delete;

        // Loads the model and creates the context. `threads` 0 = automatic.
        bool Load(const std::filesystem::path& modelPath, int contextSize, int threads);

        // Tokens of the prompt's prefix (system and examples); 0 when the template fails.
        int PrefixTokens(const ChatPrompt& prompt) const;

        // True when the prompt's prefix leaves room for one description in the context.
        bool Fits(const ChatPrompt& prompt) const;

        // Evaluates the first kPrefixSlots prompts, in order, so the first jobs start at once.
        // Any other prompt is evaluated when first used.
        bool Preload(const std::vector<ChatPrompt>& prompts);

        // One completion for the given prompt; nullopt on any failure. The request, its answer and
        // everything generated must fit in contextSize (the first attempt; unchanged since 001).
        std::optional<std::string> Generate(const ChatPrompt& prompt, std::string_view userText, int maxNewTokens);

        // One completion after the given turns (the last one a user turn). With `retry` the turns
        // and the answer may use every KV cell the prefix slots leave free, less a margin, instead
        // of contextSize (specs/002-validator-feedback-retry research R5).
        std::optional<std::string> Generate(const ChatPrompt& prompt, std::span<const Turn> conversation,
                                            int maxNewTokens, bool retry);

        // True when Generate(prompt, conversation, maxNewTokens, retry) has room. Never logs.
        bool FitsConversation(const ChatPrompt& prompt, std::span<const Turn> conversation, int maxNewTokens,
                              bool retry) const;

        // Tokens of a text (no special tokens); used to size the output budget.
        int CountTokens(std::string_view text) const;

        [[nodiscard]] int Threads() const noexcept { return threads_; }
        [[nodiscard]] int ContextSize() const noexcept { return contextSize_; }

    private:
        struct Slot {
            std::string key;   // ChatPrompt::key; empty = free
            std::string text;  // chat-template output for system + few-shot turns
            int tokens{0};
            std::uint64_t lastUse{0};
        };

        // Slot holding the prompt's prefix, evaluating it first if needed; -1 on failure.
        int SlotFor(const ChatPrompt& prompt);
        bool EvaluatePrefix(const ChatPrompt& prompt, int slot);
        bool DecodeTokens(const std::vector<std::int32_t>& tokens, int startPos, int seq, bool lastLogits);
        std::vector<std::int32_t> Tokenize(std::string_view text, bool addSpecial) const;
        // System, examples, then `conversation`; with `addAssistant` the assistant turn is opened.
        std::optional<std::string> ApplyTemplate(const ChatPrompt& prompt, std::span<const Turn> conversation,
                                                 bool addAssistant) const;
        // Cells the work sequence may use: contextSize, or for a retry the free cells after the
        // prefix slots (with `prompt`'s prefix in place of the slot it would replace).
        int RoomFor(const ChatPrompt& prompt, int prefixTokens, bool retry) const;
        // Tokens after the prefix for this conversation; nullopt when the template fails or is not
        // prefix-stable.
        std::optional<std::vector<std::int32_t>> SuffixTokens(const ChatPrompt& prompt, const std::string& prefixText,
                                                              std::span<const Turn> conversation) const;

        LogFn log_;
        llama_model* model_{nullptr};
        llama_context* ctx_{nullptr};
        llama_sampler* sampler_{nullptr};
        const llama_vocab* vocab_{nullptr};
        std::string template_;
        int threads_{0};
        int contextSize_{0};
        static constexpr int kPrefixSlots = 4;
        std::array<Slot, kPrefixSlots> slots_{};
        std::uint64_t useCounter_{0};

        static constexpr int kWorkSeq = kPrefixSlots;  // sequence used for generation
        static constexpr int kMargin = 64;             // cells kept free
    };

    int DefaultThreads();
}
