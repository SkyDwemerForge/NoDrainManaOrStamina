#include "BuildBase.h"

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// clang-format on

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "Prompts.h"
#include "rd_shared/CacheFile.h"
#include "rd_shared/Manifest.h"

namespace rdw {
    namespace {
        std::string Utf8(const std::filesystem::path& p) {
            const auto u8 = p.u8string();
            return {reinterpret_cast<const char*>(u8.data()), u8.size()};
        }

        bool SameFile(const std::filesystem::path& a, const std::filesystem::path& b) {
            std::error_code ec1;
            std::error_code ec2;
            const auto ca = std::filesystem::weakly_canonical(a, ec1);
            const auto cb = std::filesystem::weakly_canonical(b, ec2);
            if (ec1 || ec2) return a == b;
            return ca == cb;
        }

        bool WriteAtomically(const std::filesystem::path& path, const std::string& data) {
            std::error_code ec;
            if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
            auto tmp = path;
            tmp += L".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out) return false;
                out.write(data.data(), static_cast<std::streamsize>(data.size()));
                if (!out) return false;
            }
            return ::MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        }
    }

    int RunBuildBase(const std::filesystem::path& input, const std::filesystem::path& manifestPath,
                     const std::filesystem::path& out, const rd::LanguagePacks& packs) {
        if (SameFile(input, out)) {
            std::fprintf(stderr, "[error] --out must not be the input file.\n");
            return 1;
        }
        if (!packs.English()) {
            std::fprintf(stderr, "[error] no English language pack.\n");
            return 2;
        }
        const auto manifest = rd::LoadManifest(manifestPath);
        if (!manifest) {
            std::fprintf(stderr, "[error] %s is missing or malformed.\n", Utf8(manifestPath).c_str());
            return 2;
        }
        const std::string currentModel = manifest->modelId;
        const std::string currentPrompt = rd::EffectivePromptVersion(kPromptVersion, packs);
        std::printf("Current version: %s, prompt %s\n", currentModel.c_str(), currentPrompt.c_str());

        std::string text;
        {
            std::ifstream in(input, std::ios::binary);
            if (!in) {
                std::fprintf(stderr, "[error] cannot read %s.\n", Utf8(input).c_str());
                return 2;
            }
            text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        rd::ParseReport parse;
        const auto local = rd::ParseCacheFile(text, rd::CacheKind::local, packs, parse);
        if (!local) {
            const char* why = parse.outcome == rd::ParseReport::Outcome::wrong_kind       ? "it is a base cache"
                              : parse.outcome == rd::ParseReport::Outcome::unknown_schema ? "unknown schemaVersion"
                                                                                          : "not valid JSON";
            std::fprintf(stderr, "[error] %s is not a local description cache (%s).\n", Utf8(input).c_str(), why);
            return 2;
        }

        rd::BuildReport report;
        const auto base = rd::BuildBase(*local, currentModel, currentPrompt, packs, report);
        // Variants the parser already dropped (bad key or failing the check) were read too.
        const bool sameVersion = local->modelId == currentModel && local->promptVersion == currentPrompt;
        report.readResults += parse.droppedVariants;
        (sameVersion ? report.leftOutInvalid : report.leftOutVersion) += parse.droppedVariants;

        std::printf("Read %zu texts, %zu results from %s\n", report.readTexts, report.readResults,
                    Utf8(input.filename()).c_str());
        if (parse.droppedEntries) std::printf("Skipped %zu malformed entries\n", parse.droppedEntries);
        std::string perLanguage;
        for (const auto& [language, n] : report.keptTextsPerLanguage) {
            perLanguage += (perLanguage.empty() ? "" : ", ") + language + " " + std::to_string(n);
        }
        if (!perLanguage.empty()) perLanguage = " (" + perLanguage + ")";
        std::printf("Kept %zu results for %zu texts%s\n", report.keptResults, report.keptTexts, perLanguage.c_str());
        std::printf("Left out %zu results: %zu older version, %zu failed the check, %zu timeout/worker_error\n",
                    report.leftOutVersion + report.leftOutInvalid + report.leftOutTransient, report.leftOutVersion,
                    report.leftOutInvalid, report.leftOutTransient);
        if (!sameVersion) {
            std::printf(
                "The cache was produced with %s, prompt %s; this worker is %s, prompt %s. Regenerate the cache with an "
                "AI pack built from this worker and these language packs, or run the matching worker.\n",
                local->modelId.c_str(), local->promptVersion.c_str(), currentModel.c_str(), currentPrompt.c_str());
        }
        if (report.keptResults == 0) {
            std::fprintf(stderr, "[error] nothing to keep; %s not written.\n", Utf8(out).c_str());
            return 3;
        }

        const auto json = rd::ToJson(base);
        if (!WriteAtomically(out, json)) {
            std::fprintf(stderr, "[error] could not write %s.\n", Utf8(out).c_str());
            return 4;
        }
        std::printf("Wrote %s (%zu KB)\n", Utf8(out.filename()).c_str(), (json.size() + 1023) / 1024);
        return 0;
    }
}
