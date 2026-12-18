#pragma once
#include <atomic>
#include <filesystem>

namespace RDDM {
    struct ScalingConfig {
        std::atomic<float> frostSlow{1.0f};
        std::atomic<float> frostStamina{1.0f};
        std::atomic<float> shockMagicka{1.0f};
        std::atomic<float> fireBurning{1.0f};

        // [AI] (contracts/config-and-files.md)
        std::atomic<bool> aiEnabled{true};  // use AI-rewritten descriptions when the AI pack is installed
        std::atomic<int> aiThreads{0};      // worker CPU threads, 0..8; 0 = automatic

        // [Costs] Balance (specs/003 contracts/config-and-ui.md): adjust spell costs to the scales
        std::atomic<bool> balanceCosts{true};

        static constexpr int kMaxAiThreads = 8;

        void Load();
        void Save() const;

    private:
        static std::filesystem::path IniPath();
    };

    ScalingConfig& GetScaling();
}
