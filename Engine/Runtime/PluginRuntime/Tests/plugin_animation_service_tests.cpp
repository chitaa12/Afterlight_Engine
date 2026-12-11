// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "animation_clip_asset.h"
#include "ae_file_envelope.h"
#include "ae_plugin.hpp"
#include "model_animations.h"
#include "native_plugin_host.h"
#include "plugin_services_runtime.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::PluginRuntime::Tests {
namespace {

const std::filesystem::path kAnimationPluginPath{AE_TEST_PLUGIN_ANIMATION_PATH};

struct ReportService final {
    AeServiceHeader header{sizeof(ReportService), 1U};
    void (*note)(const char* what) = nullptr;
    const char* (*argument)() = nullptr;
};

std::vector<std::string>& Notes() {
    static std::vector<std::string> notes;
    return notes;
}

std::string& Argument() {
    static std::string argument;
    return argument;
}

ReportService& Report() {
    static ReportService report{{sizeof(ReportService), 1U}, [](const char* what) { Notes().emplace_back(what); },
                                []() -> const char* { return Argument().c_str(); }};
    return report;
}

bool Noted(const std::string& line) {
    return std::ranges::find(Notes(), line) != Notes().end();
}

/// A one-second clip: a Shoulder at the origin and a Hand that rises from y = 1 to y = 3.
Asset::AnimationClipAsset RisingHand() {
    Asset::AnimationClipAsset clip;
    clip.clipId = "rising-hand";
    clip.durationSeconds = 1.0;
    Asset::AnimationAssetRestBone shoulder;
    shoulder.bone = "Shoulder";
    Asset::AnimationAssetRestBone hand;
    hand.bone = "Hand";
    hand.parent = 0;
    hand.position = Math::Vector3{0.0F, 1.0F, 0.0F};
    clip.rest = {shoulder, hand};
    Asset::AnimationAssetSample a;
    a.pose.position = Math::Vector3{0.0F, 1.0F, 0.0F};
    Asset::AnimationAssetSample b = a;
    b.timeSeconds = 1.0;
    b.pose.position = Math::Vector3{0.0F, 3.0F, 0.0F};
    clip.bones.push_back(Asset::AnimationAssetBoneTrack{"Hand", {a, b}});
    Asset::AnimationAssetSample s;
    Asset::AnimationAssetSample e = s;
    e.timeSeconds = 1.0;
    clip.bones.push_back(Asset::AnimationAssetBoneTrack{"Shoulder", {s, e}});
    clip.events = {Asset::AnimationAssetEvent{0.25, "footstrike"}, Asset::AnimationAssetEvent{0.75, "liftoff"}};
    return clip;
}

TEST(PluginAnimationService, APluginReadsAClipsSkeletonAndSamplesItsBones) {
    Notes().clear();
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "ae_plugin_animation_test.acast";
    ASSERT_TRUE(Asset::SaveAnimationClipAsset(RisingHand(), file));
    Argument() = file.generic_string();

    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register("ae.report.v1", &Report()));
    ASSERT_TRUE(RegisterRuntimePluginServices(services));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(kAnimationPluginPath);
    EXPECT_TRUE(loaded.IsLoaded()) << loaded.message;

    EXPECT_TRUE(Noted("missing file: refused"));
    EXPECT_TRUE(Noted("summary duration=1 rest=2 tracks=2 events=2"));
    EXPECT_TRUE(Noted("missing summary: unchanged"));
    EXPECT_TRUE(Noted("short summary: refused"));
    EXPECT_TRUE(Noted("info duration=1 bones=2 skeletal=1"));
    EXPECT_TRUE(Noted("id rising-hand"));
    EXPECT_TRUE(Noted("bone 0 Shoulder parent=-1 y=0"));
    EXPECT_TRUE(Noted("bone 1 Hand parent=0 y=1"));
    EXPECT_TRUE(Noted("events 2"));
    EXPECT_TRUE(Noted("event 1 liftoff t=0.75"));
    EXPECT_TRUE(Noted("event 2: refused"));
    EXPECT_TRUE(Noted("half: hand y=2"));
    EXPECT_TRUE(Noted("wrapped: hand y=2"));
    EXPECT_TRUE(Noted("clamped: hand y=3"));
    EXPECT_TRUE(Noted("wrong count: refused"));
    EXPECT_TRUE(Noted("released: gone"));

    UnregisterRuntimePluginServices(services);
    std::filesystem::remove(file);
}

TEST(PluginAnimationService, V2PrefixKeepsEventsWithoutAccessingTheV3Slot) {
    AeAnimationService v2{};
    v2.header = {static_cast<std::uint32_t>(offsetof(AeAnimationService, inspectClipFile)), 2U};
    v2.eventCount = [](const AeHost*, AeClip) -> std::uint32_t { return 0U; };
    v2.clipEvent = [](const AeHost*, AeClip, std::uint32_t, AeClipEvent*) -> AeResult { return AE_ERR_NOT_FOUND; };
    EXPECT_TRUE(ae::AnimationServiceHasEvents(&v2));
    EXPECT_FALSE(ae::AnimationServiceHasClipInspector(&v2));
    v2.header.version = 3U;  // A short host table cannot be trusted even if it claims the new version.
    EXPECT_FALSE(ae::AnimationServiceHasClipInspector(&v2));
    --v2.header.structSize;
    EXPECT_FALSE(ae::AnimationServiceHasEvents(&v2));
}

TEST(PluginAnimationService, InspectorFindsAnEmbeddedTakeThroughTheSameSdk) {
    Notes().clear();
    const auto model = std::filesystem::temp_directory_path() / "ae_plugin_animation_embedded.asset";
    ASSERT_TRUE(Asset::WriteAeFile(model, Asset::AssetKind::Mesh, {std::byte{0}}));
    ASSERT_TRUE(Asset::SaveModelAnimations(model, {RisingHand()}));
    Argument() = Asset::MakeEmbeddedClipPath(model, "rising-hand").generic_string();

    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(services.Register("ae.report.v1", &Report()));
    ASSERT_TRUE(RegisterRuntimePluginServices(services));
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const auto loaded = host.Load(kAnimationPluginPath);
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;
    EXPECT_TRUE(Noted("summary duration=1 rest=2 tracks=2 events=2"));
    EXPECT_TRUE(Noted("half: hand y=2"));
    EXPECT_TRUE(host.Unload("ae.test-animation"));
    UnregisterRuntimePluginServices(services);
    std::filesystem::remove(model);
}

} // namespace
} // namespace AE::PluginRuntime::Tests
