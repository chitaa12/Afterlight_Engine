// Copyright (c) 2026 Westward Studio. All Rights Reserved.

// A game with no editor: the project holds a Pose Database the editor built, and the library finds it and gives it to
// the Pose Search node, which then plays the project's clips by their asset guid.

#include "animation_clip_asset.h"
#include "animation_external_node.h"
#include "animation_graph_component.h"
#include "animation_library_asset.h"
#include "asset_database.h"
#include "entity_manager.h"
#include "event_system.h"
#include "memory_manager.h"
#include "native_plugin_host.h"
#include "plugin_services_runtime.h"
#include "posedrive_database_builder.h"
#include "posedrive_document_io_support.h"
#include "pose_router_asset.h"
#include "pose_environment_asset.h"
#include "pose_interaction_asset.h"
#include "pose_takedown_asset.h"
#include "pose_traversal_asset.h"
#include "posedrive_pose_search_fields.h"
#include "posedrive_pose_search_node.h"
#include "posedrive_role_player.h"
#include "posedrive_router.h"
#include "posedrive_environment_profile.h"
#include "posedrive_interaction_set.h"
#include "posedrive_takedown_set.h"
#include "posedrive_traversal_rules.h"
#include "hierarchy_component.h"
#include "project_file_index.h"
#include "ragdoll_3d.h"
#include "skeleton_3d.h"
#include "scene_graph.h"
#include "transform_component.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"

namespace AE::PoseDrive {
namespace {

Asset::AnimationClipAsset MakeWalk(const std::string& id, const float speed) {
    Asset::AnimationClipAsset clip;
    clip.clipId = id;
    clip.durationSeconds = 2.0;
    clip.conformed = true;
    clip.rest = {Asset::AnimationAssetRestBone{"Hips", -1, {0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}},
                 Asset::AnimationAssetRestBone{"LeftFoot", 0, {0.2F, -0.9F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}}};
    const Asset::AnimationAssetPose start{{0.0F, 1.0F, 0.0F}, {}, {1.0F, 1.0F, 1.0F}};
    const Asset::AnimationAssetPose end{{0.0F, 1.0F, 2.0F * speed}, {}, {1.0F, 1.0F, 1.0F}};
    clip.bones = {Asset::AnimationAssetBoneTrack{"Hips", {{0.0, start}, {2.0, end}}}};
    return clip;
}

PoseSchema Schema() {
    PoseSchema schema;
    schema.id = "loading-schema";
    schema.sampleRate = 30.0F;
    schema.rootJoint = "Hips";
    FeatureChannel foot;
    foot.id = "foot";
    foot.kind = ChannelKind::JointPosition;
    foot.joint = "LeftFoot";
    FeatureChannel velocity;
    velocity.id = "velocity";
    velocity.kind = ChannelKind::RootVelocity;
    schema.channels = {foot, velocity};
    return schema;
}

TEST(PoseDriveRuntimeLoading, TheLibraryLoadsTheProjectsBuiltDatabaseForPoseSearchNodes) {
    if (!Native::IsAvailable()) {
        GTEST_SKIP() << "the Rust core is not in this build";
    }
    const std::filesystem::path root = ::AE::Tests::ScratchRoot() / "posedrive_runtime_loading";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "Animations");

    // A project: two clips and a library of them, registered with the engine's asset database.
    Asset::AssetDatabase database;
    std::map<std::uint64_t, std::filesystem::path> files;
    Asset::AnimationLibraryAsset library;
    library.libraryId = "moves";
    std::vector<std::uint64_t> clipGuids;
    for (int i = 0; i < 2; ++i) {
        const std::filesystem::path file = root / "Animations" / ("walk" + std::to_string(i) + ".acast");
        ASSERT_TRUE(Asset::SaveAnimationClipAsset(MakeWalk("walk" + std::to_string(i), 0.5F + static_cast<float>(i)), file));
        const Asset::AssetGuid guid = database.Register(file);
        ASSERT_NE(guid.value, 0U);
        files[guid.value] = file;
        clipGuids.push_back(guid.value);
        library.entries.push_back(Asset::AnimationLibraryEntry{guid, "Walk" + std::to_string(i)});
    }
    const std::filesystem::path libraryPath = root / "Animations" / "moves.acast";
    ASSERT_TRUE(Asset::SaveAnimationLibraryAsset(library, libraryPath));
    const Asset::AssetGuid libraryGuid = database.Register(libraryPath);
    files[libraryGuid.value] = libraryPath;

