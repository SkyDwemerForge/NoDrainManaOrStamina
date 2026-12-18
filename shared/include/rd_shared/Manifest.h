#pragma once

// AI pack manifest, model.json (contracts/config-and-files.md).

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace rd {

    struct ModelManifest {
        std::string modelId;
        std::string file;  // model file name, relative to the manifest's folder
        std::uint64_t bytes{0};
        int contextSize{1024};
        std::string promptVersion;  // optional; written by tools/package-ai-pack.ps1
    };

    // nullopt when the file is missing or malformed. Never throws.
    inline std::optional<ModelManifest> LoadManifest(const std::filesystem::path& path) noexcept {
        try {
            std::ifstream in(path, std::ios::binary);
            if (!in) return std::nullopt;
            const auto j = nlohmann::json::parse(in);
            ModelManifest m;
            m.modelId = j.at("modelId").get<std::string>();
            m.file = j.at("file").get<std::string>();
            m.bytes = j.at("bytes").get<std::uint64_t>();
            m.contextSize = j.value("contextSize", 1024);
            m.promptVersion = j.value("promptVersion", std::string{});
            if (m.modelId.empty() || m.file.empty() || m.contextSize < 256) return std::nullopt;
            // The model must sit next to the manifest.
            if (std::filesystem::path(m.file).has_parent_path()) return std::nullopt;
            return m;
        } catch (...) {
            return std::nullopt;
        }
    }
}
