#include "ai/AiDescriptions.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <ranges>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

#include "PCH.h"
#include "ScalingConfig.h"
#include "ai/AiPack.h"
#include "ai/DescriptionCache.h"
#include "ai/EffectKey.h"
#include "ai/TextEncoding.h"
#include "ai/WorkerClient.h"
#include "rd_shared/Hash.h"
#include "rd_shared/LanguagePack.h"

namespace AiDescriptions {
    namespace {
        using Clock = std::chrono::steady_clock;
        namespace proto = rd::proto;

        // Start: the worker loads the model and evaluates its prompts before "hello"; each log line
        // it sends meanwhile is a sign of life and restarts the 60 s wait, up to 5 min in all.
        constexpr auto kHelloTimeout = std::chrono::seconds(60);
        constexpr auto kHelloMaxWait = std::chrono::minutes(5);
        constexpr auto kResultTimeout = std::chrono::seconds(120);
        constexpr int kSaveEvery = 10;
        constexpr std::int64_t kApplyIntervalMs = 1000;
        constexpr float kZero = 1e-6f;
        constexpr float kOneTolerance = 1e-3f;  // same tolerance the rule-based text uses for 1.0

#ifdef RDME_DEBUG_LOGGING
        constexpr bool kCorpusMode = true;  // Debug builds record source texts without the AI pack
#else
        constexpr bool kCorpusMode = false;
#endif

        struct JobSpec {
            std::uint64_t hash{0};
            std::string original;
            std::vector<rd::ZeroSet> variants;
            std::optional<std::string> english;
            std::string language;
        };

        struct RunStats {
            std::size_t reused{0};
            std::size_t settledByBase{0};       // combinations the base cache settled (none generated)
            std::size_t acceptedFirst{0};       // first try on the first path
            std::size_t acceptedRetry{0};       // after a feedback retry on the first path
            std::size_t acceptedSecondPath{0};  // on the round trip after the direct path failed
            std::size_t unchanged{0};
            std::size_t rejected{0};
        };

        // "reason lost_rate (3 attempts)" or, when a second path ran,
        // "reason direct lost_rate (3 attempts), round_trip still_mentions_effect (2 attempts)".
        std::string RejectionText(const proto::VariantResult& v) {
            const auto reason = rd::ToString(v.reason.value_or(rd::RejectReason::worker_error));
            if (v.previous) {
                return fmt::format("reason {} {} ({} attempts), {} {} ({} attempts)", proto::ToString(v.previous->path),
                                   rd::ToString(v.previous->reason), v.previous->attempts,
                                   proto::ToString(v.path.value_or(proto::Path::round_trip)), reason,
                                   v.attempts.value_or(1));
            }
            if (v.attempts) return fmt::format("reason {} ({} attempts)", reason, *v.attempts);
            return fmt::format("reason {}", reason);
        }

        // Guards g_cache, g_base, g_baseState, g_sessionHashes, g_effects.
        std::mutex g_mtx;
        DescriptionCache g_cache;  // local cache, descriptions.json
        // Base cache shipped with the mod (contracts/base-cache-file.md). Loaded once in Init() and
        // read-only afterwards: it is never passed to a save function (FR-002, see BasePath()).
        rd::CacheFile g_base;
        BaseState g_baseState = BaseState::absent;
        std::set<std::uint64_t> g_sessionHashes;         // entries (current language) used this session
        std::map<std::string, std::uint64_t> g_effects;  // EffectKey -> textHash, for the file

        std::string g_language = "ENGLISH";  // game sLanguage; written before any generation thread starts
        std::map<std::uint64_t, std::string> g_textLanguage;  // per source text (guarded by g_mtx)
        // Language packs (SKSE/Plugins/RemoveDrains/languages/). Loaded once on the main thread
        // before any generation thread starts; read-only afterwards.
        rd::LanguagePacks g_languages;
        bool g_languagesLoaded = false;
        std::optional<RDDM_AI::AiPack> g_pack;  // main thread
        std::atomic<bool> g_initialized{false};
        std::atomic<bool> g_packInstalled{false};
        std::atomic<bool> g_generating{false};
        std::atomic<bool> g_workerFailed{false};
        std::atomic<int> g_done{0};
        std::atomic<int> g_total{0};
        std::atomic<std::int64_t> g_jobId{0};