    // The editor's work: a Pose Database over that library, built beside its file.
    const std::filesystem::path assetPath = root / "Moves.asset";
    const DocumentIo io = MakeIo(files);
    ASSERT_TRUE(CreateStarterPoseDatabase(io, assetPath));
    PoseDatabaseDocument document(io);
    ASSERT_TRUE(document.Open(assetPath).IsOk());
    document.EditSchema([](PoseSchema& schema) { schema = Schema(); });
    ASSERT_TRUE(document.SetAnimationLibrary(libraryGuid.value, libraryPath).IsOk());
    ASSERT_TRUE(document.Save().IsOk());
    Api::BuildRequest plan;
    ASSERT_TRUE(document.PrepareBuild(plan).IsOk());
    const auto job = Api::StartBuild(std::move(plan));
    ASSERT_NE(job, nullptr);
    job->Wait();
    Api::BuildReport report;
    ASSERT_TRUE(job->Finish(report));
    ASSERT_TRUE(report.ok) << report.message;

    // A router in the project: gait Walk gives the "Moves" database, Run one that does not exist.
    Router router;
    router.id = "gait";
    router.inputs = {RouterInput{"gait", RouterInputKind::Enum, {{"Walk", 0.0}, {"Run", 1.0}}}};
    router.routes = {RouterRoute{"walk", {RouterCell{RouterCellOp::Is, {"Walk"}, 0.0, 0.0}}, "Moves", {}},
                     RouterRoute{"run", {RouterCell{RouterCellOp::Is, {"Run"}, 0.0, 0.0}}, "NoSuchDatabase", {}}};
    ASSERT_EQ(ValidateRouter(router), "");
    ASSERT_TRUE(Asset::SavePoseRouterAsset(Asset::PoseRouterAsset{router.id, WriteRouterJson(router)}, root / "Gait.asset"));

    // A traversal rule set in the project: a 0.5 to 1.4 m obstacle is a hurdle, served by the poses tagged "walk".
    TraversalCondition height;
    height.name = "obstacle.height";
    height.hasMin = height.hasMax = true;
    height.min = 0.5;
    height.max = 1.4;
    TraversalRules course;
    course.id = "course";
    course.rules = {TraversalRule{"hurdle", {height}, {"walk"}}};
    ASSERT_EQ(ValidateTraversalRules(course), "");
    ASSERT_TRUE(Asset::SavePoseTraversalAsset(Asset::PoseTraversalAsset{course.id, WriteTraversalRulesJson(course)}, root / "Course.asset"));

    // An environment profile in the project: the rays look farther than the defaults.
    EnvironmentProfile yard;
    yard.id = "yard";
    yard.probe.wallRange = 6.0F;
    yard.shape.faceRange = 5.0F;
    ASSERT_EQ(ValidateEnvironmentProfile(yard), "");
    ASSERT_TRUE(Asset::SavePoseEnvironmentAsset(Asset::PoseEnvironmentAsset{yard.id, WriteEnvironmentProfileJson(yard)}, root / "Yard.asset"));

    // An interaction set in the project, and a file that is an interaction set only by its envelope: the scan reads the
    // first and refuses the second without touching the rest (the role node below plays a role of the first).
    InteractionSet greeting;
    greeting.id = "greeting";
    greeting.library = "Animations/moves.acast";
    greeting.roles = {InteractionRole{"giver", "Walk0", PlanarPose{}, {}}, InteractionRole{"taker", "Walk1", PlanarPose{}, {}}};
    ASSERT_EQ(ValidateInteractionSet(greeting), "");
    ASSERT_TRUE(Asset::SavePoseInteractionAsset(Asset::PoseInteractionAsset{greeting.id, WriteInteractionSetJson(greeting)}, root / "Greeting.asset"));
    ASSERT_TRUE(Asset::SavePoseInteractionAsset(Asset::PoseInteractionAsset{"lonely", R"({"schemaVersion":1,"id":"lonely","roles":[]})"}, root / "Lonely.asset"));

    // A takedown set in the project, and one that is a takedown set only by its envelope: the scan reads the first and
    // refuses the second without touching the rest.
    TakedownSet silent;
    silent.id = "silent";
    silent.library = "Animations/moves.acast";
    TakedownRow row;
    row.id = "front";
    row.attacker = "actor";
    row.victim = "target";
    row.pair.id = "front";
    row.pair.leader = "actor";
    row.pair.roles = {InteractionRole{"actor", "Walk0", PlanarPose{}, {}}, InteractionRole{"target", "Walk1", PlanarPose{}, {}}};
    TakedownRow fall = row;
    fall.id = "fall";
    fall.pair.id = "fall";
    fall.exit.victim.kind = HandoffKind::Ragdoll;
    fall.exit.victim.impulse = Math::Vector3{0.0F, 0.0F, 2.0F};
    silent.rows = {row, fall};
    ASSERT_EQ(ValidateTakedownSet(silent), "");
    ASSERT_TRUE(Asset::SavePoseTakedownAsset(Asset::PoseTakedownAsset{silent.id, WriteTakedownSetJson(silent)}, root / "Silent.asset"));
    ASSERT_TRUE(Asset::SavePoseTakedownAsset(Asset::PoseTakedownAsset{"empty", R"({"schemaVersion":1,"id":"empty","rows":[]})"}, root / "Empty.asset"));

