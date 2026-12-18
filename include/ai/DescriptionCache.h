#pragma once

// descriptions.json (contracts/description-cache.md). Not thread-safe: callers hold a lock.

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "rd_shared/LanguagePack.h"
#include "rd_shared/Protocol.h"
#include "rd_shared/ZeroSet.h"

namespace AiDescriptions {

    enum class Source { game, rules };

    struct TextEntry {
        std::string language;
        std::uint64_t textHash{0};
        std::string original;  // UTF-8 source text
        Source source{Source::game};
        rd::ZeroSet removable{0};
        std::optional<std::string> english;
        std::map<rd::ZeroSet, rd::proto::VariantResult> variants;

        // Non-empty subsets of `removable` with no stored variant.
        [[nodiscard]] std::vector<rd::ZeroSet> MissingVariants() const;
    };

    class DescriptionCache {
    public:
        using Key = std::pair<std::string, std::uint64_t>;  // (language, textHash)

        // Loads the file and applies the contract's rules: an unparsable file or an unknown
        // schemaVersion is ignored; a modelId/promptVersion different from the installed one
        // drops every variant (an empty expected value is not compared); an entry whose hash does
        // not match its text is dropped; accepted variants that fail validation (with `packs`)
        // are dropped. Never throws.
        void Load(const std::filesystem::path& path, std::string_view expectedModelId,
                  std::string_view expectedPromptVersion, const rd::LanguagePacks& packs);

        // Atomic write (tmp file + replace). Returns false on failure. Never throws.
        bool Save(const std::filesystem::path& path, const std::map<std::string, std::uint64_t>& effects) const;

        TextEntry* Find(const std::string& language, std::uint64_t hash);
        const TextEntry* Find(const std::string& language, std::uint64_t hash) const;
        TextEntry& Upsert(const std::string& language, std::uint64_t hash);

        void DropAllVariants();
        void SetHeader(std::string modelId, std::string promptVersion);
        [[nodiscard]] const std::string& ModelId() const noexcept { return modelId_; }
        [[nodiscard]] const std::string& PromptVersion() const noexcept { return promptVersion_; }

        std::map<Key, TextEntry>& Entries() noexcept { return entries_; }
        const std::map<Key, TextEntry>& Entries() const noexcept { return entries_; }

    private:
        std::string modelId_;
        std::string promptVersion_;
        std::map<Key, TextEntry> entries_;
    };

    // Re-validates a variant text against its source with the shared validator (both unmasked):
    // with the pack of the entry's language when there is one and no English rewrite (direct
    // path), else with the English pack plus the mirror check (round trip). nullopt when valid,
    // else the reason; worker_error when the needed pack is not loaded.
    std::optional<rd::RejectReason> Revalidate(const TextEntry& entry, rd::ZeroSet zero, std::string_view text,
                                               std::optional<std::string_view> englishRewrite,
                                               const rd::LanguagePacks& packs);
}