        std::atomic<bool> g_applyQueued{false};
        std::atomic<std::int64_t> g_lastApplyMs{0};

        std::filesystem::path CachePath() { return RDDM_AI::AiFolder() / "descriptions.json"; }

        // Read-only (FR-002): only LoadBase() opens this path; every write goes to CachePath(), and
        // DescriptionCache::Save refuses this file name.
        std::filesystem::path BasePath() { return RDDM_AI::AiFolder() / kBaseCacheFileName; }

        // The base entry for a session text, by its key and its original text (FR-005).
        const TextEntry* BaseEntryLocked(const std::string& language, std::uint64_t hash) {
            const auto* local = g_cache.Find(language, hash);
            return local ? rd::BaseEntryFor(g_base, language, hash, local->original) : nullptr;
        }

        std::int64_t NowMs() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
        }

        bool AiEnabled() { return RDDM::GetScaling().aiEnabled.load(std::memory_order_relaxed); }

        void SaveLocked() { g_cache.Save(CachePath(), g_effects); }

        void LoadLanguagesOnce() {
            if (g_languagesLoaded) return;
            g_languagesLoaded = true;
            const auto dir = RDDM_AI::AiFolder() / "languages";
            rd::LanguagePacks::LoadReport report;
            g_languages = rd::LanguagePacks::LoadDirectory(dir, report);
            for (const auto& e : report.errors) spdlog::error("[RD][AI] Language pack skipped: {}", e);
            for (const auto& w : report.warnings) spdlog::warn("[RD][AI] Language pack: {}", w);
            std::string ids;
            for (const auto& p : g_languages.All()) ids += (ids.empty() ? "" : ", ") + p.id;
            spdlog::info("[RD][AI] Language packs: {}.", ids.empty() ? std::string{"none"} : ids);
        }

        // Language of one source text. Translation mods often overwrite the English strings, so
        // the game's sLanguage alone can be wrong: each text is recognized with the language
        // packs. A language with a pack is edited directly; any other text goes through the
        // round trip under the game's language (NON_ENGLISH when the game says ENGLISH).
        std::string LanguageOfText(std::string_view text) {
            if (auto id = g_languages.Detect(text); !id.empty()) return id;
            return g_language == "ENGLISH" ? std::string{"NON_ENGLISH"} : g_language;
        }

        const std::string& LanguageOfLocked(std::uint64_t hash) {
            const auto it = g_textLanguage.find(hash);
            return it != g_textLanguage.end() ? it->second : g_language;
        }

        // Effect keys whose original text has this hash ("rules" sources have none).
        std::string KeysFor(std::uint64_t hash) {
            std::string out;
            for (const auto& [key, h] : g_effects) {
                if (h != hash) continue;
                if (!out.empty()) out += ", ";
                out += key;
            }
            return out.empty() ? std::string{"(rule-based source text)"} : out;
        }