    Asset::ProjectFileIndex index(root);
    EXPECT_EQ(index.GetRefreshGeneration(), 0U); // No editor has enumerated this project.
    Plugins::PluginServiceRegistry services;
    ASSERT_TRUE(PluginRuntime::RegisterRuntimePluginServices(services));
    PluginRuntime::BindProject(&index, &database);
    Plugins::NativePluginRegistry registry;
    Plugins::NativePluginHost host(registry, &services);
    const Plugins::NativePluginLoadResult loaded = host.Load(std::filesystem::path{AE_POSEDRIVE_LIBRARY_PATH});
    ASSERT_TRUE(loaded.IsLoaded()) << loaded.message;
    EXPECT_EQ(index.GetRefreshGeneration(), 1U);

    const auto type = Scene::AnimationExternalNodes().Find(std::string(kPoseSearchNodeType));
    ASSERT_NE(type, nullptr);
    Scene::AnimationGraphNode node;
    node.id = 1U;
    node.kind = Scene::AnimationGraphNodeKind::External;
    node.name = "Search";
    node.externalType = std::string(kPoseSearchNodeType);
    Scene::AnimationExternalParameter databaseId;
    databaseId.name = "database";
    databaseId.kind = Scene::AnimationExternalValueKind::Text;
    databaseId.text = "Moves";
    node.externalParameters = {databaseId};
    EXPECT_EQ(type->Validate(node), "");

    auto instance = type->Create(node);
    ASSERT_NE(instance, nullptr);
    std::vector<Scene::AnimationParameter> parameters;
    Scene::AnimationExternalContext context{node, parameters, 0.1F, Asset::AssetGuid{}, 0.0, false};
    const auto playback = instance->Step(context);
    ASSERT_TRUE(playback.has_value()) << instance->Explain();
    EXPECT_TRUE(playback->clip.value == clipGuids[0] || playback->clip.value == clipGuids[1])
        << "the node plays a clip of the project, by its asset guid";

    // A node that follows the router finds it in the project and plays what its database offers.
    Scene::AnimationExternalParameter routerName;
    routerName.name = "router";
    routerName.kind = Scene::AnimationExternalValueKind::Text;
    routerName.text = "gait";
    node.externalParameters = {routerName};
    EXPECT_EQ(type->Validate(node), "");
    auto routed = type->Create(node);
    ASSERT_NE(routed, nullptr);
    std::vector<Scene::AnimationParameter> gait(1U);
    gait[0].name = "gait";
    gait[0].type = Scene::AnimationParameterType::Float;
    gait[0].value = 0.0F;
    Scene::AnimationExternalContext routedContext{node, gait, 0.1F, Asset::AssetGuid{}, 0.0, false};
    const auto routedPlayback = routed->Step(routedContext);
    ASSERT_TRUE(routedPlayback.has_value()) << routed->Explain();
    EXPECT_TRUE(routedPlayback->clip.value == clipGuids[0] || routedPlayback->clip.value == clipGuids[1]);
    // Without the graph's input no row holds, and the node says so.
    auto lost = type->Create(node);
    ASSERT_NE(lost, nullptr);
    Scene::AnimationExternalContext lostContext{node, parameters, 0.1F, Asset::AssetGuid{}, 0.0, false};
    EXPECT_FALSE(lost->Step(lostContext).has_value());
    EXPECT_NE(lost->Explain().find("no route"), std::string::npos) << lost->Explain();

    // A node with traversal rules finds the set in the project: with no rays here it says that, not that the set is missing.
    Scene::AnimationExternalParameter databaseAgain = databaseId;
    Scene::AnimationExternalParameter rulesName;
    rulesName.name = "traversal.rules";
    rulesName.kind = Scene::AnimationExternalValueKind::Text;
    rulesName.text = "course";
    Scene::AnimationExternalParameter probe;
    probe.name = "probe.position";
    probe.kind = Scene::AnimationExternalValueKind::Text;
    probe.text = "me";
    node.externalParameters = {databaseAgain, rulesName, probe};
    EXPECT_EQ(type->Validate(node), "");
    auto traversing = type->Create(node);
    ASSERT_NE(traversing, nullptr);
    Scene::AnimationExternalContext traversingContext{node, parameters, 0.1F, Asset::AssetGuid{}, 0.0, false};
    static_cast<void>(traversing->Step(traversingContext));
    EXPECT_EQ(traversing->Explain().find("are not loaded"), std::string::npos) << traversing->Explain();
    EXPECT_NE(traversing->Explain().find("no rays or no position"), std::string::npos) << traversing->Explain();
    rulesName.text = "elsewhere";
    node.externalParameters = {databaseAgain, rulesName, probe};
    auto absent = type->Create(node);
    ASSERT_NE(absent, nullptr);
    Scene::AnimationExternalContext absentContext{node, parameters, 0.1F, Asset::AssetGuid{}, 0.0, false};
    static_cast<void>(absent->Step(absentContext));
    EXPECT_NE(absent->Explain().find("\"elsewhere\" are not loaded"), std::string::npos) << absent->Explain();

