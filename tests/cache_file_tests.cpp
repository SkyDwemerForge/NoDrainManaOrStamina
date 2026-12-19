// Unit tests for rd_shared/CacheFile (feature 004, data-model.md). Run: ctest --test-dir build/<preset>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>

#include "rd_shared/CacheFile.h"
#include "rd_shared/Hash.h"

using namespace rd;
using nlohmann::json;

namespace {
    constexpr ZeroSet kStamina = Bit(ScaledEffect::StaminaDrain);
    constexpr ZeroSet kSlow = Bit(ScaledEffect::FrostSlow);

    // The packs shipped in shared/languages (RD_LANGUAGES_DIR is set by CMake).
    const LanguagePacks& Packs() {
        static const LanguagePacks packs = [] {
            LanguagePacks::LoadReport report;
            return LanguagePacks::LoadDirectory(RD_LANGUAGES_DIR, report);
        }();
        return packs;
    }

    // A frost description and valid rewrites for its three combinations.
    const std::string kFrost = "Deals <mag> Frost damage to Health and Stamina, and slows the target.";
    const std::string kNoSlow = "Deals <mag> Frost damage to Health and Stamina.";
    const std::string kNoBoth = "Deals <mag> Frost damage to Health.";
    const std::uint64_t kFrostHash = Fnv1a64(kFrost);

    json Accepted(const std::string& text) { return json{{"status", "accepted"}, {"text", text}, {"ms", 1200}}; }
    json Unchanged(const std::string& text) { return json{{"status", "unchanged"}, {"text", text}, {"ms", 0}}; }
    json Rejected(const std::string& reason) { return json{{"status", "rejected"}, {"reason", reason}, {"ms", 900}}; }

    json Entry(const std::string& original, const json& variants, const std::string& language = "ENGLISH") {
        return json{{"language", language}, {"textHash", ToHex16(Fnv1a64(original))}, {"original", original},
                    {"source", "game"},     {"removable", "StaminaDrain+FrostSlow"},  {"variants", variants}};
    }

    // A cache file; `kind` empty = no "kind" field (files written before feature 004).
    std::string File(const json& entries, const std::string& kind = "", bool withEffects = true,
                     const std::string& model = "model-a", const std::string& prompt = "p1") {
        json root{{"schemaVersion", 1}, {"modelId", model}, {"promptVersion", prompt}, {"entries", entries}};
        if (!kind.empty()) root["kind"] = kind;
        if (withEffects) root["effects"] = json{{"skyrim.esm|02b96b", ToHex16(kFrostHash)}};
        return root.dump(2);
    }

    std::optional<CacheFile> ParseAs(const std::string& text, CacheKind kind, ParseReport& report) {
        return ParseCacheFile(text, kind, Packs(), report);
    }

    std::string Key(ZeroSet z) { return Serialize(z); }
}

TEST_CASE("Cache file: local round trip is byte-identical") {
    const auto text = File(json::array({Entry(kFrost, {{Key(kSlow), Accepted(kNoSlow)},
                                                       {Key(kStamina | kSlow), Accepted(kNoBoth)},
                                                       {Key(kStamina), Rejected("empty")}})}));
    ParseReport report;
    const auto parsed = ParseAs(text, CacheKind::local, report);
    REQUIRE(parsed);
    CHECK(report.outcome == ParseReport::Outcome::ok);
    CHECK(parsed->kind == CacheKind::local);
    CHECK(parsed->VariantCount() == 3);
    CHECK(parsed->effects.size() == 1);
    const auto once = ToJson(*parsed);
    ParseReport again;
    const auto reparsed = ParseAs(once, CacheKind::local, again);
    REQUIRE(reparsed);
    CHECK(ToJson(*reparsed) == once);
    CHECK(once.back() == '\n');
    CHECK(once.find("\"kind\"") == std::string::npos);
}