        // Records the source texts of this session: one "game" entry per original description and
        // the "rules" entries of the frost mixed combinations (data-model.md).
        void RegisterSourcesLocked() {
            struct Desired {
                std::string original;
                Source source{Source::game};
                rd::ZeroSet removable{0};
            };
            std::map<std::uint64_t, Desired> desired;
            g_effects.clear();

            using SE = rd::ScaledEffect;
            const TextDes::ScaleSnapshot staminaPartialSlowZero{0.5f, 0.0f, 1.0f, 1.0f};
            const TextDes::ScaleSnapshot staminaZeroSlowPartial{0.0f, 0.5f, 1.0f, 1.0f};

            for (const auto& e : TextDes::Affected()) {
                auto& d = desired[e.textHash];
                d.original = e.originalText;
                d.source = Source::game;
                d.removable |= e.removable;
                g_effects[e.key] = e.textHash;

                if (e.element != rd::Element::Frost) continue;
                const std::pair<const TextDes::ScaleSnapshot*, rd::ZeroSet> mixed[] = {
                    {&staminaPartialSlowZero, rd::Bit(SE::FrostSlow)},
                    {&staminaZeroSlowPartial, rd::Bit(SE::StaminaDrain)},
                };
                for (const auto& [snap, zero] : mixed) {
                    auto text = TextDes::RuleText(e, *snap);
                    const auto h = rd::Fnv1a64(text);
                    auto [it, inserted] = desired.try_emplace(h);
                    if (inserted) {
                        it->second.original = std::move(text);
                        it->second.source = Source::rules;
                    }
                    it->second.removable |= zero;
                }
            }

            g_sessionHashes.clear();
            g_textLanguage.clear();
            for (auto& [h, d] : desired) {
                const auto& language = g_textLanguage[h] = LanguageOfText(d.original);
                auto& entry = g_cache.Upsert(language, h);
                entry.original = std::move(d.original);
                entry.source = d.source;
                entry.removable = d.removable;
                g_sessionHashes.insert(h);
            }
        }

        // Jobs for the combinations neither cache settles (FR-006, data-model.md "Settled"), with the
        // running model and prompt version. Adds to *settledByBase the combinations a base result
        // settled and the local cache lacked.
        std::vector<JobSpec> CollectJobsLocked(std::string_view model, std::string_view prompt,
                                               std::size_t* settledByBase = nullptr) {
            struct Pending {
                JobSpec job;
                bool retryOnly{false};  // every combination is a local transient result
            };
            std::vector<Pending> pending;
            for (const auto h : g_sessionHashes) {
                const auto& language = LanguageOfLocked(h);
                const auto* e = g_cache.Find(language, h);
                if (!e) continue;
                const auto* base = rd::BaseEntryFor(g_base, language, h, e->original);
                if (settledByBase && base) {
                    for (const auto z : rd::NonEmptySubsets(e->removable)) {
                        const auto it = e->variants.find(z);
                        const bool localResult = it != e->variants.end() && !rd::IsTransient(it->second);
                        if (!localResult && rd::Settled(nullptr, base, g_base, z, model, prompt)) ++*settledByBase;
                    }
                }
                auto todo = rd::Unsettled(*e, base, g_base, model, prompt);
                if (todo.empty()) continue;
                const bool retryOnly =
                    std::ranges::all_of(todo, [e](rd::ZeroSet z) { return e->variants.contains(z); });
                pending.push_back(Pending{JobSpec{h, e->original, std::move(todo), e->english, language}, retryOnly});
            }
            // Retries of timed-out texts last, so one that fails again cannot delay the others; then
            // one language after the other, so the worker rarely swaps prompts in and out.
            std::ranges::stable_sort(pending, [](const Pending& a, const Pending& b) {
                return std::tie(a.retryOnly, a.job.language) < std::tie(b.retryOnly, b.job.language);
            });
            std::vector<JobSpec> jobs;
            jobs.reserve(pending.size());
            for (auto& p : pending) jobs.push_back(std::move(p.job));
            return jobs;
        }

        std::size_t CountCachedVariantsLocked() {
            std::size_t n = 0;
            for (const auto h : g_sessionHashes) {
                if (const auto* e = g_cache.Find(LanguageOfLocked(h), h)) n += e->variants.size();
            }
            return n;
        }

        // Queues one SKSE task that re-applies descriptions on the main thread, at most once per
        // second unless forced (end of generation).
        void RequestApply(bool force) {
            if (!force && NowMs() - g_lastApplyMs.load() < kApplyIntervalMs) return;
            if (g_applyQueued.exchange(true)) return;
            const auto* tasks = SKSE::GetTaskInterface();
            if (!tasks) {
                g_applyQueued = false;
                return;
            }
            tasks->AddTask([] {
                g_applyQueued = false;
                g_lastApplyMs = NowMs();
                TextDes::ApplyDVME_TextTemplates();
            });
        }

