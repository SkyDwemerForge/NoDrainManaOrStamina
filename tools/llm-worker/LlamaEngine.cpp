#include "LlamaEngine.h"

#include <llama.h>
// clang-format off
#include <windows.h>  // must precede psapi.h
#include <psapi.h>
// clang-format on

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace rdw {
    namespace {
        LogFn* g_llamaLog = nullptr;  // llama.cpp's log callback has no per-instance state

        void LlamaLogCallback(ggml_log_level level, const char* text, void*) {
            if (!g_llamaLog || !text) return;
            // llama.cpp is chatty at info level; only problems are forwarded.
            if (level == GGML_LOG_LEVEL_ERROR) {
                (*g_llamaLog)(LogLevel::error, std::string("llama: ") + text);
            } else if (level == GGML_LOG_LEVEL_WARN) {
                (*g_llamaLog)(LogLevel::debug, std::string("llama: ") + text);
            }
        }

        double ResidentGb() {
            PROCESS_MEMORY_COUNTERS pmc{};
            if (!::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) return 0.0;
            return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0 * 1024.0);
        }
    }

    int DefaultThreads() {
        const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
        return std::clamp(static_cast<int>(hw / 2), 1, 4);
    }

    LlamaEngine::LlamaEngine(LogFn log) : log_(std::move(log)) {
        g_llamaLog = &log_;
        llama_log_set(LlamaLogCallback, nullptr);
        llama_backend_init();
    }

    LlamaEngine::~LlamaEngine() {
        if (sampler_) llama_sampler_free(sampler_);
        if (ctx_) llama_free(ctx_);
        if (model_) llama_model_free(model_);
        llama_backend_free();
        if (g_llamaLog == &log_) g_llamaLog = nullptr;
    }

    bool LlamaEngine::Load(const std::filesystem::path& modelPath, int contextSize, int threads) {
        const auto t0 = std::chrono::steady_clock::now();
        threads_ = threads > 0 ? threads : DefaultThreads();
        contextSize_ = std::max(contextSize, 512);

        auto mp = llama_model_default_params();
        mp.n_gpu_layers = 0;  // CPU only (research.md R2)
        mp.use_mmap = true;
        const auto u8 = modelPath.u8string();
        model_ = llama_model_load_from_file(reinterpret_cast<const char*>(u8.c_str()), mp);
        if (!model_) {
            log_(LogLevel::error, "could not load the model file");
            return false;
        }
        vocab_ = llama_model_get_vocab(model_);

        if (const char* tmpl = llama_model_chat_template(model_, nullptr)) template_ = tmpl;
        if (template_.empty()) template_ = "chatml";

        // One sequence per slot holds an evaluated prefix; one more is used to generate.
        auto cp = llama_context_default_params();
        cp.n_ctx = static_cast<std::uint32_t>(contextSize_ * (kPrefixSlots + 1));
        cp.n_batch = static_cast<std::uint32_t>(contextSize_);
        cp.n_ubatch = std::min<std::uint32_t>(512, cp.n_batch);
        cp.n_seq_max = kPrefixSlots + 1;
        cp.kv_unified = true;  // prefixes are shared with the work sequence by seq_cp
        cp.swa_full = true;    // keep whole prefixes for sliding-window models
        cp.n_threads = threads_;
        cp.n_threads_batch = threads_;
        cp.no_perf = true;
        ctx_ = llama_init_from_model(model_, cp);
        if (!ctx_) {
            log_(LogLevel::error, "could not create the inference context");
            return false;
        }

        auto sp = llama_sampler_chain_default_params();
        sampler_ = llama_sampler_chain_init(sp);
        if (auto* grammar = llama_sampler_init_grammar(vocab_, kSingleLineGrammar.data(), "root")) {
            llama_sampler_chain_add(sampler_, grammar);
        } else {
            log_(LogLevel::warn, "single-line grammar rejected; relying on line filtering");
        }
        llama_sampler_chain_add(sampler_, llama_sampler_init_greedy());

        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        char msg[160];
        std::snprintf(msg, sizeof(msg), "model loaded in %.1f s, %.2f GB resident, %d threads", secs, ResidentGb(),
                      threads_);
        log_(LogLevel::info, msg);
        return true;
    }

    int LlamaEngine::PrefixTokens(const ChatPrompt& prompt) const {
        const auto text = ApplyTemplate(prompt, {}, false);
        return text ? static_cast<int>(Tokenize(*text, true).size()) : 0;
    }

    bool LlamaEngine::Fits(const ChatPrompt& prompt) const {
        const int n = PrefixTokens(prompt);
        return n > 0 && n < contextSize_ - kMargin;
    }

    bool LlamaEngine::Preload(const std::vector<ChatPrompt>& prompts) {
        const std::size_t n = std::min(prompts.size(), static_cast<std::size_t>(kPrefixSlots));
        for (std::size_t k = 0; k < n; ++k) {
            const auto t0 = std::chrono::steady_clock::now();
            if (!EvaluatePrefix(prompts[k], static_cast<int>(k))) {
                log_(LogLevel::error, "could not evaluate the prompt prefix " + prompts[k].key);
                return false;
            }
            // One line per prompt: the plugin also takes it as a sign of life while the worker
            // starts (the start deadline counts from the last message, worker-protocol.md).
            const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            char msg[160];
            std::snprintf(msg, sizeof(msg), "prompt %s ready in %.1f s (%zu/%zu)", prompts[k].key.c_str(), secs, k + 1,
                          n);
            log_(LogLevel::info, msg);
        }
        return true;
    }

    std::vector<std::int32_t> LlamaEngine::Tokenize(std::string_view text, bool addSpecial) const {
        std::vector<llama_token> out(text.size() + 16);
        int n = llama_tokenize(vocab_, text.data(), static_cast<int32_t>(text.size()), out.data(),
                               static_cast<int32_t>(out.size()), addSpecial, true);
        if (n < 0) {
            out.resize(static_cast<std::size_t>(-n));
            n = llama_tokenize(vocab_, text.data(), static_cast<int32_t>(text.size()), out.data(),
                               static_cast<int32_t>(out.size()), addSpecial, true);
        }
        out.resize(static_cast<std::size_t>(std::max(n, 0)));
        return out;
    }

    int LlamaEngine::CountTokens(std::string_view text) const {
        return vocab_ ? static_cast<int>(Tokenize(text, false).size()) : static_cast<int>(text.size() / 3);
    }

    std::optional<std::string> LlamaEngine::ApplyTemplate(const ChatPrompt& prompt, std::span<const Turn> conversation,
                                                          bool addAssistant) const {
        std::vector<llama_chat_message> msgs;
        msgs.push_back({"system", prompt.system.c_str()});
        for (const auto& shot : prompt.shots) {
            msgs.push_back({"user", shot.user.c_str()});
            msgs.push_back({"assistant", shot.assistant.c_str()});
        }
        for (const auto& turn : conversation) msgs.push_back({turn.role.c_str(), turn.text.c_str()});

        std::vector<char> buf(8192);
        int n = llama_chat_apply_template(template_.c_str(), msgs.data(), msgs.size(), addAssistant, buf.data(),
                                          static_cast<int32_t>(buf.size()));
        if (n < 0) return std::nullopt;
        if (n > static_cast<int>(buf.size())) {
            buf.resize(static_cast<std::size_t>(n));
            n = llama_chat_apply_template(template_.c_str(), msgs.data(), msgs.size(), addAssistant, buf.data(),
                                          static_cast<int32_t>(buf.size()));
            if (n < 0) return std::nullopt;
        }
        return std::string(buf.data(), static_cast<std::size_t>(n));
    }

    bool LlamaEngine::DecodeTokens(const std::vector<std::int32_t>& tokens, int startPos, int seq, bool lastLogits) {
        const int nBatch = static_cast<int>(llama_n_batch(ctx_));
        for (std::size_t off = 0; off < tokens.size(); off += static_cast<std::size_t>(nBatch)) {
            const int n =
                static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(nBatch), tokens.size() - off));
            llama_batch batch = llama_batch_init(n, 0, 1);
            batch.n_tokens = n;
            for (int i = 0; i < n; ++i) {
                batch.token[i] = tokens[off + static_cast<std::size_t>(i)];
                batch.pos[i] = startPos + static_cast<int>(off) + i;
                batch.n_seq_id[i] = 1;
                batch.seq_id[i][0] = seq;
                batch.logits[i] = 0;
            }
            const bool last = off + static_cast<std::size_t>(n) == tokens.size();
            if (last && lastLogits) batch.logits[n - 1] = 1;
            const int rc = llama_decode(ctx_, batch);
            llama_batch_free(batch);
            if (rc != 0) return false;
        }
        return true;
    }

    bool LlamaEngine::EvaluatePrefix(const ChatPrompt& prompt, int slot) {
        auto& s = slots_[static_cast<std::size_t>(slot)];
        llama_memory_seq_rm(llama_get_memory(ctx_), slot, -1, -1);
        s = Slot{};
        const auto text = ApplyTemplate(prompt, {}, false);
        if (!text) return false;
        const auto tokens = Tokenize(*text, true);
        if (tokens.empty() || static_cast<int>(tokens.size()) >= contextSize_ - kMargin) {
            log_(LogLevel::error, "prompt prefix does not fit the context size");
            return false;
        }
        if (!DecodeTokens(tokens, 0, slot, false)) {
            llama_memory_seq_rm(llama_get_memory(ctx_), slot, -1, -1);
            return false;
        }
        s.key = prompt.key;
        s.text = *text;
        s.tokens = static_cast<int>(tokens.size());
        s.lastUse = ++useCounter_;
        return true;
    }

    int LlamaEngine::SlotFor(const ChatPrompt& prompt) {
        int victim = 0;
        for (int k = 0; k < kPrefixSlots; ++k) {
            auto& s = slots_[static_cast<std::size_t>(k)];
            if (s.key == prompt.key) {
                s.lastUse = ++useCounter_;
                return k;
            }
            if (s.lastUse < slots_[static_cast<std::size_t>(victim)].lastUse) victim = k;
        }
        log_(LogLevel::debug, "evaluating prompt " + prompt.key + " into slot " + std::to_string(victim));
        return EvaluatePrefix(prompt, victim) ? victim : -1;
    }

    int LlamaEngine::RoomFor(const ChatPrompt& prompt, int prefixTokens, bool retry) const {
        if (!retry) return contextSize_ - prefixTokens;
        int used = 0;
        int victim = 0;
        bool loaded = false;
        for (int k = 0; k < kPrefixSlots; ++k) {
            const auto& s = slots_[static_cast<std::size_t>(k)];
            used += s.tokens;
            if (s.key == prompt.key) loaded = true;
            if (s.lastUse < slots_[static_cast<std::size_t>(victim)].lastUse) victim = k;
        }
        if (!loaded) used += prefixTokens - slots_[static_cast<std::size_t>(victim)].tokens;
        return contextSize_ * (kPrefixSlots + 1) - used - kMargin;
    }

    std::optional<std::vector<std::int32_t>> LlamaEngine::SuffixTokens(const ChatPrompt& prompt,
                                                                       const std::string& prefixText,
                                                                       std::span<const Turn> conversation) const {
        const auto full = ApplyTemplate(prompt, conversation, true);
        if (!full || full->compare(0, prefixText.size(), prefixText) != 0) return std::nullopt;
        return Tokenize(std::string_view(*full).substr(prefixText.size()), false);
    }

    bool LlamaEngine::FitsConversation(const ChatPrompt& prompt, std::span<const Turn> conversation, int maxNewTokens,
                                       bool retry) const {
        if (!ctx_) return false;
        const auto prefixText = ApplyTemplate(prompt, {}, false);
        if (!prefixText) return false;
        const int prefixTokens = static_cast<int>(Tokenize(*prefixText, true).size());
        const auto suffix = SuffixTokens(prompt, *prefixText, conversation);
        if (!suffix || suffix->empty()) return false;
        return static_cast<int>(suffix->size()) + maxNewTokens <= RoomFor(prompt, prefixTokens, retry);
    }

    std::optional<std::string> LlamaEngine::Generate(const ChatPrompt& prompt, std::string_view userText,
                                                     int maxNewTokens) {
        const Turn request{"user", std::string(userText)};
        return Generate(prompt, std::span<const Turn>(&request, 1), maxNewTokens, false);
    }

    std::optional<std::string> LlamaEngine::Generate(const ChatPrompt& prompt, std::span<const Turn> conversation,
                                                     int maxNewTokens, bool retry) {
        if (!ctx_) return std::nullopt;
        const int slot = SlotFor(prompt);
        if (slot < 0) return std::nullopt;
        const auto& prefix = slots_[static_cast<std::size_t>(slot)];
        const auto suffixTokens = SuffixTokens(prompt, prefix.text, conversation);
        if (!suffixTokens) {
            log_(LogLevel::error, "chat template is not prefix-stable");
            return std::nullopt;
        }
        const auto& suffix = *suffixTokens;
        if (suffix.empty()) return std::nullopt;
        if (static_cast<int>(suffix.size()) + maxNewTokens > RoomFor(prompt, prefix.tokens, retry)) {
            log_(retry ? LogLevel::debug : LogLevel::warn, retry ? "retry conversation too long for the free context"
                                                                 : "description too long for the context size");
            return std::nullopt;
        }

        auto* mem = llama_get_memory(ctx_);
        llama_memory_seq_rm(mem, kWorkSeq, -1, -1);
        llama_memory_seq_cp(mem, slot, kWorkSeq, -1, -1);
        llama_sampler_reset(sampler_);

        int pos = prefix.tokens;
        if (!DecodeTokens(suffix, pos, kWorkSeq, true)) {
            llama_memory_seq_rm(mem, kWorkSeq, -1, -1);
            return std::nullopt;
        }
        pos += static_cast<int>(suffix.size());

        std::string out;
        bool ok = true;
        for (int i = 0; i < maxNewTokens; ++i) {
            const llama_token tok = llama_sampler_sample(sampler_, ctx_, -1);
            if (llama_vocab_is_eog(vocab_, tok)) break;
            char piece[256];
            const int n = llama_token_to_piece(vocab_, tok, piece, sizeof(piece), 0, false);
            if (n < 0) {
                ok = false;
                break;
            }
            out.append(piece, static_cast<std::size_t>(n));
            if (out.find_first_of("\r\n") != std::string::npos) break;
            if (!DecodeTokens({tok}, pos++, kWorkSeq, true)) {
                ok = false;
                break;
            }
        }
        llama_memory_seq_rm(mem, kWorkSeq, -1, -1);
        if (!ok) return std::nullopt;

        if (const auto nl = out.find_first_of("\r\n"); nl != std::string::npos) out.resize(nl);
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
        while (!out.empty() && (out.front() == ' ' || out.front() == '\t')) out.erase(0, 1);
        return out;
    }
}
