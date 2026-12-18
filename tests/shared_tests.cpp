// Unit tests for rd_shared (no game, no llama.cpp). Run: ctest --test-dir build/<preset>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "rd_shared/Hash.h"
#include "rd_shared/LanguagePack.h"
#include "rd_shared/Masking.h"
#include "rd_shared/Protocol.h"
#include "rd_shared/Utf8.h"
#include "rd_shared/Validator.h"
#include "rd_shared/ZeroSet.h"

using namespace rd;

namespace {
    constexpr ZeroSet kStamina = Bit(ScaledEffect::StaminaDrain);
    constexpr ZeroSet kSlow = Bit(ScaledEffect::FrostSlow);
    constexpr ZeroSet kMagicka = Bit(ScaledEffect::MagickaDrain);
    constexpr ZeroSet kBurning = Bit(ScaledEffect::FireBurning);

    // The packs shipped in shared/languages (RD_LANGUAGES_DIR is set by CMake).
    const LanguagePacks& Packs() {
        static const LanguagePacks packs = [] {
            LanguagePacks::LoadReport report;
            return LanguagePacks::LoadDirectory(RD_LANGUAGES_DIR, report);
        }();
        return packs;
    }

    const LanguagePack& En() { return *Packs().English(); }
    const LanguagePack& Pt() { return *Packs().Find("PORTUGUESE"); }

    // rd::Validate, also checking that rd::Check gives the same reason (Check is the detailed
    // form; feature 002 research R2).
    std::optional<RejectReason> ValidateIn(std::string_view orig, std::string_view cand,
                                           std::optional<std::string_view> englishRewrite, ZeroSet zero,
                                           const LanguagePack& lang) {
        const auto reason = rd::Validate(orig, cand, englishRewrite, zero, lang);
        const auto detailed = rd::Check(orig, cand, englishRewrite, zero, lang);
        CHECK(reason == (detailed ? std::optional<RejectReason>{detailed->reason} : std::nullopt));
        return reason;
    }

    // English pack.
    std::optional<RejectReason> Validate(std::string_view orig, std::string_view cand,
                                         std::optional<std::string_view> englishRewrite, ZeroSet zero) {
        return ValidateIn(orig, cand, englishRewrite, zero, En());
    }

    // Detail of the English check ("" when it passes).
    std::string Detail(std::string_view orig, std::string_view cand, ZeroSet zero,
                       std::optional<std::string_view> englishRewrite = std::nullopt) {
        const auto r = rd::Check(orig, cand, englishRewrite, zero, En());
        return r ? r->detail : std::string{"(passed)"};
    }

    ZeroSet MentionedEffects(std::string_view text, ZeroSet among) { return rd::MentionedEffects(text, among, En()); }
}

TEST_CASE("ZeroSet serialize/parse round-trip") {
    for (ZeroSet z = 1; z < 16; ++z) {
        const auto s = Serialize(z);
        const auto back = Parse(s);
        REQUIRE(back.has_value());
        CHECK(*back == z);
    }
    CHECK(Serialize(kStamina | kSlow) == "StaminaDrain+FrostSlow");
    CHECK(Serialize(0).empty());
    CHECK_FALSE(Parse("").has_value());
    CHECK_FALSE(Parse("Nope").has_value());
    CHECK_FALSE(Parse("StaminaDrain+").has_value());
}

TEST_CASE("NonEmptySubsets order: singletons first") {
    const auto subs = NonEmptySubsets(RemovableFor(Element::Frost));
    REQUIRE(subs.size() == 3);
    CHECK(subs[0] == kStamina);
    CHECK(subs[1] == kSlow);
    CHECK(subs[2] == (kStamina | kSlow));
    CHECK(NonEmptySubsets(RemovableFor(Element::Shock)) == std::vector<ZeroSet>{kMagicka});
    CHECK(NonEmptySubsets(0).empty());
}

TEST_CASE("FNV-1a 64") {
    CHECK(Fnv1a64("") == 0xcbf29ce484222325ULL);
    CHECK(ToHex16(Fnv1a64("")) == "cbf29ce484222325");
    CHECK(Fnv1a64("a") == 0xaf63dc4c8601ec8cULL);
    CHECK(FromHex16("cbf29ce484222325") == 0xcbf29ce484222325ULL);
    CHECK_FALSE(FromHex16("XYZ").has_value());
}

TEST_CASE("Mask / Unmask round-trip") {
    const std::string text = "Does <mag> points to Health and Stamina for 5 seconds.";
    const auto m = Mask(text);
    CHECK(m.text == "Does {A} points to Health and Stamina for {B} seconds.");
    REQUIRE(m.values.size() == 2);
    CHECK(m.values[0] == "<mag>");
    CHECK(m.values[1] == "5");
    CHECK(Unmask(m.text, m.values) == text);
    CHECK_FALSE(Unmask("Does {C} points.", m.values).has_value());
    CHECK(Placeholders(m.text) == std::multiset<std::string>{"{A}", "{B}"});
}

TEST_CASE("MaskLike reuses the original's placeholders") {
    const auto m = Mask("Does <mag> points for <dur> seconds and 5 more.");
    CHECK(MaskLike("Does <mag> points and 5 more.", m.values) == "Does {A} points and {C} more.");
    CHECK(MaskLike("For <dur> seconds.", m.values) == "For {B} seconds.");
    CHECK(MaskLike("Does <mag> <mag> points.", m.values) == "Does {A} {D} points.");
    CHECK(MaskLike("Does 7 points.", m.values) == "Does 7 points.");
    const auto s = Mask("Does <mag> points for <dur> seconds and 5 to Stamina.");
    CHECK(Validate(s.text, MaskLike("Does <mag> points for <dur> seconds.", s.values), std::nullopt,
                   Bit(ScaledEffect::StaminaDrain)) == std::nullopt);
}

TEST_CASE("Mask handles decimals and many placeholders") {
    const auto m = Mask("Slows by 2.5 or 3,75 <x>");
    CHECK(m.text == "Slows by {A} or {B} {C}");
    CHECK(PlaceholderName(26) == "AA");
    CHECK(PlaceholderName(27) == "AB");
    std::string many;
    for (int i = 0; i < 30; ++i) many += "<m> ";
    const auto mm = Mask(many);
    CHECK(mm.values.size() == 30);
    CHECK(Unmask(mm.text, mm.values) == many);
}

