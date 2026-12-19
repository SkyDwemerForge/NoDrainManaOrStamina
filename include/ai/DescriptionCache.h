#pragma once

// descriptions.json (contracts/description-cache.md): file I/O, version checks and logs around
// rd::CacheFile (shared/include/rd_shared/CacheFile.h). Not thread-safe: callers hold a lock.

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include "rd_shared/CacheFile.h"
#include "rd_shared/LanguagePack.h"

namespace AiDescriptions {

    using rd::Revalidate;
    using rd::Source;
    using rd::TextEntry;

    class DescriptionCache {
    public:
        using Key = rd::CacheFile::Key;  // (language, textHash)

        // Loads the file and applies the contract's rules: an unparsable file, an unknown
        // schemaVersion or a base cache is ignored; a modelId/promptVersion different from the
        // installed one drops every variant (an empty expected value is not compared); an entry
        // whose hash does not match its text is dropped; accepted variants that fail validation
        // (with `packs`) are dropped. Never throws.
        void Load(const std::filesystem::path& path, std::string_view expectedModelId,
                  std::string_view expectedPromptVersion, const rd::LanguagePacks& packs);

        // Atomic write (tmp file + replace). Returns false on failure. Never throws.
        bool Save(const std::filesystem::path& path, const std::map<std::string, std::uint64_t>& effects) const;

        TextEntry* Find(const std::string& language, std::uint64_t hash) { return file_.Find(language, hash); }
        const TextEntry* Find(const std::string& language, std::uint64_t hash) const {
            return file_.Find(language, hash);
        }
        TextEntry& Upsert(const std::string& language, std::uint64_t hash) { return file_.Upsert(language, hash); }

        void DropAllVariants() { file_.DropAllVariants(); }
        void SetHeader(std::string modelId, std::string promptVersion);
        [[nodiscard]] const std::string& ModelId() const noexcept { return file_.modelId; }
        [[nodiscard]] const std::string& PromptVersion() const noexcept { return file_.promptVersion; }

        std::map<Key, TextEntry>& Entries() noexcept { return file_.entries; }
        const std::map<Key, TextEntry>& Entries() const noexcept { return file_.entries; }

    private:
        rd::CacheFile file_;
    };

    // File name of the base cache shipped with the mod (contracts/base-cache-file.md). The plugin
    // never writes, renames or deletes it (FR-002); DescriptionCache::Save refuses this name.
    inline constexpr std::wstring_view kBaseCacheFileName = L"descriptions.base.json";

    enum class BaseState { absent, unreadable, loaded };

    struct BaseLoad {
        BaseState state{BaseState::absent};
        std::string reason;  // unreadable: "not JSON", "unknown schemaVersion", "not a base cache", "no language packs"
        rd::CacheFile cache;
        rd::ParseReport report;
    };

    // Reads the base cache (std::ifstream only; never written). Never throws.
    BaseLoad LoadBase(const std::filesystem::path& path, const rd::LanguagePacks& packs);
}