        // FR-010: one line about the base cache, once per session (contracts/config-and-files.md).
        void LogBaseLocked(const BaseLoad& load, [[maybe_unused]] std::int64_t ms) {
            switch (g_baseState) {
                case BaseState::absent:
                    spdlog::info("[RD][AI] Base cache not found.");
                    return;
                case BaseState::unreadable:
                    spdlog::warn("[RD][AI] Base cache could not be read ({}); ignored.", load.reason);
                    return;
                case BaseState::loaded:
                    break;
            }
            std::size_t texts = 0;
            std::size_t results = 0;
            for (const auto h : g_sessionHashes) {
                const auto& language = LanguageOfLocked(h);
                const auto* local = g_cache.Find(language, h);
                const auto* base = BaseEntryLocked(language, h);
                if (!local || !base || base->variants.empty()) continue;
                ++texts;
                for (const auto& zero : base->variants | std::views::keys) {
                    if ((zero & ~local->removable) == 0) ++results;
                }
            }
            spdlog::info(
                "[RD][AI] Base cache: {} texts, {} results (model {}, prompt {}); "
                "{} results for {} texts apply to this load order.",
                g_base.entries.size(), g_base.VariantCount(), g_base.modelId, g_base.promptVersion, results, texts);
            if (const auto dropped = load.report.droppedEntries + load.report.droppedVariants; dropped > 0) {
                spdlog::warn("[RD][AI] Base cache: {} entries or results ignored (malformed or failing the check).",
                             dropped);
            }
#ifdef RDME_DEBUG_LOGGING
            spdlog::debug("[RD][AI] Base cache loaded in {} ms.", ms);
#endif
        }

        void ForwardLog(const proto::LogMsg& m) {
            switch (m.level) {
                case proto::LogLevel::debug:
#ifdef RDME_DEBUG_LOGGING
                    spdlog::debug("[RD][LLM] {}", m.msg);
#endif
                    break;
                case proto::LogLevel::info:
                    spdlog::info("[RD][LLM] {}", m.msg);
                    break;
                case proto::LogLevel::warn:
                    spdlog::warn("[RD][LLM] {}", m.msg);
                    break;
                case proto::LogLevel::error:
                    spdlog::error("[RD][LLM] {}", m.msg);
                    break;
            }
        }

        void StoreResultLocked(const JobSpec& job, proto::ResultMsg& result, RunStats& stats) {
            auto* entry = g_cache.Find(job.language, job.hash);
            if (!entry) return;
            if (result.english) entry->english = result.english;

            for (auto& [key, v] : result.variants) {
                const auto zero = rd::Parse(key);
                if (!zero || std::ranges::find(job.variants, *zero) == job.variants.end()) continue;

                if (v.status == proto::Status::accepted) {
                    const auto english =
                        v.englishRewrite ? std::optional<std::string_view>{*v.englishRewrite} : std::nullopt;
                    if (!v.text) {
                        v.status = proto::Status::rejected;
                        v.reason = rd::RejectReason::worker_error;
                    } else if (const auto why = Revalidate(*entry, *zero, *v.text, english, g_languages)) {
                        v.status = proto::Status::rejected;
                        v.reason = why;
                        v.text.reset();
                    }
                }
                if (v.status == proto::Status::unchanged) v.text = entry->original;

                switch (v.status) {
                    case proto::Status::accepted:
                        if (v.previous) {
                            ++stats.acceptedSecondPath;
                        } else if (v.attempts.value_or(1) > 1) {
                            ++stats.acceptedRetry;
                        } else {
                            ++stats.acceptedFirst;
                        }
                        break;
                    case proto::Status::unchanged:
                        ++stats.unchanged;
                        break;
                    case proto::Status::rejected:
                        ++stats.rejected;
                        spdlog::warn("[RD][AI] Rewrite rejected: {} [{}] zero-set {} {}", KeysFor(job.hash),
                                     entry->source == Source::rules ? "rules" : "game", key, RejectionText(v));
                        break;
                }
                entry->variants[*zero] = std::move(v);
            }
        }

