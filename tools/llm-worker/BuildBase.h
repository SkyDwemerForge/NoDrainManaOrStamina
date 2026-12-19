#pragma once

#include <filesystem>

#include "rd_shared/LanguagePack.h"

namespace rdw {

    // RemoveDrainsLLM.exe --build-base <descriptions.json> --manifest <model.json>
    //                     --out <descriptions.base.json> [--languages <dir>]
    // Turns the author's local cache into the base cache shipped with the mod
    // (specs/004-prebuilt-description-cache/contracts/build-base-cli.md). Does not load the model.
    // Exit codes: 0 written, 1 usage, 2 unreadable input or no English pack, 3 nothing to keep,
    // 4 output not written.
    int RunBuildBase(const std::filesystem::path& input, const std::filesystem::path& manifest,
                     const std::filesystem::path& out, const rd::LanguagePacks& packs);
}