    // Traversal-only behavior is a setting of the main Pose Search node, not another node type.
    EXPECT_EQ(Scene::AnimationExternalNodes().Find("posedrive.traversal_search"), nullptr);
    node.externalType = std::string(kPoseSearchNodeType);
    node.externalParameters = {databaseAgain, rulesName, probe};

    // A node with an environment profile finds it in the project; one that names a profile the project lacks is refused.
    Scene::AnimationExternalParameter profileName;
    profileName.name = "environment.profile";
    profileName.kind = Scene::AnimationExternalValueKind::Text;
    profileName.text = "yard";
    node.externalParameters = {databaseId, profileName};
    EXPECT_EQ(type->Validate(node), "");
    EXPECT_NE(type->Create(node), nullptr);
    profileName.text = "ghost";
    node.externalParameters = {databaseId, profileName};
    EXPECT_NE(type->Validate(node).find("\"ghost\" is not in the project"), std::string::npos);
    EXPECT_EQ(type->Create(node), nullptr);
    node.externalParameters = {databaseId};

    // The role node plays one role of the project's interaction set, by the clip's name in the animation library, while the
    // graph says the pair is on.
    const auto roleType = Scene::AnimationExternalNodes().Find(std::string(kInteractionRoleNodeType));
    ASSERT_NE(roleType, nullptr);
    const auto text = [](const std::string& name, const std::string& value) {
        Scene::AnimationExternalParameter setting;
        setting.name = name;
        setting.kind = Scene::AnimationExternalValueKind::Text;
        setting.text = value;
        return setting;
    };
    Scene::AnimationGraphNode roleNode = node;
    roleNode.externalType = std::string(kInteractionRoleNodeType);
    roleNode.externalParameters = {text("interaction.set", "greeting")};
    EXPECT_EQ(roleType->Validate(roleNode), "");
    auto role = roleType->Create(roleNode);
    ASSERT_NE(role, nullptr);
    std::vector<Scene::AnimationParameter> pair(3U);
    pair[2].name = "interaction.role";
    pair[2].type = Scene::AnimationParameterType::Float;
    pair[2].value = 1.0F;
    pair[0].name = "interaction.active";
    pair[0].type = Scene::AnimationParameterType::Float;
    pair[0].value = 0.0F;
    pair[1].name = "interaction.time";
    pair[1].type = Scene::AnimationParameterType::Float;
    pair[1].value = 0.8F;
    Scene::AnimationExternalContext off{roleNode, pair, 0.1F, Asset::AssetGuid{}, 0.0, false};
    EXPECT_FALSE(role->Step(off).has_value());
    EXPECT_NE(role->Explain().find("not on"), std::string::npos) << role->Explain();
    pair[0].value = 1.0F;
    Scene::AnimationExternalContext on{roleNode, pair, 0.1F, Asset::AssetGuid{}, 0.0, false};
    const auto started = role->Step(on);
    ASSERT_TRUE(started.has_value()) << role->Explain();
    EXPECT_EQ(started->clip.value, clipGuids[1]) << "the taker plays the clip named Walk1";
    EXPECT_NEAR(started->timeSeconds, 0.8, 1.0e-6);
    // Playing it in step, the node carries on; drifted, it puts the clip back.
    Scene::AnimationExternalContext inStep{roleNode, pair, 0.1F, started->clip, 0.82, true};
    EXPECT_FALSE(role->Step(inStep).has_value());
    Scene::AnimationExternalContext drifted{roleNode, pair, 0.1F, started->clip, 0.2, true};
    const auto back = role->Step(drifted);
    ASSERT_TRUE(back.has_value());
    EXPECT_NEAR(back->timeSeconds, 0.8, 1.0e-6);
    // The role is the graph's number: 0 plays the giver's clip, a role the set lacks plays nothing and says why.
    pair[2].value = 0.0F;
    Scene::AnimationExternalContext giver{roleNode, pair, 0.1F, Asset::AssetGuid{}, 0.0, false};
    const auto giverStart = roleType->Create(roleNode)->Step(giver);
    ASSERT_TRUE(giverStart.has_value());
    EXPECT_EQ(giverStart->clip.value, clipGuids[0]);
    pair[2].value = 5.0F;
    Scene::AnimationExternalContext stranger{roleNode, pair, 0.1F, Asset::AssetGuid{}, 0.0, false};
    auto strangerNode = roleType->Create(roleNode);
    EXPECT_FALSE(strangerNode->Step(stranger).has_value());
    EXPECT_NE(strangerNode->Explain().find("interaction.role"), std::string::npos) << strangerNode->Explain();
    // A set the project lacks and none chosen are refused.
    roleNode.externalParameters = {text("interaction.set", "nothing")};
    EXPECT_NE(roleType->Validate(roleNode).find("\"nothing\" is not in the project"), std::string::npos);
    EXPECT_EQ(roleType->Create(roleNode), nullptr);
    roleNode.externalParameters = {};
    EXPECT_NE(roleType->Validate(roleNode).find("no interaction is chosen"), std::string::npos);

