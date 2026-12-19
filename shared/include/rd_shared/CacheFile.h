#pragma once

// Description cache files: the player's local cache (descriptions.json, read and written by the
// plugin) and the base cache shipped with the mod (descriptions.base.json, read-only).
// specs/001-ai-spell-descriptions/contracts/description-cache.md,
// specs/004-prebuilt-description-cache/contracts/base-cache-file.md and data-model.md.
// Pure data and functions, no game dependency; nothing here throws.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rd_shared/LanguagePack.h"
#include "rd_shared/Protocol.h"
#include "rd_shared/ZeroSet.h"

namespace rd {

    // Where a source text comes from: a game description, or the rule-based text of a mixed
    // combination (a frost scale neither 0 nor 1).
    enum class Source { game, rules };

    struct TextEntry {
        std::string language;
        std::uint64_t textHash{0};
        std::string original;  // UTF-8 source text
        Source source{Source::game};
        ZeroSet removable{0};
        std::optional<std::string> english;
        std::map<ZeroSet, proto::VariantResult> variants;

        // Non-empty subsets of `removable` with no stored variant.
        [[nodiscard]] std::vector<ZeroSet> MissingVariants() const;
    };

    enum class CacheKind { local, base };

    struct CacheFile {
        using Key = std::pair<std::string, std::uint64_t>;  // (language, textHash)

        CacheKind kind{CacheKind::local};
        std::string modelId;
        std::string promptVersion;
        std::map<Key, TextEntry> entries;
        std::map<std::string, std::uint64_t> effects;  // local only: EffectKey -> textHash

        [[nodiscard]] TextEntry* Find(const std::string& language, std::uint64_t hash);
        [[nodiscard]] const TextEntry* Find(const std::string& language, std::uint64_t hash) const;
        TextEntry& Upsert(const std::string& language, std::uint64_t hash);
        void DropAllVariants();
        [[nodiscard]] std::size_t VariantCount() const noexcept;
    };

    struct ParseReport {
        enum class Outcome { ok, not_json, unknown_schema, wrong_kind };
        Outcome outcome{Outcome::ok};
        std::size_t droppedEntries{0};   // malformed, or hash not matching the text
        std::size_t droppedVariants{0};  // bad key, failing the check, or transient (base only)
    };

    // Parses a cache file as `expected`. A missing "kind" reads as local. An accepted variant that
    // fails Revalidate with `packs` is dropped (treated as missing). For a base file, "effects" is
    // ignored and transient rejections are dropped. nullopt unless the outcome is ok.
    std::optional<CacheFile> ParseCacheFile(std::string_view json, CacheKind expected, const LanguagePacks& packs,
                                            ParseReport& report);

    // UTF-8, 2-space indentation, '\n' at the end. Local: schemaVersion, modelId, promptVersion,
    // entries, effects. Base: the same with "kind": "base" and without effects. Invalid UTF-8 is
    // replaced, never thrown.
    std::string ToJson(const CacheFile& file);

    // A rejection caused by a failed run (timeout, worker_error), not an answer about the text.
    // It is not a result for Resolve or Settled, in either cache (data-model.md "Transient result").
    [[nodiscard]] bool IsTransient(const proto::VariantResult& v) noexcept;

    // The base entry for a session text: same key and byte-identical original text (FR-005).
    [[nodiscard]] const TextEntry* BaseEntryFor(const CacheFile& base, std::string_view language, std::uint64_t hash,
                                                std::string_view original);

    // FR-004: the local variant for `z` unless it is transient, else the base variant, else nullptr.
    // Either entry may be nullptr.
    [[nodiscard]] const proto::VariantResult* Resolve(const TextEntry* local, const TextEntry* base, ZeroSet z);

    // FR-006: true when generation must skip combination `z`. The rule: local has [z] and it is not
    // transient -> true; base [z] accepted or unchanged -> true; base [z] rejected and not transient
    // and baseFile.modelId == runningModel and baseFile.promptVersion == runningPrompt -> true;
    // otherwise false. `local` and `base` may be nullptr; `baseFile` is the file `base` belongs to.
    [[nodiscard]] bool Settled(const TextEntry* local, const TextEntry* base, const CacheFile& baseFile, ZeroSet z,
                               std::string_view runningModel, std::string_view runningPrompt);

    // The non-empty subsets of the session entry's `removable` that are not Settled, in
    // NonEmptySubsets order. `session` is the local entry of the text.
    [[nodiscard]] std::vector<ZeroSet> Unsettled(const TextEntry& session, const TextEntry* base,
                                                 const CacheFile& baseFile, std::string_view runningModel,
                                                 std::string_view runningPrompt);

    struct BuildReport {
        std::size_t readTexts{0};
        std::size_t readResults{0};
        std::size_t keptTexts{0};
        std::size_t keptResults{0};
        std::size_t leftOutVersion{0};    // the file's model or prompt version is not the current one
        std::size_t leftOutInvalid{0};    // accepted but failing Revalidate
        std::size_t leftOutTransient{0};  // timeout or worker_error
        std::map<std::string, std::size_t> keptTextsPerLanguage;
    };

    // FR-009, data-model.md "Build-base transformation": a base cache holding the local cache's
    // results when its header is the current version (otherwise nothing), without failing or
    // transient results, entries left without variants, or effects. Header = current version.
    [[nodiscard]] CacheFile BuildBase(const CacheFile& local, std::string_view currentModel,
                                      std::string_view currentPrompt, const LanguagePacks& packs, BuildReport& report);

    // Re-validates a variant text against its source with the shared validator (both unmasked):
    // with the pack of the entry's language when there is one and no English rewrite (direct
    // path), else with the English pack plus the mirror check (round trip). nullopt when valid,
    // else the reason; worker_error when the needed pack is not loaded.
    std::optional<RejectReason> Revalidate(const TextEntry& entry, ZeroSet zero, std::string_view text,
                                           std::optional<std::string_view> englishRewrite, const LanguagePacks& packs);
}