TEST_CASE("Validator accepts a correct deletion") {
    CHECK_FALSE(Validate("Does {A} points to Health and Stamina.", "Does {A} points to Health.", std::nullopt, kStamina)
                    .has_value());
}

TEST_CASE("Validator rules") {
    const std::string orig = "A blast of cold that does {A} points of frost damage per second to Health and Stamina.";
    CHECK(Validate(orig, "  ", std::nullopt, kStamina) == RejectReason::empty);
    CHECK(Validate(orig, "Cold {A}.", std::nullopt, kStamina) == RejectReason::too_short);
    CHECK(Validate(orig, orig + " More.", std::nullopt, kStamina) == RejectReason::too_long);
    CHECK(Validate(orig, "A blast of cold that does {A} {B} points of frost damage per second to Health.", std::nullopt,
                   kStamina) == RejectReason::placeholder_added);
    CHECK(Validate(orig, "A blast of cold that does points of frost damage per second to Health.", std::nullopt,
                   kStamina) == RejectReason::placeholder_missing);
    CHECK(Validate(orig, "A blast of cold that does {A} points of frost damage per 2 second to Health.", std::nullopt,
                   kStamina) == RejectReason::number_added);
    CHECK(Validate(orig, "An icy gust inflicting {A} chilling harm every moment on Health.", std::nullopt, kStamina) ==
          RejectReason::not_deletion_only);
    CHECK(Validate(orig, "A blast of cold that does {A} points of frost damage per second to Stamina.", std::nullopt,
                   kStamina) == RejectReason::still_mentions_effect);
    CHECK(Validate(orig, "A blast of cold that does {A} points of frost damage per second\nto Health.", std::nullopt,
                   kStamina) == RejectReason::multi_line);
    CHECK(Validate(orig, "A blast of cold that does {A} points of frost damage per second to Health", std::nullopt,
                   kStamina) == RejectReason::multi_line);
}

TEST_CASE("Validator rejects removing an effect that was not zeroed") {
    const std::string orig = "Deals {A} Frost damage to Health and Stamina, and slows the target.";
    // Only the slow is zeroed: dropping the Stamina clause too is wrong.
    CHECK(Validate(orig, "Deals {A} Frost damage to Health.", std::nullopt, kSlow) ==
          RejectReason::removed_kept_effect);
    CHECK_FALSE(Validate(orig, "Deals {A} Frost damage to Health and Stamina.", std::nullopt, kSlow).has_value());
    // Both zeroed: removing both is right.
    CHECK_FALSE(Validate(orig, "Deals {A} Frost damage to Health.", std::nullopt, kStamina | kSlow).has_value());
}

TEST_CASE("Validator rejects losing the damage rate") {
    const std::string orig = "Opponents in melee range take {A} points frost damage and Stamina damage per second.";
    CHECK(Validate(orig, "Opponents in melee range take {A} points frost damage.", std::nullopt, kStamina) ==
          RejectReason::lost_rate);
    CHECK_FALSE(
        Validate(orig, "Opponents in melee range take {A} points frost damage per second.", std::nullopt, kStamina)
            .has_value());
}

TEST_CASE("Validator rejects deleting unrelated words") {
    const std::string shatter =
        "Target takes {A} points of frost damage to health and stamina. Has a chance to shatter enemies below {B} "
        "health.";
    CHECK(Validate(shatter, "Target takes {A} points of frost damage to health.", std::nullopt, kStamina) ==
          RejectReason::removed_unrelated);
    CHECK_FALSE(Validate(shatter,
                         "Target takes {A} points of frost damage to health. Has a chance to shatter enemies "
                         "below {B} health.",
                         std::nullopt, kStamina)
                    .has_value());
    // Only the keyword deleted: the "plus" is left dangling.
    const std::string plus = "Targets take {A} points of frost damage for {B} seconds, plus Stamina damage.";
    CHECK(Validate(plus, "Targets take {A} points of frost damage for {B} seconds, plus damage.", std::nullopt,
                   kStamina) == RejectReason::removed_unrelated);
    CHECK_FALSE(
        Validate(plus, "Targets take {A} points of frost damage for {B} seconds.", std::nullopt, kStamina).has_value());
    // A trailing clause of the kept effect must stay.
    const std::string leaps =
        "Lightning bolt that does {A} points of shock damage to Health and half to Magicka, then leaps to a new "
        "target.";
    CHECK(Validate(leaps, "Lightning bolt that does {A} points of shock damage to Health.", std::nullopt,
                   Bit(ScaledEffect::MagickaDrain)) == RejectReason::removed_unrelated);
    CHECK_FALSE(Validate(leaps,
                         "Lightning bolt that does {A} points of shock damage to Health, then leaps to a new "
                         "target.",
                         std::nullopt, Bit(ScaledEffect::MagickaDrain))
                    .has_value());
    // Fire and slow clauses are whole runs that name the effect.
    CHECK_FALSE(Validate("Burns the target for {A} points. Targets on fire take extra damage.",
                         "Burns the target for {A} points.", std::nullopt, kBurning)
                    .has_value());
    CHECK_FALSE(Validate("Deals {A} Frost damage to Health and Stamina and slows the target for {B} seconds.",
                         "Deals {A} Frost damage to Health and Stamina.", std::nullopt, kSlow)
                    .has_value());
}

TEST_CASE("Validator keyword check uses the English rewrite when given") {
    const std::string orig = "Causa {A} pontos de dano de gelo à Vida e ao Vigor.";
    const std::string cand = "Causa {A} pontos de dano de gelo à Vida.";
    CHECK_FALSE(Validate(orig, cand, std::string_view{"Does {A} frost damage to Health."}, kStamina).has_value());
    CHECK(Validate(orig, cand, std::string_view{"Does {A} frost damage to Health and Stamina."}, kStamina) ==
          RejectReason::still_mentions_effect);
}

TEST_CASE("Keywords match at word start") {
    CHECK(MentionedEffects("and slows the target", kSlow) == kSlow);
    CHECK(MentionedEffects("Targets on fire take extra damage.", kBurning) == kBurning);
    CHECK(MentionedEffects("A burning bolt of fire.", kBurning) == 0);
    CHECK(MentionedEffects("Health and Stamina", kStamina | kMagicka) == kStamina);
    CHECK(MentionedEffects("unstamina", kStamina) == 0);
}

