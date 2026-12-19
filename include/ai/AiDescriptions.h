#pragma once

// Orchestration of AI-rewritten descriptions: cache, generation, selection, status.

#include <optional>
#include <string>

#include "TextTemplates.h"

namespace AiDescriptions {

    // kDataLoaded, after TextDes::CaptureOriginals(): loads the base cache shipped with the mod
    // (read-only) and, with the AI pack, the local cache, and records the source texts of this
    // session. With the AI off nothing is read. Without the AI pack nothing is written, except in
    // a Debug build (evaluation corpus). Main thread.
    void Init();

    // Starts background generation for missing variants, if the AI is enabled, the AI pack is
    // installed, nothing is running and the worker has not failed this session. Called at
    // kDataLoaded and from the menu's Apply. Main thread.
    void StartGeneration();

    // The accepted AI rewrite for this effect and scales, in the game's encoding, from the local
    // cache, else the base cache (works without the AI pack); nullopt means "use the rule-based
    // text" (data-model.md "Selection at apply time" and feature 004 "Resolve"). Main thread.
    std::optional<std::string> SelectAiText(const TextDes::AffectedEffect& e, const TextDes::ScaleSnapshot& s);

    // Menu status (contracts/config-and-files.md). Any thread.
    // base_only: the AI is on, the AI pack is absent and the base cache is in use.
    enum class State { not_installed, off, generating, ready, stopped, base_only };
    struct StatusInfo {
        State state = State::not_installed;
        int done = 0;               // generating: texts finished in this run
        int total = 0;              // generating: texts queued in this run
        std::size_t rewritten = 0;  // ready/stopped/base_only: accepted rewrites for this session's texts
        std::size_t fallback = 0;   // ready/stopped/base_only: variants that use the rule-based text
    };
    StatusInfo GetStatus();

    // The status as one line, e.g. "AI: generating 37/120". Any thread.
    std::string Status();
}
