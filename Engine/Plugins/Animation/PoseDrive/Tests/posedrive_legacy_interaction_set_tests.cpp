// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_takedown_set.h"
#include "posedrive_interaction_variants.h"
#include "posedrive_interaction_document.h"
#include "posedrive_takedown_document.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <gtest/gtest.h>

namespace AE::PoseDrive {
namespace {

TraversalCondition Range(const std::string& name, const double min, const double max) {
    TraversalCondition condition;
    condition.name = name;
    condition.hasMin = condition.hasMax = true;
    condition.min = min;
    condition.max = max;
    return condition;
}

TakedownRow MakeRow(const std::string& id, const double bearingMin, const double bearingMax) {
    TakedownRow row;
    row.id = id;
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = id;
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", id + "-a", PlanarPose{{0.0F, 0.0F, 0.5F}, 0.0F}, {InteractionContact{"hand", {0.2F, 1.2F, 0.6F}}}},
                      InteractionRole{"target", id + "-v", PlanarPose{{0.0F, 0.0F, -0.5F}, 3.14159F}, {InteractionContact{"neck", {0.0F, 1.5F, 0.4F}}}}};
    row.pair.links = {ContactLink{"actor", "hand", "target", "neck", 1.0F}};
    row.pair.start = {Range("partner.distance", 0.0, 2.0), Range("partner.bearing", bearingMin, bearingMax)};
    row.pair.correction = CorrectionWindow{0.0F, 0.5F};
    row.anchor = AnchorSide::Victim;
    row.toleranceGround = 0.4F;
    row.toleranceTurn = 0.5F;
    row.exit.victim = Handoff{HandoffKind::Clip, "slump", 0.2F, {}};
    row.interrupted.victim = Handoff{HandoffKind::Ragdoll, {}, 0.0F, {0.0F, 1.0F, 3.0F}};
    return row;
}

TakedownSet MakeSet() {
    TakedownSet set;
    set.id = "silent";
    set.rows = {MakeRow("rear", 2.5, 3.14), MakeRow("front", -0.5, 0.5)};
    return set;
}

TEST(TakedownSetTest, AGoodSetIsValidAndRoundTripsThroughJson) {
    const TakedownSet set = MakeSet();
    ASSERT_EQ(ValidateTakedownSet(set), "");
    TakedownSet back;
    const InteractionResult result = ParseTakedownSet(WriteTakedownSetJson(set), back);
    ASSERT_TRUE(result.IsValid()) << result.field << ": " << result.message;
    EXPECT_EQ(back, set);
    ASSERT_NE(FindRow(back, "rear"), nullptr);
    EXPECT_EQ(FindRow(back, "rear")->pair.id, "rear");
    EXPECT_EQ(FindRow(back, "nothing"), nullptr);
}

TEST(TakedownSetTest, TheLibraryIsSavedWithTheSetAndCheckedForASafePath) {
    TakedownSet set = MakeSet();
    set.library = "Animations/moves.acast";
    ASSERT_EQ(ValidateTakedownSet(set), "");
    TakedownSet back;
    ASSERT_TRUE(ParseTakedownSet(WriteTakedownSetJson(set), back).IsValid());
    EXPECT_EQ(back.library, set.library);
    EXPECT_EQ(WriteTakedownSetJson(MakeSet()).find("library"), std::string::npos) << "none is not written";
    EXPECT_EQ(LibraryPathProblem(""), "");
    EXPECT_NE(LibraryPathProblem("/abs/moves.acast"), "");
    EXPECT_NE(LibraryPathProblem("a/../moves.acast"), "");
    EXPECT_NE(LibraryPathProblem("Animations/moves.json"), "");
    EXPECT_NE(LibraryPathProblem(std::string("a\n.acast")), "");
    EXPECT_NE(LibraryPathProblem(std::string(300, 'a') + ".acast"), "");
    set.library = "../x.acast";
    EXPECT_NE(ValidateTakedownSet(set), "");
}

TEST(InteractionVariantsTest, ExplicitExportCopiesSavedRowsAndNeverReplacesAssets) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("posedrive-export-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(fs::create_directory(root));
    struct Cleanup final {
        const fs::path& path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{root};
    const fs::path source = root / "Legacy.asset";
    const fs::path dest = root / "Legacy.interaction.asset";
    TakedownSet legacySet = MakeSet();
    legacySet.library = "Animations/moves.acast";
    const std::string legacy = WriteTakedownSetJson(legacySet);
    { std::ofstream file(source, std::ios::binary); file << legacy; }
    const auto read = [](const fs::path& path) {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>{file}, {});
    };
    DocumentIo io;
    io.read = [&](const std::string& path, const std::uint32_t kind) -> std::optional<std::string> {
        if (kind == kPoseTakedownKind && PathFromUtf8(path) == source) return read(source);
        if (kind == kPoseInteractionKind) return read(PathFromUtf8(path));
        return std::nullopt;
    };
    io.write = [](const std::string& path, const std::uint32_t kind, const std::string& payload) {
        if (kind != kPoseInteractionKind) return false;
        std::ofstream file(PathFromUtf8(path), std::ios::binary);
        return static_cast<bool>(file << payload);
    };
    // Reject an ID collision without even staging a destination.
    EXPECT_FALSE(ExportLegacyInteractionCopy(io, source, [](const auto& id) { return id == "silent"; }).IsOk());
    EXPECT_FALSE(fs::exists(dest));
    const auto unused = [](const auto&) { return false; };
    { std::ofstream file(dest, std::ios::binary); file << "another asset"; }
    EXPECT_FALSE(ExportLegacyInteractionCopy(io, source, unused).IsOk());
    EXPECT_EQ(read(dest), "another asset");
    EXPECT_EQ(read(source), legacy);

    ASSERT_TRUE(fs::remove(dest));
    DocumentIo racing = io;
    racing.write = [&](const std::string& path, const std::uint32_t kind, const std::string& payload) {
        std::ofstream file(dest, std::ios::binary);
        file << "concurrent asset";
        file.close();
        return io.write(path, kind, payload);
    };
    EXPECT_FALSE(ExportLegacyInteractionCopy(racing, source, unused).IsOk());
    EXPECT_EQ(read(dest), "concurrent asset");
    ASSERT_TRUE(fs::remove(dest));

    DocumentIo corrupt = io;
    corrupt.write = [&](const std::string& path, const std::uint32_t kind, const std::string&) {
        return io.write(path, kind, "incomplete");
    };
    EXPECT_FALSE(ExportLegacyInteractionCopy(corrupt, source, unused).IsOk());
    EXPECT_FALSE(fs::exists(dest));

    fs::path createdPath;
    const auto copied = ExportLegacyInteractionCopy(io, source, unused, &createdPath);
    ASSERT_TRUE(copied.IsOk()) << copied.message;
    EXPECT_EQ(createdPath, dest);
    InteractionVariants expected, actual;
    ASSERT_TRUE(ImportLegacyDirectedInteraction(legacy, expected).IsValid());
    ASSERT_TRUE(ParseInteractionVariants(read(dest), actual).IsValid());
    EXPECT_EQ(actual, expected);
    EXPECT_EQ(read(source), legacy);
    EXPECT_EQ(std::distance(fs::directory_iterator(root), {}), 2);
}

TEST(InteractionVariantsTest, ImportsLegacyRowsWithTheirOriginalPairAndExitData) {
    TakedownSet legacy = MakeSet();
    legacy.library = "Animations/moves.acast";
    legacy.rows[1].anchor = AnchorSide::Attacker;
    legacy.rows[1].exit.attacker = Handoff{HandoffKind::Clip, "follow-up", 0.35F, {}};
    InteractionVariants converted;
    ASSERT_TRUE(ImportLegacyDirectedInteraction(WriteTakedownSetJson(legacy), converted).IsValid());
    EXPECT_EQ(converted.id, legacy.id);
    EXPECT_EQ(converted.library, legacy.library);
    ASSERT_EQ(converted.variants.size(), legacy.rows.size());
    for (std::size_t i = 0; i < legacy.rows.size(); ++i) {
        const auto& original = legacy.rows[i];
        const auto& variant = converted.variants[i];
        EXPECT_EQ(variant.pair, original.pair);
        ASSERT_TRUE(variant.directed.has_value());
        const auto& directed = *variant.directed;
        EXPECT_EQ(directed.initiator, original.attacker);
        EXPECT_EQ(directed.recipient, original.victim);
        EXPECT_FLOAT_EQ(directed.approachDistanceTolerance, original.toleranceGround);
        EXPECT_FLOAT_EQ(directed.approachAngleTolerance, original.toleranceTurn);
        EXPECT_EQ(directed.completed.recipient.kind, InteractionExitKind::Clip);
        EXPECT_EQ(directed.completed.recipient.clip, original.exit.victim.clip);
        EXPECT_FLOAT_EQ(directed.completed.recipient.blendSeconds, original.exit.victim.blend);
        EXPECT_EQ(directed.interrupted.recipient.kind, InteractionExitKind::Ragdoll);
        EXPECT_EQ(directed.interrupted.recipient.impulse, original.interrupted.victim.impulse);
    }
    EXPECT_EQ(converted.variants[0].directed->anchor, InteractionAnchor::Recipient);
    EXPECT_EQ(converted.variants[1].directed->anchor, InteractionAnchor::Initiator);
    EXPECT_EQ(converted.variants[1].directed->completed.initiator.clip, "follow-up");
    const InteractionVariants before = converted;
    EXPECT_FALSE(ImportLegacyDirectedInteraction(R"({"schemaVersion":9})", converted).IsValid());
    EXPECT_EQ(converted, before);
}

TEST(InteractionVariantsTest, ImportsSingleInteractionAsOneUndirectedVariant) {
    InteractionSet pair = MakeSet().rows.front().pair;
    pair.library = "Animations/moves.acast";
    const std::string serialized = WriteInteractionSetJson(pair);
    InteractionVariants converted;
    ASSERT_TRUE(ImportSingleInteraction(serialized, converted).IsValid());
    EXPECT_EQ(converted.id, pair.id);
    EXPECT_EQ(converted.library, pair.library);
    ASSERT_EQ(converted.variants.size(), 1U);
    EXPECT_FALSE(converted.variants.front().directed.has_value());
    pair.library.clear();
    EXPECT_EQ(converted.variants.front().pair, pair);
    const InteractionVariants before = converted;
    EXPECT_FALSE(ImportSingleInteraction("not JSON", converted).IsValid());
    EXPECT_EQ(converted, before);
}

TEST(InteractionVariantsTest, VersionTwoRoundTripsMixedVariantsWithoutLegacyPublicNames) {
    InteractionVariants original;
    ASSERT_TRUE(ImportLegacyDirectedInteraction(WriteTakedownSetJson(MakeSet()), original).IsValid());
    InteractionSet regular = original.variants.front().pair;
    regular.id = "regular";
    original.variants.push_back({regular, std::nullopt});
    const std::string json = WriteInteractionVariantsJson(original);
    ASSERT_FALSE(json.empty());
    EXPECT_EQ(json.find("\"attacker\""), std::string::npos);
    EXPECT_EQ(json.find("\"victim\""), std::string::npos);
    InteractionVariants loaded;
    ASSERT_TRUE(ParseInteractionVariants(json, loaded).IsValid());
    EXPECT_EQ(loaded, original);
    ASSERT_TRUE(ParseInteractionVariants(WriteInteractionSetJson(regular), loaded).IsValid());
    EXPECT_EQ(loaded.variants, (std::vector<InteractionVariant>{{regular, std::nullopt}}));
}

TEST(InteractionVariantsTest, RejectsDuplicateIdsInvalidDirectedInputsAndUnknownVersions) {
    InteractionVariants asset;
    ASSERT_TRUE(ImportLegacyDirectedInteraction(WriteTakedownSetJson(MakeSet()), asset).IsValid());
    asset.variants.push_back(asset.variants.front());
    EXPECT_NE(ValidateInteractionVariants(asset).find("duplicate"), std::string::npos);
    EXPECT_TRUE(WriteInteractionVariantsJson(asset).empty());
    asset.variants.pop_back();
    asset.variants[0].directed->recipient = asset.variants[0].directed->initiator;
    EXPECT_FALSE(ValidateInteractionVariants(asset).empty());
    InteractionVariants loaded = asset;
    EXPECT_FALSE(ParseInteractionVariants(R"({"schemaVersion":3})", loaded).IsValid());
    EXPECT_FALSE(ParseInteractionVariants(R"({"schemaVersion":2,"id":"test","library":"","variants":[null]})", loaded).IsValid());
    EXPECT_EQ(loaded, asset);
}

TEST(InteractionVariantsTest, GraphSelectionSupportsBothKindsAndPreservesOrdinaryDefaults) {
    InteractionVariants asset;
    ASSERT_TRUE(ImportLegacyDirectedInteraction(WriteTakedownSetJson(MakeSet()), asset).IsValid());
    ASSERT_EQ(asset.variants.size(), 2U);
    EXPECT_EQ(FindInteractionGraphVariant(asset, ""), nullptr);
    EXPECT_EQ(FindInteractionGraphVariant(asset, "front"), &asset.variants[1]);
    EXPECT_EQ(FindInteractionGraphVariant(asset, "missing"), nullptr);
    auto ordinary = asset.variants.front();
    ordinary.pair.id = "regular";
    ordinary.directed.reset();
    asset.variants.push_back(ordinary);
    EXPECT_EQ(FindInteractionGraphVariant(asset, ""), &asset.variants[2]);
    EXPECT_EQ(FindInteractionGraphVariant(asset, "rear"), &asset.variants[0]);
    EXPECT_EQ(FindInteractionGraphVariant(asset, "regular"), &asset.variants[2]);

    auto second = ordinary;
    second.pair.id = "other-regular";
    asset.variants.push_back(second);
    EXPECT_EQ(FindInteractionGraphVariant(asset, ""), nullptr);
    asset.variants.resize(1U);
    EXPECT_EQ(FindInteractionGraphVariant(asset, ""), &asset.variants.front());
}

TEST(InteractionVariantsTest, DirectedResolverPrefersCanonicalAndNeverFallsThroughSameId) {
    const auto old = std::make_shared<const TakedownSet>(MakeSet());
    EXPECT_EQ(ResolveDirectedInteractionAsset(nullptr, old), old);
    InteractionVariants canonical;
    ASSERT_TRUE(ImportLegacyDirectedInteraction(WriteTakedownSetJson(*old), canonical).IsValid());
    canonical.variants[0].pair.roles[0].clip = "canonical-clip";
    const auto projected = ResolveDirectedInteractionAsset(&canonical, old);
    ASSERT_NE(projected, nullptr);
    EXPECT_NE(projected, old);
    EXPECT_EQ(projected->id, old->id);
    EXPECT_EQ(projected->rows[0].id, old->rows[0].id);
    EXPECT_EQ(projected->rows[0].pair.roles[0].clip, "canonical-clip");
    for (auto& variant : canonical.variants) variant.directed.reset();
    EXPECT_EQ(ResolveDirectedInteractionAsset(&canonical, old), nullptr);
}

TEST(InteractionVariantsTest, ProjectsSelectedOrdinaryVariantUsingSharedAssetIdentity) {
    InteractionVariants asset;
    ASSERT_TRUE(ImportLegacyDirectedInteraction(WriteTakedownSetJson(MakeSet()), asset).IsValid());
    asset.library = "Animations/moves.acast";
    InteractionSet regular = asset.variants.front().pair;
    regular.id = "greet";
    asset.variants.push_back({regular, std::nullopt});
    InteractionSet view;
    EXPECT_EQ(SelectRegularInteraction(asset, "", view), "");
    EXPECT_EQ(view.id, asset.id);
    EXPECT_EQ(view.library, asset.library);
    EXPECT_EQ(view.roles, regular.roles);
    const InteractionSet previous = view;
    EXPECT_FALSE(SelectRegularInteraction(asset, "rear", view).empty()) << "directed variants use their own session path";
    EXPECT_EQ(view, previous);
    regular.id = "return";
    regular.roles[0].clip = "return-clip";
    asset.variants.push_back({regular, std::nullopt});
    EXPECT_FALSE(SelectRegularInteraction(asset, "", view).empty()) << "an ambiguous default must not pick silently";
    EXPECT_EQ(SelectRegularInteraction(asset, "return", view), "");
    EXPECT_EQ(view.roles[0].clip, "return-clip");
}

TEST(InteractionVariantsTest, ProjectsOnlyDirectedRowsIntoTheCompatibilitySession) {
    TakedownSet legacy = MakeSet();
    legacy.library = "Animations/moves.acast";
    InteractionVariants converted;
    ASSERT_TRUE(ImportLegacyDirectedInteraction(WriteTakedownSetJson(legacy), converted).IsValid());
    InteractionSet ordinary = converted.variants.front().pair;
    ordinary.id = "regular";
    converted.variants.push_back({ordinary, std::nullopt});
    TakedownSet playback;
    ASSERT_TRUE(ProjectDirectedInteractions(converted, playback));
    EXPECT_EQ(playback, legacy);
    converted.variants.erase(converted.variants.begin(), converted.variants.begin() + 2);
    EXPECT_FALSE(ProjectDirectedInteractions(converted, playback));
    EXPECT_EQ(playback, legacy);
}

TEST(TakedownSetTest, OptionalPartsHaveDefaults) {
    const std::string json = R"({"schemaVersion":1,"id":"x","rows":[{"id":"r","attacker":"a","victim":"v","pair":{"roles":[
        {"id":"a","clip":"ca"},{"id":"v","clip":"cv"}]}}]})";
    TakedownSet set;
    const InteractionResult result = ParseTakedownSet(json, set);
    ASSERT_TRUE(result.IsValid()) << result.field << ": " << result.message;
    const TakedownRow& row = set.rows[0];
    EXPECT_EQ(row.anchor, AnchorSide::Between);
    EXPECT_EQ(row.exit.victim.kind, HandoffKind::Release);
    EXPECT_EQ(row.interrupted.attacker.kind, HandoffKind::Release);
    EXPECT_EQ(row.pair.leader, "a") << "the attacker leads";
    EXPECT_GT(row.toleranceGround, 0.0F);
}