TEST_CASE("RejectReason names round-trip") {
    for (int i = 0; i <= static_cast<int>(RejectReason::timeout); ++i) {
        const auto r = static_cast<RejectReason>(i);
        CHECK(RejectReasonFromString(ToString(r)) == r);
    }
    CHECK(ToString(RejectReason::still_mentions_effect) == "still_mentions_effect");
}

TEST_CASE("UTF-8 validation") {
    CHECK(IsValidUtf8("plain"));
    CHECK(IsValidUtf8("\xC3\xA0 Vida"));       // à
    CHECK_FALSE(IsValidUtf8("\xE0 Vida"));     // cp1252 à
    CHECK_FALSE(IsValidUtf8("\xC3"));          // truncated
    CHECK_FALSE(IsValidUtf8("\xC0\xAF"));      // overlong
    CHECK_FALSE(IsValidUtf8("\xED\xA0\x80"));  // surrogate
}

TEST_CASE("Protocol round-trip") {
    using namespace rd::proto;

    JobMsg job{17, "PORTUGUESE", "Texto <mag>.", {"StaminaDrain", "StaminaDrain+FrostSlow"}, std::nullopt};
    auto parsed = ParseLine(ToLine(job));
    REQUIRE(parsed.has_value());
    REQUIRE(std::holds_alternative<JobMsg>(*parsed));
    const auto& j2 = std::get<JobMsg>(*parsed);
    CHECK(j2.id == 17);
    CHECK(j2.language == "PORTUGUESE");
    CHECK(j2.text == "Texto <mag>.");
    CHECK(j2.variants == job.variants);
    CHECK_FALSE(j2.english.has_value());

    REQUIRE(ParseLine(ToLine(ShutdownMsg{})).has_value());
    CHECK(std::holds_alternative<ShutdownMsg>(*ParseLine(ToLine(ShutdownMsg{}))));

    HelloMsg hello{1, "model", "2026-12-17.1", 4};
    const auto h = ParseLine(ToLine(hello));
    REQUIRE((h && std::holds_alternative<HelloMsg>(*h)));
    CHECK(std::get<HelloMsg>(*h).threads == 4);
    CHECK(std::get<HelloMsg>(*h).promptVersion == "2026-12-17.1");

    ResultMsg res;
    res.id = 3;
    res.english = "English.";
    res.variants["StaminaDrain"] = VariantResult{Status::accepted, "Text.", std::nullopt, std::nullopt, 120};
    res.variants["FrostSlow"] = VariantResult{Status::unchanged, std::nullopt, std::nullopt, std::nullopt, 0};
    res.variants["StaminaDrain+FrostSlow"] =
        VariantResult{Status::rejected, std::nullopt, std::nullopt, RejectReason::too_long, 50};
    const auto r = ParseLine(ToLine(res));
    REQUIRE((r && std::holds_alternative<ResultMsg>(*r)));
    const auto& r2 = std::get<ResultMsg>(*r);
    CHECK(r2.english == "English.");
    CHECK(r2.variants.at("StaminaDrain").text == "Text.");
    CHECK(r2.variants.at("StaminaDrain").ms == 120);
    CHECK(r2.variants.at("FrostSlow").status == Status::unchanged);
    CHECK(r2.variants.at("StaminaDrain+FrostSlow").reason == RejectReason::too_long);

    const auto l = ParseLine(ToLine(LogMsg{LogLevel::warn, "hi"}));
    REQUIRE((l && std::holds_alternative<LogMsg>(*l)));
    CHECK(std::get<LogMsg>(*l).level == LogLevel::warn);

    const auto f = ParseLine(ToLine(FatalMsg{"model_load_failed", "x"}));
    REQUIRE((f && std::holds_alternative<FatalMsg>(*f)));
    CHECK(std::get<FatalMsg>(*f).reason == "model_load_failed");
}

TEST_CASE("Protocol rejects malformed input") {
    using namespace rd::proto;
    CHECK_FALSE(ParseLine("").has_value());
    CHECK_FALSE(ParseLine("{not json").has_value());
    CHECK_FALSE(ParseLine("[1,2]").has_value());
    CHECK_FALSE(ParseLine(R"({"type":"unknown"})").has_value());
    CHECK_FALSE(ParseLine(R"({"type":"job","id":"x"})").has_value());
    CHECK_FALSE(ParseLine(R"({"type":"result","id":1,"variants":{"A":{"status":"accepted"}}})").has_value());
    // Invalid UTF-8 never throws when serializing.
    CHECK_FALSE(ToLine(JobMsg{1, "ENGLISH", "bad \xE0 byte", {"StaminaDrain"}, std::nullopt}).empty());
}

TEST_CASE("Language detection tells English from translated text") {
    const auto detect = [](std::string_view t) { return Packs().Detect(t); };
    CHECK(detect("A blast of cold that does <mag> points of damage per second to Health and Stamina.") == "ENGLISH");
    CHECK(detect("Slows Target ") == "ENGLISH");
    CHECK(detect("Summons Dragonborn from the past to fight by the caster's side for a limited time.") == "ENGLISH");
    CHECK(detect("") == "ENGLISH");
    CHECK(detect("<mag>") == "ENGLISH");
    CHECK(detect("Bola de rel\xC3\xA2mpago de movimento lento que atinge causando <mag> de dano \xC3\xA0 "
                 "Sa\xC3\xBA"
                 "de e Magia.") == "PORTUGUESE");
    CHECK(detect("As brasas e as cinzas quentes causam <mag> pontos por segundo.") == "PORTUGUESE");
    CHECK(detect("Causa <mag> de dano \xC3\xA0 Vida e Magicka.") == "PORTUGUESE");
    CHECK(detect("Um fluxo de gelo que causa <mag> pontos de dano de geada \xC3\xA0 Vida e Vigor.") == "PORTUGUESE");
    CHECK(detect("Alvos recebem <mag> pontos de dano por segundo e o dobro desse valor em dano de Vigor.") ==
          "PORTUGUESE");
    // No pack recognizes it: the caller falls back to the game's language.
    CHECK(detect("Lesar Objetivo ").empty());
    CHECK(detect("\xE6\xAF\x8F\xE7\xA7\x92\xE5\xAF\xB9\xE7\x94\x9F\xE5\x91\xBD\xE9\x80\xA0\xE6\x88\x90 "
                 "<mag>")
              .empty());
}

