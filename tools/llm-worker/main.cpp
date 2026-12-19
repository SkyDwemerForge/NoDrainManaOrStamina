// RemoveDrainsLLM.exe: out-of-process worker of the optional AI pack.
//   --serve --manifest <model.json> --threads <n>       JSON Lines over stdin/stdout (plugin)
//   --eval <descriptions.json> --manifest <model.json> --language <LANG> [--detected] [--out report.json]
//          [--threads n] [--max-retries 0-2] [--no-fallback]
//   --detect <descriptions.json> [--out report.json]     language recognition check
//   --build-base <descriptions.json> --manifest <model.json> --out <descriptions.base.json>
//          base cache shipped with the mod (specs/004-prebuilt-description-cache)
// Every mode takes [--languages <dir>]; the default is the "languages" folder next to the exe.
// See specs/001-ai-spell-descriptions/contracts/worker-protocol.md and language-pack.md.

#include <fcntl.h>
#include <io.h>
// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// clang-format on

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>

#include "BuildBase.h"
#include "Eval.h"
#include "LlamaEngine.h"
#include "Pipeline.h"
#include "Prompts.h"
#include "rd_shared/Manifest.h"
#include "rd_shared/Protocol.h"

namespace {
    namespace proto = rd::proto;

    void Send(const std::string& line) {
        std::fwrite(line.data(), 1, line.size(), stdout);
        std::fflush(stdout);
    }

    proto::LogLevel ToProto(rdw::LogLevel l) {
        switch (l) {
            case rdw::LogLevel::debug:
                return proto::LogLevel::debug;
            case rdw::LogLevel::info:
                return proto::LogLevel::info;
            case rdw::LogLevel::warn:
                return proto::LogLevel::warn;
            case rdw::LogLevel::error:
                return proto::LogLevel::error;
        }
        return proto::LogLevel::info;
    }

    std::filesystem::path DefaultLanguagesDir() {
        std::wstring buf(MAX_PATH, L'\0');
        for (;;) {
            const DWORD n = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
            if (n == 0) return L"languages";
            if (n < buf.size()) {
                buf.resize(n);
                break;
            }
            buf.resize(buf.size() * 2);
        }
        return std::filesystem::path(buf).parent_path() / L"languages";
    }