TEST_CASE("Cache file: kind rules") {
    const auto entries = json::array({Entry(kFrost, {{Key(kSlow), Accepted(kNoSlow)}})});
    ParseReport report;

    SECTION("no kind reads as local") {
        CHECK(ParseAs(File(entries), CacheKind::local, report));
        CHECK(report.outcome == ParseReport::Outcome::ok);
        CHECK_FALSE(ParseAs(File(entries), CacheKind::base, report));
        CHECK(report.outcome == ParseReport::Outcome::wrong_kind);
    }
    SECTION("a base file is not a local cache, and the opposite") {
        CHECK_FALSE(ParseAs(File(entries, "base", false), CacheKind::local, report));
        CHECK(report.outcome == ParseReport::Outcome::wrong_kind);
        CHECK_FALSE(ParseAs(File(entries, "local"), CacheKind::base, report));
        CHECK(report.outcome == ParseReport::Outcome::wrong_kind);
    }
    SECTION("an unknown kind is refused") {
        CHECK_FALSE(ParseAs(File(entries, "other"), CacheKind::local, report));
        CHECK(report.outcome == ParseReport::Outcome::wrong_kind);
    }
}

TEST_CASE("Cache file: unreadable files") {
    ParseReport report;
    CHECK_FALSE(ParseAs("{", CacheKind::base, report));
    CHECK(report.outcome == ParseReport::Outcome::not_json);
    CHECK_FALSE(ParseAs("", CacheKind::base, report));
    CHECK(report.outcome == ParseReport::Outcome::not_json);
    CHECK_FALSE(ParseAs("[1, 2]", CacheKind::local, report));
    CHECK(report.outcome == ParseReport::Outcome::not_json);

    json v2{{"schemaVersion", 2}, {"kind", "base"}, {"entries", json::array()}};
    CHECK_FALSE(ParseAs(v2.dump(), CacheKind::base, report));
    CHECK(report.outcome == ParseReport::Outcome::unknown_schema);
}

TEST_CASE("Cache file: bad entries and variants are dropped") {
    auto tampered = Entry(kFrost, {{Key(kSlow), Accepted(kNoSlow)}});
    tampered["original"] = kFrost + " Edited.";  // hash no longer matches
    const auto text =
        File(json::array({tampered, Entry(kNoSlow, {{Key(kStamina), Accepted("Deals <mag> Frost damage to Health.")},
                                                    // removes the kept Stamina damage: fails the check
                                                    {Key(kSlow), Accepted(kNoBoth)},
                                                    {"NotAnEffect", Accepted(kNoBoth)}})}));
    ParseReport report;
    const auto parsed = ParseAs(text, CacheKind::local, report);
    REQUIRE(parsed);
    CHECK(report.droppedEntries == 1);
    CHECK(report.droppedVariants == 2);
    const auto* e = parsed->Find("ENGLISH", Fnv1a64(kNoSlow));
    REQUIRE(e);
    CHECK(e->variants.size() == 1);
    CHECK(e->variants.contains(kStamina));
}

TEST_CASE("Cache file: base files drop transient rejections and ignore effects") {
    const auto text = File(
        json::array({Entry(kFrost, {{Key(kSlow), Accepted(kNoSlow)},
                                    {Key(kStamina | kSlow), Unchanged(kFrost)},
                                    {Key(kStamina), Rejected("empty")}}),
                     Entry(kNoSlow, {{Key(kStamina), Rejected("timeout")}, {Key(kSlow), Rejected("worker_error")}})}),
        "base", true);
    ParseReport report;
    const auto parsed = ParseAs(text, CacheKind::base, report);
    REQUIRE(parsed);
    CHECK(parsed->kind == CacheKind::base);
    CHECK(parsed->effects.empty());
    CHECK(report.droppedVariants == 2);
    const auto* frost = parsed->Find("ENGLISH", kFrostHash);
    REQUIRE(frost);
    CHECK(frost->variants.size() == 3);
    const auto* noSlow = parsed->Find("ENGLISH", Fnv1a64(kNoSlow));
    REQUIRE(noSlow);
    CHECK(noSlow->variants.empty());
}

TEST_CASE("Cache file: base serialization") {
    ParseReport report;
    const auto parsed = ParseAs(File(json::array({Entry(kFrost, {{Key(kSlow), Accepted(kNoSlow)}})}), "base", false),
                                CacheKind::base, report);
    REQUIRE(parsed);
    const auto out = ToJson(*parsed);
    CHECK(out.find("\"kind\": \"base\"") != std::string::npos);
    CHECK(out.find("\"effects\"") == std::string::npos);
    ParseReport again;
    const auto reparsed = ParseAs(out, CacheKind::base, again);
    REQUIRE(reparsed);
    CHECK(ToJson(*reparsed) == out);
}