TEST_CASE("Shipped language packs load cleanly") {
    LanguagePacks::LoadReport report;
    const auto packs = LanguagePacks::LoadDirectory(RD_LANGUAGES_DIR, report);
    CHECK(report.errors.empty());
    CHECK(report.warnings.empty());
    REQUIRE(packs.English() != nullptr);
    REQUIRE(packs.Find("PORTUGUESE") != nullptr);
    CHECK(packs.All().front().id == "ENGLISH");
    CHECK(packs.English()->examples.size() == 9);
    CHECK(packs.Find("PORTUGUESE")->examples.size() == 8);
    CHECK(En().RewriteRequest(kStamina | kSlow, "Deals {A}.") ==
          "Remove: Stamina damage; slowing the target\nDescription: Deals {A}.");
    CHECK(Pt().RewriteRequest(kMagicka, "Causa {A}.") ==
          "Remover: dano \xC3\xA0 Magia\nDescri\xC3\xA7\xC3\xA3o: Causa {A}.");
}

TEST_CASE("Portuguese direct path uses Portuguese keywords") {
    const auto& pt = Pt();
    const std::string orig = "Um fluxo de gelo que causa {A} pontos de dano de geada \xC3\xA0 Vida e Vigor.";
    CHECK_FALSE(ValidateIn(orig, "Um fluxo de gelo que causa {A} pontos de dano de geada \xC3\xA0 Vida.", std::nullopt,
                           kStamina, pt)
                    .has_value());
    CHECK(ValidateIn(orig, orig, std::nullopt, kStamina, pt) == RejectReason::still_mentions_effect);
    const std::string fire =
        "Queima o alvo em {A} pontos de dano de fogo. Alvos em chamas recebem dano extra. Invoca um Dremora.";
    CHECK(ValidateIn(fire, "Queima o alvo em {A} pontos de dano de fogo.", std::nullopt, kBurning, pt) ==
          RejectReason::removed_unrelated);
    CHECK_FALSE(
        ValidateIn(fire, "Queima o alvo em {A} pontos de dano de fogo. Invoca um Dremora.", std::nullopt, kBurning, pt)
            .has_value());
    const std::string rate =
        "Rel\xC3\xA2mpago que causa {A} pontos de dano el\xC3\xA9trico \xC3\xA0 Sa\xC3\xBA"
        "de e \xC3\xA0 M\xC3\xA1gicka por segundo.";
    CHECK(ValidateIn(rate,
                     "Rel\xC3\xA2mpago que causa {A} pontos de dano el\xC3\xA9trico \xC3\xA0 Sa\xC3\xBA"
                     "de.",
                     std::nullopt, Bit(ScaledEffect::MagickaDrain), pt) == RejectReason::lost_rate);
}

TEST_CASE("Deleted runs are cut at connectives") {
    const std::string orig = "Causes {A} points of shock damage to Health and Magicka and teleports the target back.";
    CHECK(Validate(orig, "Causes {A} points of shock damage to Health.", std::nullopt,
                   Bit(ScaledEffect::MagickaDrain)) == RejectReason::removed_unrelated);
    CHECK_FALSE(Validate(orig, "Causes {A} points of shock damage to Health and teleports the target back.",
                         std::nullopt, Bit(ScaledEffect::MagickaDrain))
                    .has_value());
}

TEST_CASE("Mirror check on the round trip") {
    const std::string en = "Lava does {A} points of fire damage per second. Targets on fire receive extra damage.";
    const std::string enRw = "Lava does {A} points of fire damage per second.";
    const std::string orig = "Lava causa {A} de dano de fogo por segundo. Alvos em chamas recebem dano extra.";
    CHECK(rd::ValidateMirror(orig, orig, en, enRw) == RejectReason::mirror_mismatch);
    CHECK_FALSE(rd::ValidateMirror(orig, "Lava causa {A} de dano de fogo por segundo.", en, enRw).has_value());
    CHECK(rd::ValidateMirror(orig, "Lava causa {A}.", en, enRw) == RejectReason::mirror_mismatch);
}

TEST_CASE("A drain clause may not take a detail of the kept damage with it") {
    const auto& pt = Pt();
    const std::string area =
        "Fluxo de granizos pesados que causam {A} pontos de dano de geada \xC3\xA0 Vida e Vigor em um pequeno raio.";
    CHECK(ValidateIn(area, "Fluxo de granizos pesados que causam {A} pontos de dano de geada \xC3\xA0 Vida.",
                     std::nullopt, kStamina, pt) == RejectReason::removed_unrelated);
    CHECK_FALSE(ValidateIn(area,
                           "Fluxo de granizos pesados que causam {A} pontos de dano de geada \xC3\xA0 Vida em um "
                           "pequeno raio.",
                           std::nullopt, kStamina, pt)
                    .has_value());
    const std::string dur = "A thin layer of ice does {A} damage to Health and Stamina for {B} seconds.";
    CHECK(Validate(dur, "A thin layer of ice does {A} damage to Health.", std::nullopt, kStamina) ==
          RejectReason::removed_unrelated);
    CHECK_FALSE(Validate(dur, "A thin layer of ice does {A} damage to Health for {B} seconds.", std::nullopt, kStamina)
                    .has_value());
    // Damage words after the keyword are part of the clause.
    CHECK_FALSE(Validate("Targets take {A} points of frost damage, plus Stamina damage.",
                         "Targets take {A} points of frost damage.", std::nullopt, kStamina)
                    .has_value());
}

namespace {
    // A minimal Chinese pack: recognized by script, split into characters.
    constexpr std::string_view kZhPack = R"json({
  "schemaVersion": 1,
  "id": "chinese",
  "detect": { "script": "Han", "minShare": 0.3 },
  "tokenize": "characters",
  "validation": {
    "keywords": { "StaminaDrain": ["耐力"], "FrostSlow": ["减速"], "MagickaDrain": ["魔法"], "FireBurning": ["着火"] },
    "ratePhrase": "每秒",
    "connectives": ["和", "并"],
    "damageWords": ["伤害", "点"]
  },
  "prompt": {
    "system": "删除描述中列出的效果。",
    "removeLabel": "删除：",
    "descriptionLabel": "描述：",
    "effects": { "StaminaDrain": "耐力伤害", "FrostSlow": "减速", "MagickaDrain": "魔法伤害", "FireBurning": "着火额外伤害" },
    "examples": [
      { "remove": ["StaminaDrain"], "description": "每秒对生命和耐力造成{A}点冰霜伤害。", "answer": "每秒对生命造成{A}点冰霜伤害。" }
    ]
  }
})json";

    LanguagePack ZhPack() {
        std::string error;
        auto p = ParseLanguagePack(kZhPack, error);
        INFO(error);
        REQUIRE(p.has_value());
        return *p;
    }

    std::string ParseError(const nlohmann::json& j) {
        std::string error;
        const auto p = ParseLanguagePack(j.dump(), error);
        return p ? std::string{"(parsed)"} : error;
    }
}

