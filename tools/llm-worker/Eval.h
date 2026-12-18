#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "Pipeline.h"
#include "rd_shared/LanguagePack.h"

namespace rdw {

    // Reads the language packs of `dir`, printing every error and warning to stderr.
    // nullopt when the English pack is missing.
    std::optional<rd::LanguagePacks> LoadPacksVerbose(const std::filesystem::path& dir);

    // RemoveDrainsLLM.exe --eval <descriptions.json> --manifest <model.json> --language <LANG>
    //                     [--detected] [--languages <dir>] [--out report.json] [--threads n]
    //                     [--max-retries 0-2] [--no-fallback]
    // Runs the entries whose "language" field is LANG, or with --detected the texts the language
    // packs recognize as LANG (each text once), whatever the game labelled them.
    // `--max-retries 0 --no-fallback` reproduces feature 001 (no retries, no second path).
    int RunEval(const std::filesystem::path& corpus, const std::filesystem::path& manifest, const std::string& language,
                const rd::LanguagePacks& packs, bool byDetection, const std::optional<std::filesystem::path>& out,
                int threads, const PipelineOptions& options);

    // RemoveDrainsLLM.exe --detect <descriptions.json> [--languages <dir>] [--out report.json]
    // Language each entry's text is recognized as, compared with the entry's "language" field.
    int RunDetect(const std::filesystem::path& corpus, const rd::LanguagePacks& packs,
                  const std::optional<std::filesystem::path>& out);
}