    int RunServe(const std::filesystem::path& manifestPath, int threads, const std::filesystem::path& languagesDir) {
        // Only protocol lines may reach stdout.
        _setmode(_fileno(stdin), _O_BINARY);
        _setmode(_fileno(stdout), _O_BINARY);

        try {
            const auto manifest = rd::LoadManifest(manifestPath);
            if (!manifest) {
                Send(proto::ToLine(proto::FatalMsg{"manifest_invalid", "model.json missing or malformed"}));
                return 2;
            }

            // The plugin reads the same folder and logs skipped packs and bad examples itself.
            rd::LanguagePacks::LoadReport report;
            const auto packs = rd::LanguagePacks::LoadDirectory(languagesDir, report);
            if (!packs.English()) {
                Send(proto::ToLine(proto::FatalMsg{"languages_missing", "no English language pack in languages/"}));
                return 2;
            }

            const rdw::LogFn log = [](rdw::LogLevel l, const std::string& m) {
                Send(proto::ToLine(proto::LogMsg{ToProto(l), m}));
            };
            rdw::LlamaEngine engine(log);
            if (!engine.Load(manifestPath.parent_path() / manifest->file, manifest->contextSize, threads)) {
                Send(proto::ToLine(proto::FatalMsg{"model_load_failed", "the model could not be loaded"}));
                return 3;
            }
            // A pack whose prompt does not fit is left out (logged); only the English pack and
            // the round-trip prompts are required. In game the retries use the default, but a
            // rejected direct path does not go on to the round trip: in the evaluation that
            // second path added 33% to the time for 2 of 135 texts in Portuguese and accepted
            // nothing in English. Texts that start on the round trip (no pack for their
            // language) still use it. Each model answer sends "progress", so the plugin's 120 s
            // deadline counts from the last sign of life of the job, not from its start.
            std::int64_t currentJob = 0;
            rdw::Pipeline pipeline(engine, packs, log, rdw::PipelineOptions{.fallback = false},
                                   [&currentJob] { Send(proto::ToLine(proto::ProgressMsg{currentJob})); });
            if (!pipeline.Ready()) {
                Send(proto::ToLine(proto::FatalMsg{"languages_missing", "the English prompts do not fit the context"}));
                return 2;
            }
            if (!pipeline.Preload()) {
                Send(proto::ToLine(proto::FatalMsg{"model_load_failed", "the prompts could not be evaluated"}));
                return 3;
            }
            Send(proto::ToLine(proto::HelloMsg{proto::kProtocolVersion, manifest->modelId,
                                               rd::EffectivePromptVersion(rdw::kPromptVersion, packs),
                                               engine.Threads()}));

            std::string line;
            while (std::getline(std::cin, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                auto msg = proto::ParseLine(line);
                if (!msg) {
                    Send(proto::ToLine(proto::LogMsg{proto::LogLevel::warn, "malformed message ignored"}));
                    continue;
                }
                if (std::holds_alternative<proto::ShutdownMsg>(*msg)) break;
                if (const auto* job = std::get_if<proto::JobMsg>(&*msg)) {
                    currentJob = job->id;
                    Send(proto::ToLine(pipeline.Process(*job)));
                }
            }
            return 0;
        } catch (const std::exception& ex) {
            Send(proto::ToLine(proto::FatalMsg{"exception", ex.what()}));
            return 4;
        } catch (...) {
            Send(proto::ToLine(proto::FatalMsg{"exception", "unknown"}));
            return 4;
        }
    }

    std::string Narrow(const std::wstring& w) {
        std::string s;
        for (const wchar_t c : w) s += static_cast<char>(c < 128 ? c : '?');
        return s;
    }

    int Usage() {
        std::fprintf(stderr,
                     "usage:\n"
                     "  RemoveDrainsLLM --serve --manifest <model.json> [--threads n]\n"
                     "  RemoveDrainsLLM --eval <descriptions.json> --manifest <model.json> --language <LANG> "
                     "[--detected] [--out report.json] [--threads n] [--max-retries 0-2] [--no-fallback]\n"
                     "  RemoveDrainsLLM --detect <descriptions.json> [--out report.json]\n"
                     "  RemoveDrainsLLM --build-base <descriptions.json> --manifest <model.json> "
                     "--out <descriptions.base.json>\n"
                     "every mode also takes --languages <dir> (default: languages\\ next to the exe)\n");
        return 1;
    }
}

int wmain(int argc, wchar_t** argv) {
    bool serve = false;
    std::optional<std::filesystem::path> evalInput;
    std::optional<std::filesystem::path> detectInput;
    std::optional<std::filesystem::path> buildBaseInput;
    std::filesystem::path languagesDir = DefaultLanguagesDir();
    bool byDetection = false;
    std::optional<std::filesystem::path> manifest;
    std::optional<std::filesystem::path> out;
    std::string language = "ENGLISH";
    int threads = 0;
    rdw::PipelineOptions options;

    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        const bool hasValue = i + 1 < argc;
        if (a == L"--serve") {
            serve = true;
        } else if (a == L"--eval" && hasValue) {
            evalInput = argv[++i];
        } else if (a == L"--detected") {
            byDetection = true;
        } else if (a == L"--detect" && hasValue) {
            detectInput = argv[++i];
        } else if (a == L"--build-base" && hasValue) {
            buildBaseInput = argv[++i];
        } else if (a == L"--languages" && hasValue) {
            languagesDir = argv[++i];
        } else if (a == L"--manifest" && hasValue) {
            manifest = argv[++i];
        } else if (a == L"--out" && hasValue) {
            out = argv[++i];
        } else if (a == L"--language" && hasValue) {
            language = Narrow(argv[++i]);
            for (auto& c : language) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        } else if (a == L"--max-retries" && hasValue) {
            try {
                options.maxRetries = std::stoi(argv[++i]);
            } catch (...) {
                return Usage();
            }
            if (options.maxRetries < 0 || options.maxRetries > rdw::kMaxRetries) return Usage();
        } else if (a == L"--no-fallback") {
            options.fallback = false;
        } else if (a == L"--threads" && hasValue) {
            try {
                threads = std::clamp(std::stoi(argv[++i]), 0, 8);
            } catch (...) {
                threads = 0;
            }
        } else {
            return Usage();
        }
    }
    if (detectInput) {
        const auto packs = rdw::LoadPacksVerbose(languagesDir);
        return packs ? rdw::RunDetect(*detectInput, *packs, out) : 2;
    }
    if (buildBaseInput) {
        if (!manifest || !out) return Usage();
        const auto packs = rdw::LoadPacksVerbose(languagesDir);
        return packs ? rdw::RunBuildBase(*buildBaseInput, *manifest, *out, *packs) : 2;
    }
    if (!manifest) return Usage();
    if (serve) return RunServe(*manifest, threads, languagesDir);
    if (evalInput) {
        const auto packs = rdw::LoadPacksVerbose(languagesDir);
        return packs ? rdw::RunEval(*evalInput, *manifest, language, *packs, byDetection, out, threads, options) : 2;
    }
    return Usage();
}