    // The takedown node has one slot, the takedown. Its animation library is in the takedown, and which row and which side a
    // character plays come from the graph's numbers while the game runs, so a victim's graph needs only this node.
    const auto takedownType = Scene::AnimationExternalNodes().Find(std::string(kTakedownRoleNodeType));
    ASSERT_NE(takedownType, nullptr);
    Scene::AnimationGraphNode victimNode = node;
    victimNode.externalType = std::string(kTakedownRoleNodeType);
    victimNode.externalParameters = {text("takedown.set", "silent")};
    EXPECT_EQ(takedownType->Validate(victimNode), "");
    auto victim = takedownType->Create(victimNode);
    ASSERT_NE(victim, nullptr);
    std::vector<Scene::AnimationParameter> takedownNumbers(4U);
    const auto setNumber = [&takedownNumbers](const std::size_t index, const char* name, const float value) {
        takedownNumbers[index].name = name;
        takedownNumbers[index].type = Scene::AnimationParameterType::Float;
        takedownNumbers[index].value = value;
    };
    setNumber(0U, "takedown.active", 1.0F);
    setNumber(1U, "takedown.time", 0.3F);
    setNumber(2U, "takedown.side", 1.0F);
    setNumber(3U, "takedown.row", 0.0F);
    Scene::AnimationExternalContext falling{victimNode, takedownNumbers, 0.1F, Asset::AssetGuid{}, 0.0, false};
    const auto fell = victim->Step(falling);
    ASSERT_TRUE(fell.has_value()) << victim->Explain();
    EXPECT_EQ(fell->clip.value, clipGuids[1]) << "side 1: the clip the row gives the victim role";
    setNumber(2U, "takedown.side", 0.0F);
    const auto struck = victim->Step(falling);
    ASSERT_TRUE(struck.has_value()) << victim->Explain();
    EXPECT_EQ(struck->clip.value, clipGuids[0]) << "side 0: the attacker's clip, picked again when the number changes";
    setNumber(3U, "takedown.row", 5.0F);
    EXPECT_FALSE(victim->Step(falling).has_value());
    EXPECT_NE(victim->Explain().find("takedown.row is"), std::string::npos) << victim->Explain();
    takedownNumbers.erase(takedownNumbers.begin() + 2);   // no side at all
    EXPECT_FALSE(victim->Step(falling).has_value());
    EXPECT_NE(victim->Explain().find("takedown.side"), std::string::npos) << victim->Explain();
    victimNode.externalParameters = {text("takedown.set", "nothing")};
    EXPECT_NE(takedownType->Validate(victimNode).find("not in the project"), std::string::npos);
    EXPECT_EQ(takedownType->Create(victimNode), nullptr);
    victimNode.externalParameters.clear();
    EXPECT_NE(takedownType->Validate(victimNode).find("no interaction is chosen"), std::string::npos);