        void MarkTimeoutLocked(const JobSpec& job, RunStats& stats) {
            auto* entry = g_cache.Find(job.language, job.hash);
            if (!entry) return;
            for (const auto zero : job.variants) {
                proto::VariantResult v;
                v.status = proto::Status::rejected;
                v.reason = rd::RejectReason::timeout;
                entry->variants[zero] = v;
                ++stats.rejected;
            }
        }

        // Waits for the message that ends a wait; forwards logs. Returns the status and, for a
        // message, leaves it in `out`.
        template <class Pred>
        WorkerClient::NextStatus WaitFor(WorkerClient& client, Clock::time_point deadline, proto::AnyMsg& out,
                                         Pred isWanted) {
            for (;;) {
                const auto st = client.Next(out, deadline);
                if (st != WorkerClient::NextStatus::message) return st;
                if (const auto* log = std::get_if<proto::LogMsg>(&out)) {
                    ForwardLog(*log);
                    continue;
                }
                if (std::holds_alternative<proto::FatalMsg>(out) || isWanted(out)) return st;
            }
        }

        // Waits for "hello" (or "fatal"); every log line restarts the kHelloTimeout wait, within
        // kHelloMaxWait from the start.
        WorkerClient::NextStatus WaitForHello(WorkerClient& client, proto::AnyMsg& out) {
            const auto cap = Clock::now() + kHelloMaxWait;
            auto deadline = Clock::now() + kHelloTimeout;
            for (;;) {
                const auto st = client.Next(out, std::min(deadline, cap));
                if (st != WorkerClient::NextStatus::message) return st;
                if (const auto* log = std::get_if<proto::LogMsg>(&out)) {
                    ForwardLog(*log);
                    deadline = Clock::now() + kHelloTimeout;
                    continue;
                }
                if (std::holds_alternative<proto::FatalMsg>(out) || std::holds_alternative<proto::HelloMsg>(out)) {
                    return st;
                }
            }
        }