// --- US1: applicable base entry and resolution order (data-model.md "Resolve") ---

namespace {
    TextEntry MakeEntry(const std::string& original, std::initializer_list<std::pair<ZeroSet, json>> variants,
                        const std::string& language = "ENGLISH") {
        TextEntry e;
        e.language = language;
        e.textHash = Fnv1a64(original);
        e.original = original;
        e.removable = kStamina | kSlow;
        for (const auto& [z, j] : variants) e.variants.emplace(z, *proto::VariantFromJson(j));
        return e;
    }

    CacheFile BaseWith(TextEntry e, const std::string& model = "model-a", const std::string& prompt = "p1") {
        CacheFile f;
        f.kind = CacheKind::base;
        f.modelId = model;
        f.promptVersion = prompt;
        f.entries.emplace(CacheFile::Key{e.language, e.textHash}, std::move(e));
        return f;
    }
}

TEST_CASE("BaseEntryFor needs the same text and language") {
    const auto base = BaseWith(MakeEntry(kFrost, {{kSlow, Accepted(kNoSlow)}}));
    CHECK(BaseEntryFor(base, "ENGLISH", kFrostHash, kFrost) != nullptr);
    CHECK(BaseEntryFor(base, "ENGLISH", kFrostHash, kFrost + " ") == nullptr);  // same key, other text
    CHECK(BaseEntryFor(base, "PORTUGUESE", kFrostHash, kFrost) == nullptr);
    CHECK(BaseEntryFor(base, "ENGLISH", Fnv1a64(kNoSlow), kNoSlow) == nullptr);
}

TEST_CASE("Resolve: local, then base, then nothing") {
    const auto baseEntry = MakeEntry(kFrost, {{kSlow, Accepted(kNoSlow)}, {kStamina | kSlow, Accepted(kNoBoth)}});

    SECTION("local wins, even a non-transient rejection") {
        const auto local = MakeEntry(kFrost, {{kSlow, Rejected("empty")}});
        const auto* r = Resolve(&local, &baseEntry, kSlow);
        REQUIRE(r);
        CHECK(r->status == proto::Status::rejected);
    }
    SECTION("a local transient rejection is ignored") {
        const auto local =
            MakeEntry(kFrost, {{kSlow, Rejected("timeout")}, {kStamina | kSlow, Rejected("worker_error")}});
        const auto* r = Resolve(&local, &baseEntry, kSlow);
        REQUIRE(r);
        CHECK(r->status == proto::Status::accepted);
        CHECK(*r->text == kNoSlow);
        CHECK(Resolve(&local, nullptr, kStamina | kSlow) == nullptr);
    }
    SECTION("base when local lacks the combination") {
        const auto local = MakeEntry(kFrost, {});
        const auto* r = Resolve(&local, &baseEntry, kStamina | kSlow);
        REQUIRE(r);
        CHECK(*r->text == kNoBoth);
        CHECK(Resolve(nullptr, &baseEntry, kSlow) != nullptr);
    }
    SECTION("neither") {
        CHECK(Resolve(nullptr, &baseEntry, kStamina) == nullptr);
        CHECK(Resolve(nullptr, nullptr, kSlow) == nullptr);
    }
}

// --- US2: what generation skips (data-model.md "Settled") ---

TEST_CASE("Settled: local results") {
    const auto base = BaseWith(MakeEntry(kFrost, {}));
    const auto* be = &base.entries.begin()->second;
    const auto local = MakeEntry(
        kFrost, {{kSlow, Accepted(kNoSlow)}, {kStamina, Rejected("empty")}, {kStamina | kSlow, Rejected("timeout")}});
    CHECK(Settled(&local, be, base, kSlow, "model-a", "p1"));
    CHECK(Settled(&local, be, base, kStamina, "model-a", "p1"));
    CHECK_FALSE(Settled(&local, be, base, kStamina | kSlow, "model-a", "p1"));  // transient: retried
    const auto unchangedLocal = MakeEntry(kFrost, {{kSlow, Unchanged(kFrost)}});
    CHECK(Settled(&unchangedLocal, nullptr, base, kSlow, "model-a", "p1"));
    const auto workerError = MakeEntry(kFrost, {{kSlow, Rejected("worker_error")}});
    CHECK_FALSE(Settled(&workerError, nullptr, base, kSlow, "model-a", "p1"));
}