TEST_CASE("Language pack parsing") {
    const auto zh = ZhPack();
    CHECK(zh.id == "CHINESE");  // ids are upper case, like sLanguage
    CHECK(zh.tokenization == Tokenization::Characters);
    CHECK(zh.detectScript == "Han");
    CHECK(CheckExamples(zh).empty());

    const auto base = nlohmann::json::parse(kZhPack);
    CHECK(ParseError(nlohmann::json::object()).find("schemaVersion") != std::string::npos);
    auto j = base;
    j["tokenize"] = "letters";
    CHECK(ParseError(j).find("tokenize") != std::string::npos);
    j = base;
    j["validation"]["keywords"].erase("FireBurning");
    CHECK(ParseError(j).find("FireBurning is missing") != std::string::npos);
    j = base;
    j["prompt"]["examples"][0]["remove"] = {"Frost"};
    CHECK(ParseError(j).find("example 1") != std::string::npos);
    j = base;
    j["detect"] = {{"minShare", 0.2}};
    CHECK(ParseError(j).find("detect") != std::string::npos);
    j = base;
    j["detect"]["script"] = "Latin";
    CHECK(ParseError(j).find("script") != std::string::npos);

    // An example whose answer breaks the rules is reported.
    j = base;
    j["prompt"]["examples"][0]["answer"] = "每秒造成{A}点伤害。";
    std::string error;
    const auto bad = ParseLanguagePack(j.dump(), error);
    REQUIRE(bad.has_value());
    REQUIRE(CheckExamples(*bad).size() == 1);
    CHECK(CheckExamples(*bad)[0].find("removed_unrelated") != std::string::npos);
}

TEST_CASE("Characters tokenization validates text without spaces") {
    const auto zh = ZhPack();
    const std::string orig = "每秒对生命和耐力造成{A}点冰霜伤害。";
    CHECK_FALSE(ValidateIn(orig, "每秒对生命造成{A}点冰霜伤害。", std::nullopt, kStamina, zh).has_value());
    CHECK(ValidateIn(orig, orig, std::nullopt, kStamina, zh) == RejectReason::still_mentions_effect);
    CHECK(ValidateIn(orig, "每秒对生命造成{A}点火焰伤害。", std::nullopt, kStamina, zh) ==
          RejectReason::not_deletion_only);
    CHECK(ValidateIn(orig, "对生命造成{A}点冰霜伤害。", std::nullopt, kStamina, zh) == RejectReason::lost_rate);
    const std::string shatter = "每秒对生命和耐力造成{A}点冰霜伤害。有几率冻结敌人。";
    CHECK(ValidateIn(shatter, "每秒对生命造成{A}点冰霜伤害。", std::nullopt, kStamina, zh) ==
          RejectReason::removed_unrelated);
    CHECK_FALSE(
        ValidateIn(shatter, "每秒对生命造成{A}点冰霜伤害。有几率冻结敌人。", std::nullopt, kStamina, zh).has_value());
    // With word tokenization the whole sentence is one "word", so no edit can pass.
    CHECK(ValidateIn(orig, "每秒对生命造成{A}点冰霜伤害。", std::nullopt, kStamina, En()) ==
          RejectReason::not_deletion_only);
}

TEST_CASE("Detection picks the pack that recognizes the text best") {
    LanguagePacks packs;
    REQUIRE(packs.Add(Pt(), "pt"));
    REQUIRE(packs.Add(ZhPack(), "zh"));
    REQUIRE(packs.Add(En(), "en"));
    CHECK_FALSE(packs.Add(En(), "en again"));
    CHECK(packs.All().front().id == "ENGLISH");
    CHECK(packs.Detect("每秒对生命和耐力造成<mag>点冰霜伤害。") == "CHINESE");
    CHECK(packs.Detect("Does <mag> points of frost damage to Health and Stamina.") == "ENGLISH");
    CHECK(packs.Detect("Causa <mag> pontos de dano \xC3\xA0 Vida e ao Vigor.") == "PORTUGUESE");
    CHECK(packs.Detect("Lesar Objetivo ").empty());
}

TEST_CASE("Prompt version follows the language packs") {
    LanguagePacks a;
    REQUIRE(a.Add(En(), "en v1"));
    LanguagePacks b;
    REQUIRE(b.Add(En(), "en v2"));
    LanguagePacks c;
    REQUIRE(c.Add(En(), "en v1"));
    CHECK(a.Hash() != b.Hash());
    CHECK(a.Hash() == c.Hash());
    CHECK(EffectivePromptVersion("", a).empty());
    const auto v = EffectivePromptVersion("2026-12-18.7", a);
    CHECK(v.starts_with("2026-12-18.7+"));
    CHECK(v.size() == std::string_view{"2026-12-18.7+"}.size() + 16);
}

// ---- Feature 002: detailed check (research R2) ----