    // What the editor shows for the nodes: the project's takedowns, interactions, rows and roles as choices that follow
    // what is chosen, and the library choice and numbers at their defaults.
    const auto choicesOf = [](const std::vector<Scene::AnimationExternalField>& fields, const std::string& name) {
        const auto found = std::ranges::find(fields, name, &Scene::AnimationExternalField::name);
        return found == fields.end() ? std::vector<std::string>{"<missing>"} : found->choices;
    };
    victimNode.externalParameters = {text("takedown.set", "silent")};
    const std::vector<Scene::AnimationExternalField> takedownFields = takedownType->Fields(victimNode);
    EXPECT_EQ(choicesOf(takedownFields, "takedown.set"), (std::vector<std::string>{"silent"})) << "the empty set is refused by the scan";
    EXPECT_EQ(takedownFields.size(), 1U) << "the takedown is the only thing to choose: its rows, sides and library are in it";
    roleNode.externalParameters = {text("interaction.set", "greeting")};
    const std::vector<Scene::AnimationExternalField> roleFields = roleType->Fields(roleNode);
    EXPECT_EQ(choicesOf(roleFields, "interaction.set"), (std::vector<std::string>{"greeting"}));
    EXPECT_EQ(roleFields.size(), 1U) << "the interaction is the only thing to choose";
    // The search nodes offer their usual settings, with the project's databases, routers, traversal rules and environment
    // profiles to choose from; a new node holds each at its default and says what is missing.
    for (const std::string_view searchName : {kPoseSearchNodeType}) {
        const auto searchType = Scene::AnimationExternalNodes().Find(std::string(searchName));
        ASSERT_NE(searchType, nullptr);
        Scene::AnimationGraphNode searchNode = node;
        searchNode.externalType = std::string(searchName);
        const std::vector<Scene::AnimationExternalField> searchFields = searchType->Fields(searchNode);
        using Field = Scene::AnimationExternalField;
        const auto visible = [](const Field& field) { return field.kind != Field::Kind::Hidden; };
        EXPECT_EQ(static_cast<std::size_t>(std::ranges::count_if(searchFields, visible)), PoseSearchFields().size() + 1U);
        for (const SearchField& source : PoseSearchFields()) {
            const auto field = std::ranges::find(searchFields, source.name, &Field::name);
            ASSERT_NE(field, searchFields.end()) << source.name;
            EXPECT_TRUE(visible(*field)) << source.name;
        }
        const auto movement = std::ranges::find(searchFields, "movement.input", &Field::name);
        ASSERT_NE(movement, searchFields.end());
        EXPECT_EQ(movement->defaultText, "Manual");
        const auto optionalTurn = std::ranges::find(searchFields, "turn.preset", &Field::name);
        ASSERT_NE(optionalTurn, searchFields.end());
        EXPECT_FALSE(visible(*optionalTurn));
        EXPECT_EQ(choicesOf(searchFields, "database"), (std::vector<std::string>{"Moves"}));
        EXPECT_EQ(choicesOf(searchFields, "traversal.rules"), (std::vector<std::string>{"course"}));
        EXPECT_EQ(choicesOf(searchFields, "environment.profile"), (std::vector<std::string>{"yard"}));
        Scene::AnimationGraphNode fresh;
        ASSERT_TRUE(Scene::InitializeAnimationExternalNode(fresh, std::string(searchName)));
        EXPECT_EQ(fresh.externalParameters.size(), PoseSearchFields().size() + 1U);
        for (const Field& field : searchFields) {
            const bool saved = std::ranges::find(fresh.externalParameters, field.name,
                                                 &Scene::AnimationExternalParameter::name) != fresh.externalParameters.end();
            EXPECT_EQ(saved, visible(field)) << field.name;
        }
        EXPECT_NE(searchType->Validate(fresh).find("database"), std::string::npos) << "a new node needs its database chosen";
        Scene::AnimationExternalParameter* chosen = nullptr;
        for (Scene::AnimationExternalParameter& parameter : fresh.externalParameters) {
            if (parameter.name == "database") {
                chosen = &parameter;
            }
        }
        ASSERT_NE(chosen, nullptr);
        chosen->text = "Moves";
        if (searchName == kPoseSearchNodeType) {
            EXPECT_EQ(searchType->Validate(fresh), "") << "every other setting at its default is fine";
            EXPECT_NE(searchType->Create(fresh), nullptr);
        }

        // A saved Manual graph retains its old parameter values when the controller-driven
        // controls are exposed and authored. Switching back must restore their visibility.
        ASSERT_TRUE(Scene::SetAnimationExternalSetting(fresh, *movement, 0.0F, "Auto (Player Controller)"));
        const auto controllerFields = searchType->Fields(fresh);
        for (const Field& field : controllerFields) {
            if (visible(field)) {
                // Apply with the same setter as Inspector edits. Use the existing value for fields shared by both modes.
                EXPECT_TRUE(Scene::SetAnimationExternalSetting(fresh, field, Scene::AnimationExternalNumber(fresh, field),
                                                                Scene::AnimationExternalText(fresh, field))) << field.name;
            }
        }
        ASSERT_TRUE(Scene::SetAnimationExternalSetting(fresh, *movement, 0.0F, "Manual"));
        const auto manualFields = searchType->Fields(fresh);
        EXPECT_NE(std::ranges::find(manualFields, "traversal.request", &Field::name), manualFields.end());
        EXPECT_NE(std::ranges::find(fresh.externalParameters, "traversal.request",
                                    &Scene::AnimationExternalParameter::name), fresh.externalParameters.end());
        EXPECT_NE(std::ranges::find(fresh.externalParameters, "turn.rate",
                                    &Scene::AnimationExternalParameter::name), fresh.externalParameters.end());
        EXPECT_GT(fresh.externalParameters.size(), 64U) << "both modes can retain the whole configuration";
    }
    const auto matching=Scene::AnimationExternalNodes().Find(std::string(kMotionMatchingNodeType));
    ASSERT_NE(matching,nullptr);
    Scene::AnimationGraphNode simple;
    ASSERT_TRUE(Scene::InitializeAnimationExternalNode(simple,std::string(kMotionMatchingNodeType)));
    EXPECT_EQ(Scene::AnimationExternalDisplayName(kMotionMatchingNodeType),"Motion Matching");
    EXPECT_EQ(choicesOf(matching->Fields(simple),"database"),(std::vector<std::string>{"Moves"}));
    EXPECT_EQ(choicesOf(matching->Fields(simple),"trajectory"),
              (std::vector<std::string>{"Player Controller","Graph Velocity"}));
    EXPECT_TRUE(std::ranges::none_of(matching->Fields(simple),[](const auto& field) {
        return field.name.starts_with("landing.") || field.name.starts_with("turn.");
    }));
    for (auto& setting : simple.externalParameters) if (setting.name=="database") setting.text="Moves";
    EXPECT_EQ(matching->Validate(simple),"");
    EXPECT_NE(matching->Create(simple),nullptr);
    Scene::AnimationGraphNode made;
    ASSERT_TRUE(Scene::InitializeAnimationExternalNode(made, std::string(kTakedownRoleNodeType)));
    EXPECT_EQ(made.externalParameters.size(), 1U) << "every described setting is there";
    EXPECT_EQ(Scene::AnimationExternalDisplayName(kTakedownRoleNodeType), "Legacy Interaction Role");
    EXPECT_EQ(Scene::AnimationExternalDisplayName(kInteractionRoleNodeType), "Interaction Role");