TEST_CASE("Settled: base results") {
    const auto base = BaseWith(
        MakeEntry(kFrost,
                  {{kSlow, Accepted(kNoSlow)}, {kStamina | kSlow, Unchanged(kFrost)}, {kStamina, Rejected("empty")}}),
        "model-a", "p1");
    const auto* be = &base.entries.begin()->second;

    // accepted and unchanged settle whatever the running version
    CHECK(Settled(nullptr, be, base, kSlow, "model-b", "p9"));
    CHECK(Settled(nullptr, be, base, kStamina | kSlow, "model-b", "p9"));
    // a rejection settles only for the same model and prompt
    CHECK(Settled(nullptr, be, base, kStamina, "model-a", "p1"));
    CHECK_FALSE(Settled(nullptr, be, base, kStamina, "model-b", "p1"));
    CHECK_FALSE(Settled(nullptr, be, base, kStamina, "model-a", "p2"));
    // nothing present
    CHECK_FALSE(Settled(nullptr, nullptr, base, kSlow, "model-a", "p1"));

    // a transient base rejection never settles (normally dropped at parse time)
    auto withTimeout = MakeEntry(kFrost, {{kSlow, Rejected("timeout")}});
    const auto base2 = BaseWith(withTimeout);
    CHECK_FALSE(Settled(nullptr, &base2.entries.begin()->second, base2, kSlow, "model-a", "p1"));
}

TEST_CASE("Unsettled lists the combinations still to generate, in NonEmptySubsets order") {
    const auto base = BaseWith(MakeEntry(kFrost, {{kSlow, Accepted(kNoSlow)}, {kStamina, Rejected("empty")}}));
    const auto* be = &base.entries.begin()->second;
    const auto local = MakeEntry(kFrost, {{kStamina | kSlow, Rejected("timeout")}});

    CHECK(Unsettled(local, be, base, "model-a", "p1") == std::vector<ZeroSet>{kStamina | kSlow});
    CHECK(Unsettled(local, be, base, "model-b", "p1") == std::vector<ZeroSet>{kStamina, kStamina | kSlow});
    const auto empty = MakeEntry(kFrost, {});
    CHECK(Unsettled(empty, nullptr, base, "model-a", "p1") == NonEmptySubsets(kStamina | kSlow));
}

// --- US3: files written by the previous release keep working (FR-008) ---

namespace {
    // Excerpt of a descriptions.json written by the release before feature 004 (one entry, one
    // effect), byte for byte: no "kind", with "effects", variants with "path" and "attempts".
    const std::string kPreviousRelease = R"json({
  "effects": {
    "mysticismmagic.esp|2e886d": "045466b88aa311d8"
  },
  "entries": [
    {
      "language": "ENGLISH",
      "original": "An icy lance that deals <mag> damage to Health and half that to Stamina.",
      "removable": "StaminaDrain+FrostSlow",
      "source": "game",
      "textHash": "045466b88aa311d8",
      "variants": {
        "FrostSlow": {
          "ms": 0,
          "status": "unchanged",
          "text": "An icy lance that deals <mag> damage to Health and half that to Stamina."
        },
        "StaminaDrain": {
          "attempts": 1,
          "ms": 2278,
          "path": "direct",
          "status": "accepted",
          "text": "An icy lance that deals <mag> damage to Health."
        },
        "StaminaDrain+FrostSlow": {
          "attempts": 1,
          "ms": 0,
          "path": "direct",
          "status": "accepted",
          "text": "An icy lance that deals <mag> damage to Health."
        }
      }
    }
  ],
  "modelId": "qwen2.5-1.5b-instruct-q4_k_m",
  "promptVersion": "2026-12-18.8+a94ddd2159d60f60",
  "schemaVersion": 1
}
)json";
}

