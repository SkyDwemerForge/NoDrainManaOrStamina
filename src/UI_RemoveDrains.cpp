#include "UI_RemoveDrains.h"

#include "SKSEMenuFramework.h"
#include "ScalingConfig.h"
#include "SpellCosts.h"
#include "TextTemplates.h"
#include "ai/AiDescriptions.h"

using RDDM::GetScaling;

namespace {
    constexpr ImGuiMCP::ImVec4 kBusy{1.0f, 0.8f, 0.3f, 1.0f};
    constexpr ImGuiMCP::ImVec4 kDone{0.45f, 0.85f, 0.45f, 1.0f};
    constexpr ImGuiMCP::ImVec4 kFailed{1.0f, 0.45f, 0.4f, 1.0f};

    // AI status (contracts/config-and-files.md): a progress bar while the worker runs, then a
    // clear "done" (or "stopped early") so the player knows when every description is final.
    void DrawAiStatus() {
        using AiDescriptions::State;
        const auto s = AiDescriptions::GetStatus();
        const std::string line = AiDescriptions::Status();
        switch (s.state) {
            case State::generating: {
                ImGuiMCP::TextColored(kBusy, "%s", line.c_str());
                const float fraction = s.total > 0 ? static_cast<float>(s.done) / static_cast<float>(s.total) : 0.0f;
                const std::string overlay = fmt::format("{}/{}", s.done, s.total);
                ImGuiMCP::ProgressBar(fraction, ImGuiMCP::ImVec2{220.0f, 0.0f}, overlay.c_str());
                ImGuiMCP::TextDisabled("Descriptions update in game as each one finishes.");
                break;
            }
            case State::ready:
                ImGuiMCP::TextColored(kDone, "%s", line.c_str());
                ImGuiMCP::TextDisabled("Done: every description is up to date.");
                break;
            case State::base_only:
                ImGuiMCP::TextColored(kDone, "%s", line.c_str());
                ImGuiMCP::TextDisabled(
                    "From the mod's prebuilt descriptions. Install the AI pack to rewrite the rest.");
                break;
            case State::stopped:
                ImGuiMCP::TextColored(kFailed, "%s", line.c_str());
                ImGuiMCP::TextDisabled("The worker stopped (see RemoveDrains.log); the rest use the rule-based text.");
                break;
            case State::off:
            case State::not_installed:
            default:
                ImGuiMCP::TextDisabled("%s", line.c_str());
                break;
        }
    }
}

void __stdcall RDDM_UI::DrawScales() {
    ImGuiMCP::TextUnformatted("RVDME: Scaling");
    ImGuiMCP::Separator();

    auto& cfg = GetScaling();

    auto slider = [](const char* label, std::atomic<float>& ref) {
        float v = ref.load(std::memory_order_relaxed);
        ImGuiMCP::SetNextItemWidth(220.0f);
        bool changed = ImGuiMCP::SliderFloat(label, &v, 0.0f, 2.0f, "%.1f");
        if (changed) {
            v = std::clamp(v, 0.0f, 2.0f);
            ref.store(v, std::memory_order_relaxed);
        }
        return changed;
    };

    static bool pending = false;
    bool dirty = false;

    dirty |= slider("Frost: Slow", cfg.frostSlow);
    dirty |= slider("Frost: Stamina drain", cfg.frostStamina);
    dirty |= slider("Shock: Magicka drain", cfg.shockMagicka);
    dirty |= slider("Fire: Burning DoT", cfg.fireBurning);

    // Spell costs (specs/003 contracts/config-and-ui.md)
    bool balance = cfg.balanceCosts.load(std::memory_order_relaxed);
    if (ImGuiMCP::Checkbox("Balance spell costs", &balance)) {
        cfg.balanceCosts.store(balance, std::memory_order_relaxed);
        dirty = true;
    }
    if (ImGuiMCP::IsItemHovered()) {
        ImGuiMCP::SetTooltip(
            "Spells cost less when you lower their effects and more when you raise them. Off: vanilla costs.");
    }

    // AI descriptions (contracts/config-and-files.md)
    ImGuiMCP::Spacing();
    bool aiOn = cfg.aiEnabled.load(std::memory_order_relaxed);
    if (ImGuiMCP::Checkbox("AI descriptions", &aiOn)) {
        cfg.aiEnabled.store(aiOn, std::memory_order_relaxed);
        dirty = true;
    }
    int threads = std::clamp(cfg.aiThreads.load(std::memory_order_relaxed), 0, RDDM::ScalingConfig::kMaxAiThreads);
    ImGuiMCP::SetNextItemWidth(220.0f);
    if (ImGuiMCP::SliderInt("AI worker threads", &threads, 0, RDDM::ScalingConfig::kMaxAiThreads,
                            threads == 0 ? "auto" : "%d")) {
        cfg.aiThreads.store(std::clamp(threads, 0, RDDM::ScalingConfig::kMaxAiThreads), std::memory_order_relaxed);
        dirty = true;
    }
    DrawAiStatus();

    if (dirty) pending = true;

    if (pending) {
        ImGuiMCP::SameLine();
        ImGuiMCP::TextDisabled("(pending)");
    }

    ImGuiMCP::Spacing();
    ImGuiMCP::BeginDisabled(!pending);
    bool pressed = ImGuiMCP::Button("Apply changes", ImGuiMCP::ImVec2{140.0f, 0.0f});
    ImGuiMCP::EndDisabled();
    if (pressed) {
        cfg.Save();
        // Starts generation for missing variants when the AI is on (no restart needed), then
        // applies whatever is available now; later results are applied as they arrive.
        AiDescriptions::StartGeneration();
        TextDes::ApplyDVME_TextTemplates();
        // Spell data is written on the game's main thread (research.md R7).
        if (auto* task = SKSE::GetTaskInterface()) {
            task->AddTask([] { SpellCosts::Apply(); });
        } else {
            spdlog::warn("[RD][Costs] No SKSE task interface; spell costs update on the next load.");
        }

        pending = false;

        ImGuiMCP::SameLine();
        ImGuiMCP::TextDisabled("✓ applied");
    }

    ImGuiMCP::Separator();
    ImGuiMCP::TextDisabled("Tip: 0.0 remove, 1.0 normal, 2.0 double.");
}

void RDDM_UI::Register() {
    if (!SKSEMenuFramework::IsInstalled()) return;
    SKSEMenuFramework::SetSection("Remove Vanilla Destruction Magic Effects");
    SKSEMenuFramework::AddSectionItem("Scaling", RDDM_UI::DrawScales);
}
