#include "Eval.h"

// clang-format off
#include <windows.h>  // must precede psapi.h
#include <psapi.h>
// clang-format on

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <set>

#include "LlamaEngine.h"
#include "Pipeline.h"
#include "Prompts.h"
#include "rd_shared/Manifest.h"
#include "rd_shared/Protocol.h"
#include "rd_shared/ZeroSet.h"

namespace rdw {
    using nlohmann::json;

    namespace {
        std::uint64_t PeakWorkingSet() {
            PROCESS_MEMORY_COUNTERS pmc{};
            if (!::GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc))) return 0;
            return pmc.PeakWorkingSetSize;
        }

        bool ReadCorpus(const std::filesystem::path& corpus, json& input) {
            std::ifstream in(corpus, std::ios::binary);
            if (!in) {
                std::fprintf(stderr, "cannot open %s\n", corpus.string().c_str());
                return false;
            }
            input = json::parse(in, nullptr, false);
            if (input.is_discarded() || !input.contains("entries")) {
                std::fprintf(stderr, "not a descriptions.json file\n");
                return false;
            }
            return true;
        }

        const char* LevelName(LogLevel l) {
            switch (l) {
                case LogLevel::debug:
                    return "debug";
                case LogLevel::info:
                    return "info";
                case LogLevel::warn:
                    return "warn";
                case LogLevel::error:
                    return "error";
            }
            return "info";
        }
    }

    std::optional<rd::LanguagePacks> LoadPacksVerbose(const std::filesystem::path& dir) {
        rd::LanguagePacks::LoadReport report;
        auto packs = rd::LanguagePacks::LoadDirectory(dir, report);
        for (const auto& e : report.errors) std::fprintf(stderr, "[error] language pack %s\n", e.c_str());
        for (const auto& w : report.warnings) std::fprintf(stderr, "[warn] language pack %s\n", w.c_str());
        if (!packs.English()) {
            std::fprintf(stderr, "[error] no English language pack in %s\n", dir.string().c_str());
            return std::nullopt;
        }
        std::string ids;
        for (const auto& p : packs.All()) ids += (ids.empty() ? "" : ", ") + p.id + " (" + p.file + ")";
        std::fprintf(stderr, "[info] language packs: %s\n", ids.c_str());
        return packs;
    }

    int RunDetect(const std::filesystem::path& corpus, const rd::LanguagePacks& packs,
                  const std::optional<std::filesystem::path>& out) {
        json input;
        if (!ReadCorpus(corpus, input)) return 2;
        std::map<std::string, std::size_t> byDetected;
        std::size_t entries = 0, differ = 0;
        json items = json::array();
        for (const auto& e : input["entries"]) {
            const auto text = e.value("original", std::string{});
            const auto stored = e.value("language", std::string{});
            auto detected = packs.Detect(text);
            if (detected.empty()) detected = "(none)";
            ++entries;
            ++byDetected[detected];
            if (detected != stored) {
                ++differ;
                std::printf("  %s -> %s: %s\n", stored.c_str(), detected.c_str(), text.c_str());
            }
            items.push_back({{"textHash", e.value("textHash", std::string{})},
                             {"original", text},
                             {"language", stored},
                             {"detected", detected}});
        }
        std::printf("entries %zu, %zu differ from their \"language\" field\n", entries, differ);
        for (const auto& [id, n] : byDetected) std::printf("  detected %-12s %zu\n", id.c_str(), n);
        if (out) {
            std::ofstream o(*out, std::ios::binary | std::ios::trunc);
            o << json{{"entries", entries}, {"differ", differ}, {"items", items}}.dump(2, ' ', false,
                                                                                       json::error_handler_t::replace)
              << "\n";
        }
        return 0;
    }

    int RunEval(const std::filesystem::path& corpus, const std::filesystem::path& manifestPath,
                const std::string& language, const rd::LanguagePacks& packs, bool byDetection,
                const std::optional<std::filesystem::path>& out, int threads, const PipelineOptions& options) {
        json input;
        if (!ReadCorpus(corpus, input)) return 2;
        const auto manifest = rd::LoadManifest(manifestPath);
        if (!manifest) {
            std::fprintf(stderr, "invalid model.json\n");
            return 2;
        }

        const LogFn log = [](LogLevel l, const std::string& m) {
            if (l != LogLevel::debug) std::fprintf(stderr, "[%s] %s\n", LevelName(l), m.c_str());
        };
        LlamaEngine engine(log);
        const auto t0 = std::chrono::steady_clock::now();
        if (!engine.Load(manifestPath.parent_path() / manifest->file, manifest->contextSize, threads)) return 3;
        Pipeline pipeline(engine, packs, log, options);
        if (!pipeline.Ready()) {
            std::fprintf(stderr, "[error] the English prompts do not fit the context size\n");
            return 3;
        }
        if (!pipeline.Preload()) return 3;
        const double loadSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

        const auto promptVersion = rd::EffectivePromptVersion(kPromptVersion, packs);
        const auto* own = pipeline.Direct(language) ? packs.Find(language) : nullptr;
        std::set<std::string> seen;  // --detected: each text once (the cache may list it under several labels)
        json items = json::array();
        std::size_t accepted = 0, unchanged = 0, rejected = 0, entries = 0;
        std::size_t acceptedFirst = 0, acceptedRetry = 0, acceptedSecondPath = 0;
        std::map<std::string, std::size_t> byReason;
        json acceptedAfterRetry = json::array();  // every variant SC-003 has reviewed by hand
        std::int64_t id = 0;
        std::int64_t maxJobMs = 0;

        for (const auto& e : input["entries"]) {
            if (byDetection) {
                const auto text = e.value("original", std::string{});
                if (packs.Detect(text) != language || !seen.insert(text).second) continue;
            } else if (e.value("language", std::string{}) != language) {
                continue;
            }
            const auto removable = rd::Parse(e.value("removable", std::string{}));
            if (!removable) continue;

            rd::proto::JobMsg job;
            job.id = ++id;
            job.language = language;
            job.text = e.value("original", std::string{});
            for (const auto z : rd::NonEmptySubsets(*removable)) job.variants.push_back(rd::Serialize(z));
            if (e.contains("english") && e["english"].is_string()) job.english = e["english"].get<std::string>();

            const auto jobStart = std::chrono::steady_clock::now();
            const auto res = pipeline.Process(job);
            maxJobMs = std::max<std::int64_t>(maxJobMs, std::chrono::duration_cast<std::chrono::milliseconds>(
                                                            std::chrono::steady_clock::now() - jobStart)
                                                            .count());
            ++entries;
            for (const auto& [key, v] : res.variants) {
                json item{{"textHash", e.value("textHash", std::string{})},
                          {"source", e.value("source", std::string{"game"})},
                          {"original", job.text},
                          {"variant", key},
                          {"status", rd::proto::ToString(v.status)},
                          {"ms", v.ms}};
                if (v.text) item["text"] = *v.text;
                if (v.englishRewrite) item["englishRewrite"] = *v.englishRewrite;
                if (v.candidate) item["candidate"] = *v.candidate;
                if (res.english) item["english"] = *res.english;
                if (v.reason) item["reason"] = rd::ToString(*v.reason);
                if (v.path) item["path"] = rd::proto::ToString(*v.path);
                if (v.attempts) item["attempts"] = *v.attempts;
                if (v.previous) {
                    item["previous"] = {{"path", rd::proto::ToString(v.previous->path)},
                                        {"attempts", v.previous->attempts},
                                        {"reason", rd::ToString(v.previous->reason)}};
                }
                if (v.history.size() > 1) {
                    json history = json::array();
                    for (const auto& a : v.history) {
                        history.push_back(
                            {{"path", rd::proto::ToString(a.path)},
                             {"step", a.step},
                             {"kind", a.kind},
                             {"candidate", a.candidate},
                             {"reason", a.rejection ? json(rd::ToString(a.rejection->reason)) : json("accepted")},
                             {"detail", a.rejection ? json(a.rejection->detail) : json(nullptr)}});
                    }
                    item["history"] = std::move(history);
                }
                items.push_back(std::move(item));

                switch (v.status) {
                    case rd::proto::Status::accepted:
                        ++accepted;
                        if (v.previous) {
                            ++acceptedSecondPath;
                        } else if (v.attempts.value_or(1) > 1) {
                            ++acceptedRetry;
                        } else {
                            ++acceptedFirst;
                        }
                        if (v.previous || v.attempts.value_or(1) > 1) {
                            acceptedAfterRetry.push_back(
                                {{"key", key},
                                 {"original", job.text},
                                 {"text", v.text.value_or(std::string{})},
                                 {"path", rd::proto::ToString(v.path.value_or(rd::proto::Path::direct))},
                                 {"attempts", v.attempts.value_or(1)}});
                        }
                        break;
                    case rd::proto::Status::unchanged:
                        ++unchanged;
                        break;
                    case rd::proto::Status::rejected:
                        ++rejected;
                        ++byReason[std::string(rd::ToString(v.reason.value_or(rd::RejectReason::worker_error)))];
                        break;
                }
            }
            std::fprintf(stderr, "\r%zu entries processed", entries);
        }
        std::fprintf(stderr, "\n");

        const double totalSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        const std::size_t mentioned = accepted + rejected;
        const double acceptedRate =
            mentioned ? 100.0 * static_cast<double>(accepted) / static_cast<double>(mentioned) : 100.0;

        json reasons = json::object();
        for (const auto& [k, n] : byReason) reasons[k] = n;
        const auto& skips = pipeline.Skips();
        const auto& used = pipeline.Options();
        const json report{{"modelId", manifest->modelId},
                          {"promptVersion", promptVersion},
                          {"language", language},
                          {"startPath", own ? "direct (" + own->file + ")" : std::string{"round trip"}},
                          {"options", {{"maxRetries", used.maxRetries}, {"fallback", used.fallback}}},
                          {"threads", engine.Threads()},
                          {"entries", entries},
                          {"totals",
                           {{"accepted", accepted},
                            {"acceptedFirst", acceptedFirst},
                            {"acceptedRetry", acceptedRetry},
                            {"acceptedSecondPath", acceptedSecondPath},
                            {"unchanged", unchanged},
                            {"rejected", rejected},
                            {"rejectedByReason", reasons},
                            {"acceptedPercentOfMentioned", acceptedRate}}},
                          {"retriesSkipped",
                           {{"repeated", skips.repeated},
                            {"no_room", skips.noRoom},
                            {"not_correctable", skips.notCorrectable},
                            {"generation_failed", skips.generationFailed}}},
                          {"loadSeconds", loadSeconds},
                          {"totalSeconds", totalSeconds},
                          {"maxJobMs", maxJobMs},
                          {"peakWorkingSetBytes", PeakWorkingSet()},
                          {"acceptedAfterRetry", acceptedAfterRetry},
                          {"items", items}};

        if (out) {
            std::ofstream o(*out, std::ios::binary | std::ios::trunc);
            o << report.dump(2, ' ', false, json::error_handler_t::replace) << "\n";
        }
        std::printf("model %s, prompt %s, %s, %s\n", manifest->modelId.c_str(), promptVersion.c_str(), language.c_str(),
                    own ? ("direct with " + own->file).c_str() : "round trip");
        std::printf("options: max retries %d, fallback %s\n", used.maxRetries, used.fallback ? "on" : "off");
        std::printf("entries %zu: accepted %zu, unchanged %zu, rejected %zu (accepted %.1f%% of mentioned)\n", entries,
                    accepted, unchanged, rejected, acceptedRate);
        std::printf("  accepted %zu first try, %zu after retry, %zu on the second path\n", acceptedFirst, acceptedRetry,
                    acceptedSecondPath);
        std::printf("  retries skipped: %zu repeated, %zu no room, %zu not correctable, %zu generation failed\n",
                    skips.repeated, skips.noRoom, skips.notCorrectable, skips.generationFailed);
        for (const auto& [k, n] : byReason) std::printf("  rejected %-22s %zu\n", k.c_str(), n);
        std::printf("time %.1f s (load %.1f s), longest job %.1f s, peak working set %.2f GB\n", totalSeconds,
                    loadSeconds, static_cast<double>(maxJobMs) / 1000.0,
                    static_cast<double>(PeakWorkingSet()) / (1024.0 * 1024.0 * 1024.0));
        return 0;
    }
}