TEST(TakedownSetTest, ValidationSaysWhyASetCannotBeUsed) {
    const auto problem = [](const auto& change) {
        TakedownSet set = MakeSet();
        change(set);
        return ValidateTakedownSet(set);
    };
    EXPECT_EQ(problem([](TakedownSet&) {}), "");
    EXPECT_NE(problem([](TakedownSet& s) { s.id = "bad id"; }), "");
    EXPECT_NE(problem([](TakedownSet& s) { s.rows.clear(); }), "");
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[1].id = "rear"; s.rows[1].pair.id = "rear"; }).find("twice"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].victim = "actor"; }).find("same role"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].victim = "other"; }).find("roles of the pair"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].pair.id = "other"; }).find("row's id"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].pair.leader = "target"; }).find("attacker leads"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].pair.roles[0].clip.clear(); }).find("rows[0].pair"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].toleranceGround = 0.0F; }).find("tolerances"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].exit.victim.clip.clear(); }).find("needs the clip"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].exit.attacker.clip = "x"; }).find("only a handoff to a clip"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].exit.attacker.impulse = {1.0F, 0.0F, 0.0F}; }).find("only a handoff to the ragdoll"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].interrupted.victim.impulse = {0.0F, 0.0F, 500.0F}; }).find("push"), std::string::npos);
    EXPECT_NE(problem([](TakedownSet& s) { s.rows[0].interrupted.victim.blend = 20.0F; }).find("blend"), std::string::npos);
}