    // The takedown commands: the game starts a takedown by entity ids and the two characters, which have no animation of
    // their own, play the row's clips.
    {
        Memory::MemoryManager memoryManager;
        Events::EventSystem eventSystem;
        Scene::EntityManager entities(memoryManager.GetDefaultAllocator(), eventSystem);
        Scene::SceneGraph sceneGraph;
        PluginRuntime::BindCharacters(&entities, &sceneGraph);
        const auto character = [&](const float z) {
            const Scene::Entity entity = entities.CreateEntity();
            Scene::TransformComponent transform;
            transform.localPosition = AE::Math::Vector3{0.0F, 0.0F, z};
            sceneGraph.AttachTransform(entities, entity, transform);
            entities.AddComponent<Scene::AnimationGraphComponent>(entity, Scene::AnimationGraphComponent{});
            sceneGraph.Update(entities);
            return entity;
        };
        const auto pack = [](const Scene::Entity e) { return (static_cast<std::uint64_t>(e.generation) << 32U) | e.index; };
        const Scene::Entity attacker = character(0.0F);
        const Scene::Entity target = character(0.0F);
        const std::vector<std::string> commands = PluginRuntime::PluginCommandNames();
        for (const char* name : {"ae.posedrive.takedown.start", "ae.posedrive.takedown.interrupt", "ae.posedrive.takedown.state"}) {
            EXPECT_NE(std::find(commands.begin(), commands.end(), name), commands.end()) << name;
        }
        const auto call = [](const std::string& name, const std::string& arguments) {
            const PluginRuntime::CommandResult result = PluginRuntime::InvokePluginCommand(name, arguments);
            EXPECT_TRUE(result.ok) << result.error;
            return nlohmann::json::parse(result.answer);
        };
        const std::string start = "ae.posedrive.takedown.start";
        EXPECT_FALSE(call(start, "{\"set\":\"silent\",\"attacker\":" + std::to_string(pack(attacker)) + ",\"victim\":" + std::to_string(pack(target)) +
                                     ",\"library\":\"../outside.acast\"}")["ok"].get<bool>())
            << "a library outside the project is refused";
        const auto begun = call(start, "{\"set\":\"silent\",\"row\":\"front\",\"attacker\":" + std::to_string(pack(attacker)) +
                                           ",\"victim\":" + std::to_string(pack(target)) + ",\"library\":\"Animations/moves.acast\"}");
        ASSERT_TRUE(begun["ok"].get<bool>()) << begun.dump();
        const std::uint64_t takedownId = begun["id"].get<std::uint64_t>();
        bool targetPlayed = false;
        bool attackerPlayed = false;
        for (int frame = 0; frame < 200; ++frame) {
            PluginRuntime::RunPluginUpdates(0.05F);
            attackerPlayed = attackerPlayed || entities.GetComponent<Scene::AnimationGraphComponent>(attacker).hostClip.playRequested;
            targetPlayed = targetPlayed || entities.GetComponent<Scene::AnimationGraphComponent>(target).hostClip.playRequested;
        }
        EXPECT_TRUE(attackerPlayed);
        EXPECT_TRUE(targetPlayed) << "the victim played its clip though it has no animation of its own";
        const auto done = call("ae.posedrive.takedown.state", "{\"id\":" + std::to_string(takedownId) + "}");
        EXPECT_TRUE(done["finished"].get<bool>()) << done.dump();
        EXPECT_FALSE(entities.GetComponent<Scene::AnimationGraphComponent>(target).hostClip.playRequested)
            << "let go at the end (no animation step ran here, so the request was withdrawn)";
        // A row that ends with the victim falling: the host's ragdoll takes the body over (ae.ragdoll.v1).
        {
            const Scene::Entity fallAttacker = character(0.0F);
            const Scene::Entity fallVictim = character(0.0F);
            const Scene::Entity skeletonEntity = entities.CreateEntity();
            entities.AddComponent<Scene::TransformComponent>(skeletonEntity, Scene::TransformComponent{});
            Scene::WorldTransformComponent skeletonWorld;
            skeletonWorld.dirty = false;
            entities.AddComponent<Scene::WorldTransformComponent>(skeletonEntity, skeletonWorld);
            Scene::Skeleton3DComponent skeleton;
            skeleton.skeletonAssetPath = "Hero.fbx";
            const auto bone = [](const char* name, const int parent, const AE::Math::Vector3 position) {
                Scene::SkeletonBone b;
                b.name = name;
                b.parentIndex = parent;
                b.localPosition = position;
                return b;
            };
            skeleton.bones = {bone("pelvis", -1, {0.0F, 1.0F, 0.0F}), bone("spine_01", 0, {0.0F, 0.2F, 0.0F}), bone("head", 1, {0.0F, 0.35F, 0.0F}),
                              bone("thigh_l", 0, {0.1F, -0.05F, 0.0F}), bone("shin_l", 3, {0.0F, -0.42F, 0.0F}), bone("foot_l", 4, {0.0F, -0.4F, 0.0F})};
            entities.AddComponent<Scene::Skeleton3DComponent>(skeletonEntity, skeleton);
            const Scene::Entity ragdollEntity = entities.CreateEntity();
            Scene::Ragdoll3DComponent ragdoll;
            ragdoll.skeleton = skeletonEntity;
            entities.AddComponent<Scene::Ragdoll3DComponent>(ragdollEntity, ragdoll);
            Scene::HierarchyComponent under;
            under.parent = fallVictim;
            entities.AddComponent<Scene::HierarchyComponent>(ragdollEntity, under);
            const auto fell = call(start, "{\"set\":\"silent\",\"row\":\"fall\",\"attacker\":" + std::to_string(pack(fallAttacker)) +
                                              ",\"victim\":" + std::to_string(pack(fallVictim)) + ",\"library\":\"Animations/moves.acast\"}");
            ASSERT_TRUE(fell["ok"].get<bool>()) << fell.dump();
            for (int frame = 0; frame < 200; ++frame) {
                PluginRuntime::RunPluginUpdates(0.05F);
            }
            const auto over = call("ae.posedrive.takedown.state", "{\"id\":" + std::to_string(fell["id"].get<std::uint64_t>()) + "}");
            EXPECT_TRUE(over["finished"].get<bool>()) << over.dump();
            EXPECT_TRUE(over["ragdollUnavailable"].empty()) << "the host had a ragdoll for the victim";
            EXPECT_EQ(entities.GetComponent<Scene::Ragdoll3DComponent>(ragdollEntity).mode, Scene::RagdollMode::Simulating);
        }
        PluginRuntime::UnbindCharacters(&entities);
    }

    // A database that is not in the project stays missing.
    databaseId.text = "Nope";
    node.externalParameters = {databaseId};
    auto missing = type->Create(node);
    ASSERT_NE(missing, nullptr);
    Scene::AnimationExternalContext missingContext{node, parameters, 0.1F, Asset::AssetGuid{}, 0.0, false};
    EXPECT_FALSE(missing->Step(missingContext).has_value());
    EXPECT_NE(missing->Explain().find("not loaded"), std::string::npos) << missing->Explain();

    EXPECT_TRUE(host.Unload("ae.posedrive"));
    PluginRuntime::UnbindProject(&index);
    PluginRuntime::UnregisterRuntimePluginServices(services);
    std::filesystem::remove_all(root);
}

} // namespace
} // namespace AE::PoseDrive
