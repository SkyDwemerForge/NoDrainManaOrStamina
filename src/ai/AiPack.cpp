#include "ai/AiPack.h"

#include <atomic>

#include "PCH.h"
#include "rd_shared/Manifest.h"

namespace RDDM {
    const std::filesystem::path& _GetThisDllDir();
}

namespace RDDM_AI {
    namespace {
        std::atomic<bool> g_reported{false};

        std::optional<AiPack> NotInstalled(const char* why) {
            if (!g_reported.exchange(true)) {
                spdlog::info("[RD][AI] AI pack not installed: {}", why);
            }
            return std::nullopt;
        }
    }

    std::filesystem::path AiFolder() { return RDDM::_GetThisDllDir() / "RemoveDrains"; }

    std::optional<AiPack> DetectAiPack() {
        try {
            std::error_code ec;
            AiPack pack;
            pack.dir = AiFolder();
            pack.exe = pack.dir / "RemoveDrainsLLM.exe";
            pack.manifest = pack.dir / "model.json";

            if (!std::filesystem::is_regular_file(pack.exe, ec)) return NotInstalled("RemoveDrainsLLM.exe missing");
            const auto manifest = rd::LoadManifest(pack.manifest);
            if (!manifest) return NotInstalled("model.json missing or malformed");

            pack.model =
                pack.dir / std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(manifest->file.data()),
                                                               manifest->file.size()));
            pack.modelId = manifest->modelId;
            pack.promptVersion = manifest->promptVersion;
            pack.bytes = manifest->bytes;
            pack.contextSize = manifest->contextSize;

            const auto size = std::filesystem::file_size(pack.model, ec);
            if (ec) return NotInstalled("model file missing");
            if (size != pack.bytes) return NotInstalled("model file size differs from model.json");

            if (!g_reported.exchange(true)) {
                spdlog::info("[RD][AI] AI pack found: model {}", pack.modelId);
            }
            return pack;
        } catch (...) {
            return NotInstalled("error while reading the AI pack");
        }
    }
}