TEST(TakedownSetTest, ParsingIsStrictAndNamesTheField) {
    const auto parse = [](const std::string& body) {
        TakedownSet set;
        return ParseTakedownSet(body, set);
    };
    const std::string good = WriteTakedownSetJson(MakeSet());
    EXPECT_TRUE(parse(good).IsValid());
    EXPECT_EQ(parse("not json").code, InteractionCode::ParseError);
    EXPECT_EQ(parse("[]").code, InteractionCode::WrongType);
    EXPECT_EQ(parse(R"({"schemaVersion":2,"id":"x","rows":[]})").code, InteractionCode::OutOfRange);
    EXPECT_EQ(parse(R"({"schemaVersion":1,"id":"x"})").code, InteractionCode::MissingField);
    EXPECT_EQ(parse(R"({"schemaVersion":1,"id":"x","rows":[],"extra":1})").code, InteractionCode::UnknownField);
    const InteractionResult unknown = parse(R"({"schemaVersion":1,"id":"x","rows":[{"id":"r","attacker":"a","victim":"v","speed":1,"pair":{}}]})");
    EXPECT_EQ(unknown.code, InteractionCode::UnknownField);
    EXPECT_EQ(unknown.field, "rows[0].speed");
    const InteractionResult anchor = parse(R"({"schemaVersion":1,"id":"x","rows":[{"id":"r","attacker":"a","victim":"v","anchor":"above","pair":{"roles":[]}}]})");
    EXPECT_EQ(anchor.field, "rows[0].anchor");
    const InteractionResult kind = parse(R"({"schemaVersion":1,"id":"x","rows":[{"id":"r","attacker":"a","victim":"v","exit":{"victim":{"kind":"vanish"}},"pair":{"roles":[]}}]})");
    EXPECT_EQ(kind.field, "rows[0].exit.victim.kind");
    // A fault inside the pair is named from the row down.
    const InteractionResult inner = parse(R"({"schemaVersion":1,"id":"x","rows":[{"id":"r","attacker":"a","victim":"v","pair":{"roles":[{"id":"a","clip":"c","anchor":{"position":[1,2]}},{"id":"v","clip":"d"}]}}]})");
    EXPECT_EQ(inner.field, "rows[0].pair.roles[0].anchor.position");
    const InteractionResult leader = parse(R"({"schemaVersion":1,"id":"x","rows":[{"id":"r","attacker":"a","victim":"v","pair":{"leader":"v","roles":[{"id":"a","clip":"c"},{"id":"v","clip":"d"}]}}]})");
    EXPECT_EQ(leader.field, "rows[0].pair.leader");
}