TEST_CASE("Check names the words involved") {
    const std::string orig = "A blast of cold that does {A} points of frost damage per second to Health and Stamina.";
    CHECK(Detail(orig, "  ", kStamina).empty());
    CHECK(Detail(orig, "Cold {A}.", kStamina).empty());
    CHECK(Detail(orig, orig + " More.", kStamina).empty());
    CHECK(Detail(orig, "A blast of cold that does {A} {B} points of frost damage per second to Health.", kStamina) ==
          "{B}");
    CHECK(Detail(orig, "A blast of cold that does points of frost damage per second to Health.", kStamina) == "{A}");
    CHECK(Detail(orig, "A blast of cold that does {A} points of frost damage per 2 second to Health.", kStamina) ==
          "2");
    CHECK(Detail(orig, "A blast of cold that does {A} points of frost damage per 2.5 second to Health.", kStamina) ==
          "2.5");
    CHECK(Detail(orig, "An icy gust inflicting {A} chilling harm every moment on Health.", kStamina) ==
          "an, icy, gust, inflicting, chilling");
    CHECK(Detail(orig, "A blast of cold that does {A} points of frost damage per second to Stamina.", kStamina) ==
          "Stamina");
    CHECK(
        Detail(orig, "A blast of cold that does {A} points of frost damage per second\nto Health.", kStamina).empty());
    CHECK(Detail(orig, "A blast of cold that does {A} points of frost damage per second to Health.", kStamina) ==
          "(passed)");

    // The kept effect's keyword as the original writes it.
    CHECK(Detail("Deals {A} Frost damage to Health and Stamina, and slows the target.",
                 "Deals {A} Frost damage to Health.", kSlow) == "Stamina");
    CHECK(Detail("Opponents in melee range take {A} points frost damage and Stamina damage per second.",
                 "Opponents in melee range take {A} points frost damage.", kStamina) == "per second");
    // The first deleted stretch that is not about the zeroed effect.
    CHECK(Detail("Target takes {A} points of frost damage to health and stamina. Has a chance to shatter enemies "
                 "below {B} health.",
                 "Target takes {A} points of frost damage to health.",
                 kStamina) == "has a chance to shatter enemies below {B} health");
    CHECK(Detail("Targets take {A} points of frost damage for {B} seconds, plus Stamina damage.",
                 "Targets take {A} points of frost damage for {B} seconds, plus damage.", kStamina) == "stamina");
    // Round trip: the keyword is looked for in the English rewrite.
    CHECK(Detail("Causa {A} pontos de dano de gelo \xC3\xA0 Vida e ao Vigor.", "Causa {A} pontos de dano de gelo.",
                 kStamina, std::string_view{"Does {A} frost damage to Health and Stamina's reserve."}) == "Stamina");
}

TEST_CASE("Check details in the Portuguese and Chinese packs") {
    const auto& pt = Pt();
    const std::string orig = "Um fluxo de gelo que causa {A} pontos de dano de geada \xC3\xA0 Vida e Vigor.";
    REQUIRE(rd::Check(orig, orig, std::nullopt, kStamina, pt).has_value());
    CHECK(rd::Check(orig, orig, std::nullopt, kStamina, pt)->detail == "Vigor");
    const std::string fire =
        "Queima o alvo em {A} pontos de dano de fogo. Alvos em chamas recebem dano extra. Invoca um Dremora.";
    const auto unrelated = rd::Check(fire, "Queima o alvo em {A} pontos de dano de fogo.", std::nullopt, kBurning, pt);
    REQUIRE(unrelated.has_value());
    CHECK(unrelated->reason == RejectReason::removed_unrelated);
    CHECK(unrelated->detail == "invoca um dremora");
    const std::string rate =
        "Rel\xC3\xA2mpago que causa {A} pontos de dano el\xC3\xA9trico \xC3\xA0 Sa\xC3\xBA"
        "de e \xC3\xA0 M\xC3\xA1gicka por segundo.";
    const auto lost = rd::Check(rate,
                                "Rel\xC3\xA2mpago que causa {A} pontos de dano el\xC3\xA9trico \xC3\xA0 Sa\xC3\xBA"
                                "de.",
                                std::nullopt, kMagicka, pt);
    REQUIRE(lost.has_value());
    CHECK(lost->detail == "por segundo");

    const auto zh = ZhPack();
    const std::string zhOrig = "每秒对生命和耐力造成{A}点冰霜伤害。";
    const auto still = rd::Check(zhOrig, zhOrig, std::nullopt, kStamina, zh);
    REQUIRE(still.has_value());
    CHECK(still->reason == RejectReason::still_mentions_effect);
    CHECK(still->detail == "耐力");
}

TEST_CASE("Check detail is cut to 120 bytes at a UTF-8 boundary") {
    const auto& pt = Pt();
    // "abcde " then "ação " (7 bytes) repeated: byte 120 of the detail is the second byte of a "ç".
    std::string unrelated = "abcde ";
    for (int i = 0; i < 30; ++i) unrelated += "a\xC3\xA7\xC3\xA3o ";
    const std::string kept =
        "Uma rajada causa {A} pontos de dano de gelo \xC3\xA0 Vida, \xC3\xA0 Sa\xC3\xBA"
        "de, ao corpo, ao esp\xC3\xADrito e \xC3\xA0 alma do alvo durante muitos e muitos instantes seguidos.";
    const std::string orig = kept + " " + unrelated + "fim.";
    const auto r = rd::Check(orig, kept, std::nullopt, kStamina, pt);
    REQUIRE(r.has_value());
    CHECK(r->reason == RejectReason::removed_unrelated);
    CHECK(r->detail.size() == kMaxDetailBytes - 1);
    CHECK(IsValidUtf8(r->detail));
    CHECK(r->detail.starts_with("abcde a\xC3\xA7\xC3\xA3o a\xC3\xA7\xC3\xA3o"));
    CHECK(r->detail.back() != ' ');
}

TEST_CASE("CheckMirror matches ValidateMirror") {
    const std::string en = "Lava does {A} points of fire damage per second. Targets on fire receive extra damage.";
    const std::string enRw = "Lava does {A} points of fire damage per second.";
    const std::string orig = "Lava causa {A} de dano de fogo por segundo. Alvos em chamas recebem dano extra.";
    for (const std::string cand :
         {orig, std::string{"Lava causa {A} de dano de fogo por segundo."}, std::string{"Lava causa {A}."}}) {
        const auto reason = rd::ValidateMirror(orig, cand, en, enRw);
        const auto detailed = rd::CheckMirror(orig, cand, en, enRw);
        CHECK(reason == (detailed ? std::optional<RejectReason>{detailed->reason} : std::nullopt));
        if (detailed) CHECK(detailed->detail.empty());
    }
}

