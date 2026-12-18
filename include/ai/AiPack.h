#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace RDDM_AI {

    // The optional AI pack installed under SKSE/Plugins/RemoveDrains/ (contracts/config-and-files.md).
    struct AiPack {
        std::filesystem::path dir;
        std::filesystem::path exe;
        std::filesystem::path manifest;
        std::filesystem::path model;
        std::string modelId;
        std::string promptVersion;  // from model.json when the packager wrote it; may be empty
        std::uint64_t bytes{0};
        int contextSize{0};
    };

    // Folder for the AI pack and the description cache, next to the DLL.
    std::filesystem::path AiFolder();

    // nullopt unless the exe, model.json and the model file exist and the model's size equals
    // `bytes`. Logs the reason once per session when the pack is not usable. Never throws.
    std::optional<AiPack> DetectAiPack();
}