TEST(TakedownLibraryTest, SetsAreFoundByIdAndABadOneChangesNothing) {
    TakedownLibrary library;
    ASSERT_EQ(library.Set(MakeSet()), "");
    ASSERT_NE(library.Find("silent"), nullptr);
    TakedownSet bad = MakeSet();
    bad.rows[0].toleranceTurn = 0.0F;
    EXPECT_NE(library.Set(bad), "");
    EXPECT_EQ(library.Find("silent")->rows[0].toleranceTurn, 0.5F);
    TakedownSet other = MakeSet();
    other.id = "alpha";
    ASSERT_EQ(library.Set(other), "");
    const auto held = library.Find("silent");
    TakedownSet replaced = MakeSet();
    replaced.rows.pop_back();
    ASSERT_EQ(library.Set(replaced), "");
    EXPECT_EQ(held->rows.size(), 2U) << "who holds the old one is not disturbed";
    EXPECT_EQ(library.Find("silent")->rows.size(), 1U);
    const auto all = library.All();
    ASSERT_EQ(all.size(), 2U);
    EXPECT_EQ(all[0]->id, "alpha");
    EXPECT_TRUE(library.Remove("alpha"));
    EXPECT_FALSE(library.Remove("alpha"));
    EXPECT_EQ(library.Count(), 1U);
}

} // namespace
} // namespace AE::PoseDrive