TEST_CASE("Protocol 2: retry fields and progress") {
    using namespace rd::proto;
    CHECK(kProtocolVersion == 2);

    VariantResult v{Status::accepted, "Texto.", "Text.", std::nullopt, 900};
    v.path = Path::round_trip;
    v.attempts = 2;
    v.previous = PathOutcome{Path::direct, 3, RejectReason::lost_rate};
    v.candidate = "masked";
    v.history.push_back(Attempt{Path::direct, "rewrite", "first", "x", Rejection{RejectReason::lost_rate, "por"}});
    const auto j = ToJson(v);
    CHECK(j.at("path") == "round_trip");
    CHECK(j.at("attempts") == 2);
    CHECK(j.at("previous").at("reason") == "lost_rate");
    CHECK_FALSE(j.contains("history"));
    CHECK_FALSE(j.contains("candidate"));
    const auto back = VariantFromJson(j);
    REQUIRE(back.has_value());
    CHECK(back->path == Path::round_trip);
    CHECK(back->attempts == 2);
    REQUIRE(back->previous.has_value());
    CHECK(back->previous->path == Path::direct);
    CHECK(back->previous->attempts == 3);
    CHECK(back->previous->reason == RejectReason::lost_rate);
    CHECK(back->history.empty());

    // A 001-era variant has none of the fields and still loads.
    const auto old = VariantFromJson(nlohmann::json::parse(R"({"status":"accepted","text":"T.","ms":5})"));
    REQUIRE(old.has_value());
    CHECK_FALSE(old->path.has_value());
    CHECK_FALSE(old->attempts.has_value());
    CHECK_FALSE(old->previous.has_value());

    // Invalid retry fields are dropped, the variant is kept.
    const auto bad = VariantFromJson(nlohmann::json::parse(
        R"({"status":"rejected","reason":"too_long","path":"sideways","attempts":0,
            "previous":{"path":"direct","attempts":"x","reason":"lost_rate"}})"));
    REQUIRE(bad.has_value());
    CHECK_FALSE(bad->path.has_value());
    CHECK_FALSE(bad->attempts.has_value());
    CHECK_FALSE(bad->previous.has_value());
    const auto badPrev = VariantFromJson(
        nlohmann::json::parse(R"({"status":"rejected","reason":"too_long","previous":{"path":"direct"}})"));
    REQUIRE(badPrev.has_value());
    CHECK_FALSE(badPrev->previous.has_value());
    CHECK(VariantFromJson(nlohmann::json::parse(R"({"status":"rejected","reason":"too_long","previous":7})"))
              .has_value());

    ResultMsg res;
    res.id = 9;
    res.variants["StaminaDrain"] = v;
    const auto parsed = ParseLine(ToLine(res));
    REQUIRE((parsed && std::holds_alternative<ResultMsg>(*parsed)));
    CHECK(std::get<ResultMsg>(*parsed).variants.at("StaminaDrain").previous->attempts == 3);

    CHECK(ToLine(ProgressMsg{17}) == "{\"id\":17,\"type\":\"progress\"}\n");
    const auto p = ParseLine(ToLine(ProgressMsg{17}));
    REQUIRE((p && std::holds_alternative<ProgressMsg>(*p)));
    CHECK(std::get<ProgressMsg>(*p).id == 17);
    CHECK_FALSE(ParseLine(R"({"type":"progress"})").has_value());
}

// ---- Feature 002: feedback sentences (contracts/language-pack-feedback.md) ----

TEST_CASE("Built-in feedback messages") {
    const auto& w = BuiltInFeedback();
    CHECK(FeedbackMessage(w, {RejectReason::still_mentions_effect, "Stamina"}) ==
          "Your answer still mentions \"Stamina\". Remove that part. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::removed_kept_effect, "Magicka"}) ==
          "You removed \"Magicka\", which must stay. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::lost_rate, "per second"}) ==
          "You lost \"per second\". Keep it. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::removed_unrelated, "then leaps"}) ==
          "You deleted \"then leaps\", which is unrelated to the removed effect. Keep it. Write the corrected "
          "description only.");
    CHECK(FeedbackMessage(w, {RejectReason::not_deletion_only, "icy, gust"}) ==
          "You added words: icy, gust. Only delete words. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::number_added, "2"}) ==
          "You added the number 2. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::placeholder_missing, "{B}"}) ==
          "You dropped {B}. Keep every marker like {A}. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::placeholder_added, "{C}"}) ==
          "You created {C}. Use only the markers of the original. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::too_long, ""}) ==
          "Your answer is longer than the original. Only delete words. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::too_short, ""}) ==
          "You deleted too much. Remove only the part about the effect. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::empty, ""}) ==
          "Your answer was empty. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::multi_line, ""}) ==
          "Answer in one line that ends like the original. Write the corrected description only.");
    CHECK(FeedbackMessage(w, {RejectReason::mirror_mismatch, ""}) ==
          "Delete the same part the English edit deleted, nothing more. Write the corrected description only.");
    // Every reason a pack must cover has a built-in sentence.
    for (const auto r : FeedbackReasons()) CHECK(w.reasons.contains(r));
}

TEST_CASE("Feedback detail is inserted literally, once") {
    const auto msg = FeedbackMessage(BuiltInFeedback(), {RejectReason::removed_unrelated, "{A} and {detail}"});
    CHECK(msg ==
          "You deleted \"{A} and {detail}\", which is unrelated to the removed effect. Keep it. Write the corrected "
          "description only.");
    // A wording without the reason falls back to the built-in template (mirror_mismatch on a pack).
    FeedbackWording pt{"Escreva.", {{RejectReason::lost_rate, "Perdeu \"{detail}\"."}}};
    CHECK(FeedbackMessage(pt, {RejectReason::lost_rate, "por segundo"}) == "Perdeu \"por segundo\". Escreva.");
    CHECK(FeedbackMessage(pt, {RejectReason::mirror_mismatch, ""}) ==
          "Delete the same part the English edit deleted, nothing more. Escreva.");
}

TEST_CASE("Correctable reasons") {
    CHECK(FeedbackReasons().size() == 12);
    for (const auto r : FeedbackReasons()) CHECK(IsCorrectable(r));
    CHECK(IsCorrectable(RejectReason::mirror_mismatch));
    CHECK_FALSE(IsCorrectable(RejectReason::translation_failed));
    CHECK_FALSE(IsCorrectable(RejectReason::worker_error));
    CHECK_FALSE(IsCorrectable(RejectReason::timeout));
    CHECK(std::ranges::find(FeedbackReasons(), RejectReason::mirror_mismatch) == FeedbackReasons().end());
}

