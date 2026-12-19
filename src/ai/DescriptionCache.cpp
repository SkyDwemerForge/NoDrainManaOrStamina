#include "ai/DescriptionCache.h"

#include <windows.h>

#include <fstream>
#include <iterator>

#include "PCH.h"

namespace AiDescriptions {

    namespace {
        bool WriteAtomically(const std::filesystem::path& path, const std::string& data) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            auto tmp = path;
            tmp += L".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out) return false;
                out.write(data.data(), static_cast<std::streamsize>(data.size()));
                if (!out) return false;
            }
            if (std::filesystem::exists(path, ec)) {
                if (::ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr,
                                   nullptr)) {
                    return true;
                }
            }
            return ::MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        }
    }

    void DescriptionCache::Load(const std::filesystem::path& path, std::string_view expectedModelId,
                                std::string_view expectedPromptVersion, const rd::LanguagePacks& packs) {
        file_ = rd::CacheFile{};
        try {
            std::error_code ec;
            if (!std::filesystem::exists(path, ec)) return;
            std::ifstream in(path, std::ios::binary);
            if (!in) return;
            const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};

            rd::ParseReport report;
            auto parsed = rd::ParseCacheFile(text, rd::CacheKind::local, packs, report);
            switch (report.outcome) {
                case rd::ParseReport::Outcome::not_json:
                    spdlog::warn("[RD][AI] descriptions.json is not valid JSON; ignored and rebuilt.");
                    return;
                case rd::ParseReport::Outcome::unknown_schema:
                    spdlog::warn("[RD][AI] descriptions.json has an unknown schemaVersion; ignored and rebuilt.");
                    return;
                case rd::ParseReport::Outcome::wrong_kind:
                    spdlog::warn("[RD][AI] descriptions.json is a base cache; ignored and rebuilt.");
                    return;
                case rd::ParseReport::Outcome::ok:
                    break;
            }
            if (!parsed) return;
            file_ = std::move(*parsed);
            file_.effects.clear();  // regenerated each launch
            if (report.droppedEntries) {
                spdlog::warn("[RD][AI] descriptions.json: {} malformed entries ignored.", report.droppedEntries);
            }

            const bool modelChanged = !expectedModelId.empty() && file_.modelId != expectedModelId;
            const bool promptChanged = !expectedPromptVersion.empty() && file_.promptVersion != expectedPromptVersion;
            if (modelChanged || promptChanged) {
                if (!file_.modelId.empty()) {
                    spdlog::info("[RD][AI] Model or prompt version changed; cached rewrites discarded.");
                }
                file_.DropAllVariants();
                file_.modelId = std::string(expectedModelId);
                file_.promptVersion = std::string(expectedPromptVersion);
            }
        } catch (...) {
            file_ = rd::CacheFile{};
            spdlog::warn("[RD][AI] descriptions.json could not be read; ignored and rebuilt.");
        }
    }

    bool DescriptionCache::Save(const std::filesystem::path& path,
                                const std::map<std::string, std::uint64_t>& effects) const {
        if (path.filename() == std::filesystem::path(kBaseCacheFileName)) {
            spdlog::error("[RD][AI] Refused to write the base cache {}.", path.string());
            return false;
        }
        try {
            rd::CacheFile out;
            out.kind = rd::CacheKind::local;
            out.modelId = file_.modelId;
            out.promptVersion = file_.promptVersion;
            out.entries = file_.entries;
            out.effects = effects;
            if (!WriteAtomically(path, rd::ToJson(out))) {
                spdlog::error("[RD][AI] Could not write {}.", path.string());
                return false;
            }
            return true;
        } catch (const std::exception& ex) {
            spdlog::error("[RD][AI] Could not save descriptions.json: {}", ex.what());
            return false;
        } catch (...) {
            return false;
        }
    }

    void DescriptionCache::SetHeader(std::string modelId, std::string promptVersion) {
        file_.modelId = std::move(modelId);
        file_.promptVersion = std::move(promptVersion);
    }

    BaseLoad LoadBase(const std::filesystem::path& path, const rd::LanguagePacks& packs) {
        BaseLoad out;
        try {
            std::error_code ec;
            if (!std::filesystem::exists(path, ec)) return out;  // absent
            out.state = BaseState::unreadable;
            if (!packs.English()) {
                out.reason = "no language packs";
                return out;
            }
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                out.reason = "cannot open the file";
                return out;
            }
            const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            auto parsed = rd::ParseCacheFile(text, rd::CacheKind::base, packs, out.report);
            switch (out.report.outcome) {
                case rd::ParseReport::Outcome::not_json:
                    out.reason = "not JSON";
                    return out;
                case rd::ParseReport::Outcome::unknown_schema:
                    out.reason = "unknown schemaVersion";
                    return out;
                case rd::ParseReport::Outcome::wrong_kind:
                    out.reason = "not a base cache";
                    return out;
                case rd::ParseReport::Outcome::ok:
                    break;
            }
            if (!parsed) {
                out.reason = "not JSON";
                return out;
            }
            out.cache = std::move(*parsed);
            out.state = BaseState::loaded;
        } catch (...) {
            out = BaseLoad{};
            out.state = BaseState::unreadable;
            out.reason = "read error";
        }
        return out;
    }
}