TEST_CASE("Cache file: a local cache from the previous release parses and round-trips") {
    ParseReport report;
    const auto parsed = ParseAs(kPreviousRelease, CacheKind::local, report);
    REQUIRE(parsed);
    CHECK(report.outcome == ParseReport::Outcome::ok);
    CHECK(report.droppedEntries == 0);
    CHECK(report.droppedVariants == 0);
    CHECK(parsed->kind == CacheKind::local);
    CHECK(parsed->VariantCount() == 3);
    CHECK(parsed->effects.size() == 1);
    CHECK(ToJson(*parsed) == kPreviousRelease);
}

// --- US4: build-base transformation (data-model.md "Build-base transformation") ---

namespace {
    CacheFile LocalWith(std::vector<TextEntry> entries, const std::string& model = "model-a",
                        const std::string& prompt = "p1") {
        CacheFile f;
        f.kind = CacheKind::local;
        f.modelId = model;
        f.promptVersion = prompt;
        for (auto& e : entries) f.entries.emplace(CacheFile::Key{e.language, e.textHash}, std::move(e));
        f.effects["skyrim.esm|02b96b"] = kFrostHash;
        return f;
    }

    std::vector<TextEntry> SampleEntries() {
        auto pt =
            MakeEntry("Causa <mag> de dano \xC3\xA0 Vida e Vigor.", {{kStamina, Rejected("lost_rate")}}, "PORTUGUESE");
        return {MakeEntry(kFrost, {{kSlow, Accepted(kNoSlow)},
                                   {kStamina | kSlow, Accepted(kNoBoth)},
                                   {kStamina, Rejected("timeout")}}),
                MakeEntry(kNoSlow, {{kStamina, Rejected("worker_error")},
                                    {kSlow, Accepted(kNoBoth)}}),  // fails the check: removes kept Stamina
                MakeEntry(kNoBoth, {}),                            // no variant at all
                std::move(pt)};
    }
}

TEST_CASE("BuildBase keeps current results and reports what it left out") {
    BuildReport report;
    const auto base = BuildBase(LocalWith(SampleEntries()), "model-a", "p1", Packs(), report);

    CHECK(base.kind == CacheKind::base);
    CHECK(base.modelId == "model-a");
    CHECK(base.promptVersion == "p1");
    CHECK(base.effects.empty());
    CHECK(report.readTexts == 4);
    CHECK(report.readResults == 6);
    CHECK(report.keptResults == 3);
    CHECK(report.keptTexts == 2);
    CHECK(report.leftOutVersion == 0);
    CHECK(report.leftOutInvalid == 1);
    CHECK(report.leftOutTransient == 2);
    CHECK(report.keptTextsPerLanguage == std::map<std::string, std::size_t>{{"ENGLISH", 1}, {"PORTUGUESE", 1}});

    REQUIRE(base.entries.size() == 2);
    const auto* frost = base.Find("ENGLISH", kFrostHash);
    REQUIRE(frost);
    CHECK(frost->variants.size() == 2);
    CHECK_FALSE(frost->variants.contains(kStamina));
    CHECK(base.Find("ENGLISH", Fnv1a64(kNoSlow)) == nullptr);
    CHECK(base.Find("ENGLISH", Fnv1a64(kNoBoth)) == nullptr);
}

TEST_CASE("BuildBase leaves out everything from another version") {
    for (const auto& [model, prompt] : {std::pair{"model-b", "p1"}, std::pair{"model-a", "p2"}}) {
        BuildReport report;
        const auto base = BuildBase(LocalWith(SampleEntries()), model, prompt, Packs(), report);
        CHECK(report.keptResults == 0);
        CHECK(report.keptTexts == 0);
        CHECK(report.leftOutVersion == 6);
        CHECK(base.entries.empty());
    }
}

TEST_CASE("BuildBase output is deterministic and parses as a base cache") {
    BuildReport r1;
    BuildReport r2;
    const auto a = ToJson(BuildBase(LocalWith(SampleEntries()), "model-a", "p1", Packs(), r1));
    const auto b = ToJson(BuildBase(LocalWith(SampleEntries()), "model-a", "p1", Packs(), r2));
    CHECK(a == b);
    ParseReport report;
    const auto parsed = ParseAs(a, CacheKind::base, report);
    REQUIRE(parsed);
    CHECK(report.droppedVariants == 0);
    CHECK(parsed->VariantCount() == 3);
    CHECK(a.find("skyrim.esm") == std::string::npos);  // nothing about the load order
}