        // Background thread: one generation run.
        void GenerationMain(RDDM_AI::AiPack pack, int threads) {
            RunStats stats;
            bool failed = false;
            {
                std::lock_guard lk(g_mtx);
                stats.reused = CountCachedVariantsLocked();
            }

            try {
                WorkerClient client;
                if (!client.Start(pack, threads)) {
                    failed = true;
                } else {
                    spdlog::info("[RD][AI] Worker started ({} texts to process).", g_total.load());
                    proto::AnyMsg msg;
                    const auto st = WaitForHello(client, msg);
                    const auto* hello = std::get_if<proto::HelloMsg>(&msg);

                    if (st != WorkerClient::NextStatus::message || !hello) {
                        if (st == WorkerClient::NextStatus::timeout) {
                            spdlog::error(
                                "[RD][AI] Worker did not start: no sign of life for 60 s, or not ready within 5 min "
                                "(timeout).");
                        } else if (const auto* fatal = std::get_if<proto::FatalMsg>(&msg);
                                   st == WorkerClient::NextStatus::message && fatal) {
                            spdlog::error("[RD][AI] Worker fatal error: {} {}", fatal->reason, fatal->msg);
                        } else {
                            spdlog::error("[RD][AI] Worker exited before it was ready (worker_error).");
                        }
                        client.Terminate();
                        failed = true;
                    } else if (hello->protocol != proto::kProtocolVersion) {
                        spdlog::warn("[RD][AI] Worker protocol {} is not supported; AI descriptions off.",
                                     hello->protocol);
                        client.Shutdown();
                        failed = true;
                    } else {
                        std::vector<JobSpec> jobs;
                        {
                            std::lock_guard lk(g_mtx);
                            if (g_cache.ModelId() != hello->modelId ||
                                g_cache.PromptVersion() != hello->promptVersion) {
                                if (!g_cache.ModelId().empty() || !g_cache.PromptVersion().empty()) {
                                    spdlog::info(
                                        "[RD][AI] Model or prompt version changed; cached rewrites discarded.");
                                    g_cache.DropAllVariants();
                                    stats.reused = 0;
                                }
                                g_cache.SetHeader(hello->modelId, hello->promptVersion);
                            }
                            jobs = CollectJobsLocked(hello->modelId, hello->promptVersion, &stats.settledByBase);
                        }
                        g_total = static_cast<int>(jobs.size());

                        int sinceSave = 0;
                        for (const auto& job : jobs) {
                            proto::JobMsg jm;
                            jm.id = ++g_jobId;
                            jm.language = job.language;
                            jm.text = job.original;
                            for (const auto z : job.variants) jm.variants.push_back(rd::Serialize(z));
                            jm.english = job.english;

                            if (!client.Send(proto::ToLine(jm))) {
                                spdlog::error("[RD][AI] Could not send a job to the worker (worker_error).");
                                failed = true;
                                break;
                            }
                            // The deadline restarts on every "progress" of this job: it means no
                            // message about the job for 120 s, however many retries it takes.
                            const auto isProgress = [id = jm.id](const proto::AnyMsg& m) {
                                const auto* p = std::get_if<proto::ProgressMsg>(&m);
                                return p && p->id == id;
                            };
                            WorkerClient::NextStatus rs;
                            do {
                                rs = WaitFor(client, Clock::now() + kResultTimeout, msg,
                                             [&isProgress, id = jm.id](const proto::AnyMsg& m) {
                                                 const auto* r = std::get_if<proto::ResultMsg>(&m);
                                                 return (r && r->id == id) || isProgress(m);
                                             });
                            } while (rs == WorkerClient::NextStatus::message && isProgress(msg));
                            if (rs == WorkerClient::NextStatus::timeout) {
                                spdlog::error(
                                    "[RD][AI] No message from the worker for 120 s about {} (timeout); worker "
                                    "stopped.",
                                    KeysFor(job.hash));
                                std::lock_guard lk(g_mtx);
                                MarkTimeoutLocked(job, stats);
                                failed = true;
                                break;
                            }
                            if (rs == WorkerClient::NextStatus::eof) {
                                spdlog::error(
                                    "[RD][AI] Worker exited unexpectedly (worker_error); the remaining "
                                    "texts will be retried next launch.");
                                failed = true;
                                break;
                            }
                            if (const auto* fatal = std::get_if<proto::FatalMsg>(&msg)) {
                                spdlog::error("[RD][AI] Worker fatal error: {} {}", fatal->reason, fatal->msg);
                                failed = true;
                                break;
                            }
                            {
                                std::lock_guard lk(g_mtx);
                                StoreResultLocked(job, std::get<proto::ResultMsg>(msg), stats);
                                if (++sinceSave >= kSaveEvery) {
                                    SaveLocked();
                                    sinceSave = 0;
                                }
                            }
                            ++g_done;
                            RequestApply(false);
                        }

                        if (failed) {
                            client.Terminate();
                        } else {
                            client.Shutdown();
                        }
                    }
                    if (const auto code = client.ExitCode()) {
                        spdlog::info("[RD][AI] Worker stopped (exit code {}).", *code);
                    }
                }
            } catch (const std::exception& ex) {
                spdlog::error("[RD][AI] Generation error: {}", ex.what());
                failed = true;
            } catch (...) {
                spdlog::error("[RD][AI] Generation error.");
                failed = true;
            }

            {
                std::lock_guard lk(g_mtx);
                SaveLocked();
            }
            if (failed) g_workerFailed = true;
            spdlog::info(
                "[RD][AI] Generation finished: {} reused, {} settled by the base cache, {} generated ({} first try, {} "
                "after retry, {} on the second path), {} unchanged, {} rejected{}.",
                stats.reused, stats.settledByBase, stats.acceptedFirst + stats.acceptedRetry + stats.acceptedSecondPath,
                stats.acceptedFirst, stats.acceptedRetry, stats.acceptedSecondPath, stats.unchanged, stats.rejected,
                failed ? " (stopped early; remaining texts use the rule-based fallback)" : "");
            g_generating = false;
            RequestApply(true);
        }
    }

    namespace {
        // Status counts (data-model.md): per session text and non-empty combination, the resolved
        // result: accepted = rewritten; rejected or none = fallback; unchanged = neither.
        void CountResultsLocked(StatusInfo& s) {
            for (const auto h : g_sessionHashes) {
                const auto& language = LanguageOfLocked(h);
                const auto* local = g_cache.Find(language, h);
                if (!local) continue;
                const auto* base = BaseEntryLocked(language, h);
                for (const auto z : rd::NonEmptySubsets(local->removable)) {
                    const auto* r = rd::Resolve(local, base, z);
                    if (!r || r->status == proto::Status::rejected) {
                        ++s.fallback;
                    } else if (r->status == proto::Status::accepted) {
                        ++s.rewritten;
                    }
                }
            }
        }
    }

    void Init() {
        if (g_initialized) return;
        try {
            g_language = RDDM_AI::GameLanguage();
            g_pack = RDDM_AI::DetectAiPack();
            g_packInstalled = g_pack.has_value();

            if (!AiEnabled() && !kCorpusMode) return;  // AI off: nothing read or written

            LoadLanguagesOnce();
            if (g_pack && !g_languages.English()) {
                spdlog::warn(
                    "[RD][AI] AI pack incomplete: no English language pack in languages\\; AI descriptions off.");
                g_pack.reset();
                g_packInstalled = false;
            }
            // The local cache is read and written only with the AI pack (or in a Debug build).
            // Without it the session is read-only: the base cache is used, nothing is written
            // (FR-003).
            const bool localCache = g_pack.has_value() || kCorpusMode;

            // The worker announces the same version: the packaged prompt version plus the
            // language packs' hash, so editing a pack regenerates the cache.
            const auto promptVersion =
                g_pack ? rd::EffectivePromptVersion(g_pack->promptVersion, g_languages) : std::string{};
            const auto baseStart = Clock::now();
            auto base = LoadBase(BasePath(), g_languages);
            const auto baseMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - baseStart).count();

            std::lock_guard lk(g_mtx);
            g_base = std::move(base.cache);
            g_baseState = base.state;
            if (localCache) {
                g_cache.Load(CachePath(), g_pack ? std::string_view{g_pack->modelId} : std::string_view{},
                             promptVersion, g_languages);
            }
            RegisterSourcesLocked();
            if (localCache) SaveLocked();
            g_initialized = true;
            std::map<std::string, std::size_t> perLanguage;
            for (const auto& lang : g_textLanguage | std::views::values) ++perLanguage[lang];
            std::string counts;
            for (const auto& [lang, n] : perLanguage) {
                counts += fmt::format("{}{} {}", counts.empty() ? "" : ", ", lang, n);
            }
            spdlog::info("[RD][AI] Language {}: {} source texts ({}), {} cached variants.", g_language,
                         g_sessionHashes.size(), counts, CountCachedVariantsLocked());
            LogBaseLocked(base, baseMs);
        } catch (const std::exception& ex) {
            spdlog::error("[RD][AI] Init failed: {}", ex.what());
        } catch (...) {
            spdlog::error("[RD][AI] Init failed.");
        }
    }

    void StartGeneration() {
        if (!AiEnabled() || g_generating || g_workerFailed) return;
        Init();
        if (!g_initialized || !g_pack) return;

        // The version the worker will announce, from model.json. A model.json without promptVersion
        // (hand-made or older AI pack) counts as matching the base cache here, so base rejections do
        // not start the worker by themselves; the jobs are rebuilt after "hello" with the real
        // version (data-model.md "Settled").
        std::size_t pending = 0;
        [[maybe_unused]] std::size_t settledByBase = 0;
        {
            std::lock_guard lk(g_mtx);
            auto prompt = rd::EffectivePromptVersion(g_pack->promptVersion, g_languages);
            if (prompt.empty()) prompt = g_base.promptVersion;
            pending = CollectJobsLocked(g_pack->modelId, prompt, &settledByBase).size();
        }
        if (pending == 0) {
#ifdef RDME_DEBUG_LOGGING
            spdlog::debug("[RD][AI] Cache complete ({} combinations settled by the base cache), worker not started.",
                          settledByBase);
#endif
            return;
        }

        g_done = 0;
        g_total = static_cast<int>(pending);
        g_generating = true;
        const int threads = std::clamp(RDDM::GetScaling().aiThreads.load(std::memory_order_relaxed), 0,
                                       RDDM::ScalingConfig::kMaxAiThreads);
        try {
            std::thread(GenerationMain, *g_pack, threads).detach();
        } catch (...) {
            g_generating = false;
            spdlog::error("[RD][AI] Could not start the generation thread.");
        }
    }

    std::optional<std::string> SelectAiText(const TextDes::AffectedEffect& e, const TextDes::ScaleSnapshot& s) {
        if (!g_initialized || !AiEnabled()) return std::nullopt;

        // (1) zero-set: removable effects whose scale is zero
        rd::ZeroSet zero = 0;
        bool mixed = false;
        for (const auto eff : rd::kAllEffects) {
            if (!rd::Has(e.removable, eff)) continue;
            const float v = s.Of(eff);
            if (v <= kZero) {
                zero |= rd::Bit(eff);
            } else if (std::fabs(v - 1.0f) >= kOneTolerance) {
                mixed = true;
            }
        }
        // (2) nothing removed: rule-based path
        if (zero == 0) return std::nullopt;

        // (3) mixed combination: the source is the rule-based text for these scales
        const std::string ruleText = mixed ? TextDes::RuleText(e, s) : std::string{};
        const std::string_view source = mixed ? std::string_view{ruleText} : std::string_view{e.originalText};
        const std::uint64_t hash = mixed ? rd::Fnv1a64(ruleText) : e.textHash;

        // (4) the local result, else the base result (FR-004, FR-005); an accepted rewrite is
        // shown, anything else takes the rule-based path
        std::lock_guard lk(g_mtx);
        const auto& language = LanguageOfLocked(hash);
        const auto* local = g_cache.Find(language, hash);
        const auto* base = rd::BaseEntryFor(g_base, language, hash, source);
        const auto* result = rd::Resolve(local, base, zero);
        if (!result || result->status != proto::Status::accepted || !result->text) return std::nullopt;
        return RDDM_AI::Utf8ToGame(*result->text, e.legacyEncoding);
    }

    StatusInfo GetStatus() {
        StatusInfo s;
        if (!AiEnabled()) {
            s.state = State::off;
            return s;
        }
        if (!g_packInstalled) {
            std::lock_guard lk(g_mtx);
            if (!g_initialized || g_baseState != BaseState::loaded) return s;  // not_installed
            s.state = State::base_only;
            CountResultsLocked(s);
            return s;
        }
        if (g_generating) {
            s.state = State::generating;
            s.done = g_done.load();
            s.total = g_total.load();
            return s;
        }

        s.state = g_workerFailed ? State::stopped : State::ready;
        std::lock_guard lk(g_mtx);
        CountResultsLocked(s);
        return s;
    }

    std::string Status() {
        const auto s = GetStatus();
        switch (s.state) {
            case State::not_installed:
                return "AI: not installed";
            case State::off:
                return "AI: off";
            case State::generating:
                return fmt::format("AI: generating {}/{}", s.done, s.total);
            case State::stopped:
                return fmt::format("AI: stopped early ({} rewritten, {} fallback)", s.rewritten, s.fallback);
            case State::base_only:
                return fmt::format("AI: base descriptions ({} rewritten, {} fallback)", s.rewritten, s.fallback);
            case State::ready:
            default:
                return fmt::format("AI: ready ({} rewritten, {} fallback)", s.rewritten, s.fallback);
        }
    }
}