namespace {
    nlohmann::json ValidFeedback() {
        nlohmann::json reasons = nlohmann::json::object();
        for (const auto r : FeedbackReasons()) {
            const bool noDetail = r == RejectReason::too_long || r == RejectReason::too_short ||
                                  r == RejectReason::empty || r == RejectReason::multi_line;
            reasons[std::string(ToString(r))] = noDetail ? "固定。" : "细节：{detail}。";
        }
        return {{"retry", "只写改正后的描述。"}, {"reasons", reasons}};
    }
}

TEST_CASE("Language pack feedback parsing") {
    const auto base = nlohmann::json::parse(kZhPack);

    // Absent: valid, built-in English.
    const auto zh = ZhPack();
    CHECK_FALSE(zh.feedback.has_value());
    CHECK(&FeedbackFor(zh) == &BuiltInFeedback());

    // Valid: all 12 keys.
    auto j = base;
    j["feedback"] = ValidFeedback();
    std::string error;
    const auto withFb = ParseLanguagePack(j.dump(), error);
    INFO(error);
    REQUIRE(withFb.has_value());
    REQUIRE(withFb->feedback.has_value());
    CHECK(&FeedbackFor(*withFb) == &*withFb->feedback);
    CHECK(FeedbackMessage(FeedbackFor(*withFb), {RejectReason::lost_rate, "每秒"}) ==
          "细节：每秒。 只写改正后的描述。");

    const auto errorOf = [&](auto&& edit) {
        auto k = base;
        k["feedback"] = ValidFeedback();
        edit(k["feedback"]);
        return ParseError(k);
    };
    CHECK(errorOf([](auto& f) { f["reasons"].erase("lost_rate"); }).find("feedback.reasons.lost_rate") !=
          std::string::npos);
    CHECK(errorOf([](auto& f) { f["reasons"]["mirror_mismatch"] = "x"; }).find("feedback.reasons.mirror_mismatch") !=
          std::string::npos);
    CHECK(errorOf([](auto& f) { f["reasons"]["nope"] = "x"; }).find("feedback.reasons.nope") != std::string::npos);
    CHECK(errorOf([](auto& f) { f["reasons"]["number_added"] = ""; }).find("feedback.reasons.number_added") !=
          std::string::npos);
    CHECK(errorOf([](auto& f) { f["reasons"]["number_added"] = 3; }).find("feedback.reasons.number_added") !=
          std::string::npos);
    CHECK(errorOf([](auto& f) {
              f["reasons"]["lost_rate"] = "{detail} {detail}";
          }).find("feedback.reasons.lost_rate") != std::string::npos);
    for (const char* key : {"too_long", "empty", "too_short", "multi_line"}) {
        CHECK(errorOf([&](auto& f) {
                  f["reasons"][key] = "x {detail}";
              }).find(std::string("feedback.reasons.") + key) != std::string::npos);
    }
    CHECK(errorOf([](auto& f) { f["retry"] = ""; }).find("feedback.retry") != std::string::npos);
    CHECK(errorOf([](auto& f) { f.erase("retry"); }).find("feedback.retry") != std::string::npos);
    CHECK(errorOf([](auto& f) { f.erase("reasons"); }).find("feedback.reasons") != std::string::npos);
    j = base;
    j["feedback"] = "texto";
    CHECK(ParseError(j).find("feedback") != std::string::npos);
}

TEST_CASE("Shipped Portuguese pack has its own feedback") {
    const auto& pt = Pt();
    REQUIRE(pt.feedback.has_value());
    CHECK(pt.feedback->reasons.size() == 12);
    CHECK(FeedbackMessage(FeedbackFor(pt), {RejectReason::lost_rate, "por segundo"}) ==
          "Voc\xC3\xAA perdeu \"por segundo\". Mantenha. Escreva s\xC3\xB3 a descri\xC3\xA7\xC3\xA3o corrigida.");
    CHECK_FALSE(En().feedback.has_value());
}

TEST_CASE("Round trip of a text with a pack also passes the pack's direct check") {
    // Two edits the round trip accepted in the 002 PT-BR evaluation that were wrong (SC-003).
    const auto& pt = Pt();
    const std::string spike =
        "Uma estaca de gelo que causa {A} pontos de dano g\xC3\xA9lido \xC3\xA0 Sa\xC3\xBA"
        "de e Vigor e reduz a velocidade do alvo por {B} segundos.";
    const std::string spikeEn =
        "A frost club that does {A} points of cold damage to Health and Stamina, and reduces the target's speed by "
        "{B} seconds.";
    const std::string spikeEnRw =
        "A frost club that does {A} points of cold damage to Health and reduces the target's speed by {B} seconds.";
    const std::string spikeEdit =
        "Um feiti\xC3\xA7o que causa {A} pontos de dano g\xC3\xA9lido \xC3\xA0 Sa\xC3\xBA"
        "de e Vigor e reduz a velocidade do alvo por {B} segundos.";
    CHECK_FALSE(CheckRoundTrip(spike, spikeEdit, spikeEn, spikeEnRw, kStamina, En(), nullptr).has_value());
    const auto still = CheckRoundTrip(spike, spikeEdit, spikeEn, spikeEnRw, kStamina, En(), &pt);
    REQUIRE(still.has_value());
    CHECK(still->reason == RejectReason::still_mentions_effect);
    CHECK(still->detail == "Vigor");

    const std::string bolt =
        "Rel\xC3\xA2mpago que causa {A} pontos de dano de choque \xC3\xA0 Vida e Magicka por segundo.";
    const std::string boltEn =
        "A lightning bolt that does {A} points of shock damage per second to Health and Magicka.";
    const std::string boltEnRw = "A lightning bolt that does {A} points of shock damage per second to Health.";
    const std::string boltEdit = "Um rel\xC3\xA2mpago que causa {A} pontos de dano de choque \xC3\xA0 Vida.";
    CHECK_FALSE(CheckRoundTrip(bolt, boltEdit, boltEn, boltEnRw, kMagicka, En(), nullptr).has_value());
    const auto rate = CheckRoundTrip(bolt, boltEdit, boltEn, boltEnRw, kMagicka, En(), &pt);
    REQUIRE(rate.has_value());
    CHECK(rate->reason == RejectReason::lost_rate);

    // A right edit passes all three checks.
    const std::string boltGood = "Rel\xC3\xA2mpago que causa {A} pontos de dano de choque \xC3\xA0 Vida por segundo.";
    CHECK_FALSE(CheckRoundTrip(bolt, boltGood, boltEn, boltEnRw, kMagicka, En(), &pt).has_value());
}
