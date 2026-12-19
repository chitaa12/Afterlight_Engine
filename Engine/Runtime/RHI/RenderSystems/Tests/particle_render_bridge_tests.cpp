// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "particle_render_bridge.h"
#include "compute_system.h"
#include "null_render_device.h"
#include "render_queue.h"
#include "particle_system_asset.h"
#include "vfx_templates.h"
#include "vfx_gpu_compute_shaders.h"
#include "vfx_world.h"

#include <limits>
#include <numbers>

#include <gtest/gtest.h>

namespace AE::Render::Tests {

TEST(ParticleRenderBridgeTest, ExtractVfx_EmitsParticleColoredPointLightsInWorldSpace) {
    Asset::ParticleSystemAsset asset = VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Empty);
    asset.looping = true;
    asset.duration = 1.0F;
    asset.emitters[0].maxParticles = 64U;
    asset.emitters[0].emitterUpdate[0].floats["Rate"].constant = 20.0F;

    auto initialColor = Asset::MakeDefaultParticleModule(501U, Asset::ParticleModuleType::InitialColor);
    initialColor.colors["Color"].constant = Math::Color{0.25F, 0.5F, 0.75F};
    initialColor.colors["Color"].alpha = 0.5F;
    asset.emitters[0].particleSpawn.push_back(std::move(initialColor));

    auto lightRenderer = Asset::MakeDefaultParticleModule(502U, Asset::ParticleModuleType::LightRenderer);
    lightRenderer.floats["Radius"].constant = 6.0F;
    lightRenderer.floats["Intensity"].constant = 4.0F;
    asset.emitters[0].render[0] = std::move(lightRenderer);

    VFX::VfxWorld world;
    const VFX::VfxHandle handle = world.SpawnFromAsset("light_renderer_test", asset);
    ASSERT_TRUE(handle.IsValid());
    world.Tick(0.25F);

    VfxDrawList drawList;
    ParticleRenderBridge::ExtractVfx(world, drawList, Math::Vector3{}, Math::Vector3{0.0F, 0.0F, -1.0F});
    ASSERT_FALSE(drawList.lightCandidates.empty());
    EXPECT_EQ(drawList.stats.lightCandidatesExtracted, drawList.lightCandidates.size());
    EXPECT_EQ(drawList.stats.lightCandidatesTruncated, 0U);
    const VfxLightInstance& light = drawList.lightCandidates.front();
    EXPECT_NEAR(light.color.x, 0.25F, 1.0e-5F);
    EXPECT_NEAR(light.color.y, 0.5F, 1.0e-5F);
    EXPECT_NEAR(light.color.z, 0.75F, 1.0e-5F);
    EXPECT_NEAR(light.intensity, 2.0F, 1.0e-5F) << "particle alpha scales emitted light energy";
    EXPECT_FLOAT_EQ(light.range, 6.0F);
}

TEST(ParticleRenderBridgeTest, BuildGpuParticleSeed_PacksCpuSoaAndPreservesIdentity) {
    VFX::VfxEmitterState state;
    state.liveCount = 2U;
    state.posX = {1.0F, 2.0F};
    state.posY = {3.0F, 4.0F};
    state.posZ = {5.0F, 6.0F};
    state.velX = {0.1F, 0.2F};
    state.velY = {0.3F, 0.4F};
    state.velZ = {0.5F, 0.6F};
    state.age = {0.25F, 0.5F};
    state.lifetime = {2.0F, 3.0F};
    state.colR = {1.0F, 0.5F};
    state.colG = {0.75F, 0.25F};
    state.colB = {0.5F, 1.0F};
    state.colA = {1.0F, 0.8F};
    state.sizeX = {1.0F, 2.0F};
    state.sizeY = {1.5F, 2.5F};
    state.rotation = {90.0F, 180.0F};
    state.spin = {-90.0F, 90.0F};
    state.id = {17U, 29U};
    state.seed = {101U, 202U};

    std::vector<VfxGpuParticleState> gpuParticles;
    std::string error;
    ASSERT_TRUE(ParticleRenderBridge::BuildGpuParticleSeed(state, gpuParticles, &error)) << error;
    ASSERT_EQ(gpuParticles.size(), 2U);
    EXPECT_FLOAT_EQ(gpuParticles[1].positionZ, 6.0F);
    EXPECT_FLOAT_EQ(gpuParticles[0].velocityY, 0.3F);
    EXPECT_FLOAT_EQ(gpuParticles[1].ageSeconds, 0.5F);
    EXPECT_FLOAT_EQ(gpuParticles[1].colorG, 0.25F);
    EXPECT_FLOAT_EQ(gpuParticles[0].sizeY, 1.5F);
    EXPECT_FLOAT_EQ(gpuParticles[0].rotationRadians, std::numbers::pi_v<float> / 2.0F);
    EXPECT_FLOAT_EQ(gpuParticles[1].rotationRadians, std::numbers::pi_v<float>);
    EXPECT_FLOAT_EQ(gpuParticles[0].spinRadiansPerSecond, -std::numbers::pi_v<float> / 2.0F);
    EXPECT_EQ(gpuParticles[0].id, 17U);
    EXPECT_EQ(gpuParticles[1].seed, 202U);
    EXPECT_EQ(gpuParticles[0].flags, kVfxGpuParticleAlive);
    EXPECT_TRUE(error.empty());
}

TEST(ParticleRenderBridgeTest, GpuMigrationReservesProgramCapacityBeforeOwnershipTransfer) {
    Asset::ParticleSystemAsset asset =
        VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Empty);
    asset.emitters[0].maxParticles = 257U;
    asset.emitters[0].emitterUpdate.clear();
    asset.emitters[0].particleSpawn.clear();
    asset.emitters[0].particleUpdate.clear();

    VFX::VfxWorld world;
    const VFX::VfxHandle handle = world.SpawnFromAsset("gpu-capacity-migration", asset);
    ASSERT_TRUE(handle.IsValid());
    VFX::VfxInstance* const instance = world.TryGetInstance(handle);
    ASSERT_NE(instance, nullptr);
    ASSERT_EQ(instance->GetProgram(0U).maxParticles, 257U);

    NullRenderDevice device;
    VfxGpuEmitterBuffers buffers(device);
    ASSERT_TRUE(buffers.Initialize(1U));
    ASSERT_LT(buffers.GetCapacity(), instance->GetProgram(0U).maxParticles);

    std::string error;
    ASSERT_TRUE(ParticleRenderBridge::MigrateEmitterToGpu(
        *instance, 0U, 73U, buffers, &error)) << error;
    EXPECT_GE(buffers.GetCapacity(), instance->GetProgram(0U).maxParticles);
    EXPECT_TRUE(instance->GetSimulationOwnership().TryGet(0U)->CanSimulateGpu());
}

TEST(ParticleRenderBridgeTest, GpuMigrationDoesNotOverwriteAnAlreadySeededResourceSet) {
    Asset::ParticleSystemAsset asset =
        VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Empty);
    asset.emitters[0].emitterUpdate.clear();
    asset.emitters[0].particleSpawn.clear();
    asset.emitters[0].particleUpdate.clear();

    VFX::VfxWorld world;
    const VFX::VfxHandle handle = world.SpawnFromAsset("gpu-seeded-migration", asset);
    ASSERT_TRUE(handle.IsValid());
    VFX::VfxInstance* const instance = world.TryGetInstance(handle);
    ASSERT_NE(instance, nullptr);

    NullRenderDevice device;
    VfxGpuEmitterBuffers buffers(device);
    ASSERT_TRUE(buffers.UploadInitialState(std::span<const VfxGpuParticleState>{}));
    const BufferHandle seededBuffer = buffers.GetCurrentParticleBuffer();

    std::string error;
    EXPECT_FALSE(ParticleRenderBridge::MigrateEmitterToGpu(
        *instance, 0U, 74U, buffers, &error));
    EXPECT_NE(error.find("unseeded"), std::string::npos);
    EXPECT_EQ(buffers.GetCurrentParticleBuffer(), seededBuffer);
    EXPECT_TRUE(buffers.HasSeedState());
    EXPECT_TRUE(instance->GetSimulationOwnership().TryGet(0U)->CanSimulateCpu());
}

TEST(ParticleRenderBridgeTest, BuildGpuParticleSeed_RejectsInvalidStateWithoutOverwritingOutput) {
    VFX::VfxEmitterState state;
    state.liveCount = 1U;
    state.posX = {1.0F};
    state.posY = {2.0F};
    state.posZ = {3.0F};
    state.velX = {0.0F};
    state.velY = {0.0F};
    state.velZ = {0.0F};
    state.age = {0.0F};
    state.lifetime = {1.0F};
    state.colR = {1.0F};
    state.colG = {1.0F};
    state.colB = {1.0F};
    state.colA = {1.0F};
    state.sizeX = {1.0F};
    state.sizeY = {1.0F};
    state.rotation = {0.0F};
    state.spin = {0.0F};
    state.id = {7U};
    state.seed = {}; // Deliberately incomplete required lane.

    std::vector<VfxGpuParticleState> output{VfxGpuParticleState{}};
    output[0].id = 999U;
    std::string error;
    EXPECT_FALSE(ParticleRenderBridge::BuildGpuParticleSeed(state, output, &error));
    ASSERT_EQ(output.size(), 1U);
    EXPECT_EQ(output[0].id, 999U);
    EXPECT_FALSE(error.empty());

    state.seed = {1U};
    state.posY[0] = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(ParticleRenderBridge::BuildGpuParticleSeed(state, output, &error));
    EXPECT_EQ(output[0].id, 999U);
}

TEST(ParticleRenderBridgeTest, ValidateParticleRenderSnapshot_AcceptsValidAndTruncatedBatches) {
    ParticleRenderSnapshot valid;
    valid.sourceParticleCount = 1U;
    valid.items.push_back({Scene::Entity{2U, 1U}, Math::Vector3{1.0F, 2.0F, 3.0F}, 1.0F, 3.0F, 7U});
    EXPECT_TRUE(ValidateParticleRenderSnapshot(valid));
    valid.truncated = true;
    valid.sourceParticleCount = 3U;
    EXPECT_TRUE(ValidateParticleRenderSnapshot(valid, 1U));
}

TEST(ParticleRenderBridgeTest, ValidateParticleRenderSnapshot_RejectsInconsistentOrUnsafeBatches) {
    ParticleRenderSnapshot snapshot;
    snapshot.sourceParticleCount = 1U;
    snapshot.items.push_back({Scene::Entity{2U, 1U}, {}, 1.0F, 0.0F, 1U});
    EXPECT_FALSE(ValidateParticleRenderSnapshot(snapshot, 0U));
    snapshot.items[0].sequence = 0U;
    EXPECT_FALSE(ValidateParticleRenderSnapshot(snapshot));
    snapshot.items[0].sequence = 1U;
    snapshot.items[0].entity = Scene::kInvalidEntity;
    EXPECT_FALSE(ValidateParticleRenderSnapshot(snapshot));
    snapshot.items[0].entity = Scene::Entity{2U, 1U};
    snapshot.sourceParticleCount = 0U;
    EXPECT_FALSE(ValidateParticleRenderSnapshot(snapshot));
}

TEST(ParticleRenderBridgeTest, Extract_CopiesEnabledParticlesWithStableOrdering) {
    Scene::ParticleRuntime runtime;
    const Scene::Entity first{2U, 1U};
    const Scene::Entity second{1U, 1U};
    ASSERT_TRUE(runtime.Attach(first, Scene::ParticleEmitterComponent{4U}));
    ASSERT_TRUE(runtime.Attach(second, Scene::ParticleEmitterComponent{4U}));
    ASSERT_TRUE(runtime.EmitDetailed(
                       first, Scene::ParticleEmission{1U, Math::Vector3{0.0F, 0.0F, 3.0F}, {}, 2.0F})
                    .IsAccepted());
    ASSERT_TRUE(runtime.EmitDetailed(
                       second, Scene::ParticleEmission{1U, Math::Vector3{0.0F, 0.0F, 5.0F}, {}, 2.0F})
                    .IsAccepted());

    const ParticleRenderSnapshot snapshot = ParticleRenderBridge::Extract(runtime);
    ASSERT_EQ(snapshot.sourceParticleCount, 2U);
    ASSERT_EQ(snapshot.items.size(), 2U);
    EXPECT_FALSE(snapshot.truncated);
    EXPECT_EQ(snapshot.items[0].entity, second);
    EXPECT_EQ(snapshot.items[0].sortDepth, 5.0F);
    EXPECT_EQ(snapshot.items[1].entity, first);
    EXPECT_EQ(snapshot.items[1].sortDepth, 3.0F);
}

TEST(ParticleRenderBridgeTest, Extract_FiltersDisabledAndHonorsHardCap) {
    Scene::ParticleRuntime runtime;
    const Scene::Entity enabled{3U, 1U};
    const Scene::Entity disabled{4U, 1U};
    ASSERT_TRUE(runtime.Attach(enabled, Scene::ParticleEmitterComponent{4U}));
    ASSERT_TRUE(runtime.Attach(disabled, Scene::ParticleEmitterComponent{4U}));
    ASSERT_TRUE(runtime.EmitDetailed(enabled, Scene::ParticleEmission{3U, {}, {}, 2.0F}).IsAccepted());
    ASSERT_TRUE(runtime.EmitDetailed(disabled, Scene::ParticleEmission{2U, {}, {}, 2.0F}).IsAccepted());
    ASSERT_EQ(runtime.SetEnabledDetailed(disabled, false).code, Scene::ParticleRuntimeCode::Applied);

    const ParticleRenderSnapshot snapshot = ParticleRenderBridge::Extract(runtime, 2U);
    EXPECT_EQ(snapshot.sourceParticleCount, 3U);
    EXPECT_EQ(snapshot.items.size(), 2U);
    EXPECT_TRUE(snapshot.truncated);
    for (const ParticleRenderItem& item : snapshot.items) {
        EXPECT_EQ(item.entity, enabled);
    }
}

TEST(ParticleRenderBridgeTest, Extract_ZeroCapDoesNotCopyState) {
    Scene::ParticleRuntime runtime;
    ASSERT_TRUE(runtime.Attach({5U, 1U}, Scene::ParticleEmitterComponent{2U}));
    ASSERT_TRUE(runtime.EmitDetailed({5U, 1U}, Scene::ParticleEmission{1U, {}, {}, 2.0F}).IsAccepted());

    const ParticleRenderSnapshot snapshot = ParticleRenderBridge::Extract(runtime, 0U);
    EXPECT_TRUE(snapshot.items.empty());
    EXPECT_EQ(snapshot.sourceParticleCount, 0U);
    EXPECT_TRUE(snapshot.truncated);
}

TEST(ParticleRenderBridgeTest, RenderQueue_RejectsInvalidSnapshotWithoutMutatingExistingItems) {
    RenderQueue queue;
    queue.particleItems = {{{8U, 1U}, {}, 1.0F, 2.0F, 1U}};
    const RenderQueue before = queue;

    ParticleRenderSnapshot invalidSnapshot;
    invalidSnapshot.sourceParticleCount = 1U;
    invalidSnapshot.items = {{{9U, 1U}, Math::Vector3{std::numeric_limits<float>::infinity(), 0.0F, 0.0F},
                               1.0F, 2.0F, 2U}};

    queue.AppendParticleSnapshot(invalidSnapshot);

    EXPECT_EQ(queue.particleItems, before.particleItems);
    EXPECT_TRUE(queue.particleItemsTruncated);
}

TEST(ParticleRenderBridgeTest, RenderQueue_AppendsCopiesAndSortsParticleItemsDeterministically) {
    RenderQueue queue;
    ParticleRenderSnapshot snapshot;
    snapshot.sourceParticleCount = 3U;
    snapshot.items = {
        {{9U, 1U}, {}, 1.0F, 1.0F, 2U},
        {{8U, 1U}, {}, 1.0F, 3.0F, 1U},
        {{8U, 1U}, {}, 1.0F, 3.0F, 2U},
    };
    snapshot.truncated = true;

    queue.AppendParticleSnapshot(snapshot);
    queue.Sort();
    ASSERT_EQ(queue.particleItems.size(), 3U);
    EXPECT_TRUE(queue.particleItemsTruncated);
    EXPECT_EQ(queue.particleItems[0].sequence, 1U);
    EXPECT_EQ(queue.particleItems[1].sequence, 2U);
    EXPECT_EQ(queue.particleItems[2].entity, (Scene::Entity{9U, 1U}));
}

TEST(ParticleRenderBridgeTest, GpuProgramCompatibility_AcceptsRateAndBurstButRejectsDistanceAndSpawnModules) {
    VFX::ParticleProgram program;
    program.enabled = true;
    program.space = Asset::ParticleSimSpace::World;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    std::string error;

    EXPECT_TRUE(IsVfxGpuEmitterProgramCompatible(program, &error)) << error;
    VFX::VfxEmitterUpdateOp rate;
    rate.type = Asset::ParticleModuleType::SpawnRate;
    program.emitterUpdateOps.push_back(rate);
    EXPECT_TRUE(IsVfxGpuEmitterProgramCompatible(program, &error)) << error;

    VFX::VfxEmitterUpdateOp burst;
    burst.type = Asset::ParticleModuleType::SpawnBurst;
    program.emitterUpdateOps.push_back(burst);
    EXPECT_TRUE(IsVfxGpuEmitterProgramCompatible(program, &error)) << error;

    VFX::VfxEmitterUpdateOp distance;
    distance.type = Asset::ParticleModuleType::SpawnPerDistance;
    program.emitterUpdateOps.push_back(distance);
    EXPECT_FALSE(IsVfxGpuEmitterProgramCompatible(program, &error));
    EXPECT_NE(error.find("Per Distance"), std::string::npos);
    program.emitterUpdateOps.pop_back();

    VFX::VfxParticleSpawnOp spawn;
    spawn.type = Asset::ParticleModuleType::InitialLifetime;
    program.particleSpawnOps.push_back(spawn);
    EXPECT_FALSE(IsVfxGpuEmitterProgramCompatible(program, &error));
    EXPECT_NE(error.find("particle-spawn"), std::string::npos);
}

TEST(ParticleRenderBridgeTest, GpuSpawnSchedulePreservesSpawnRateFractionalCarryAcrossFrames) {
    VFX::ParticleProgram program;
    program.maxParticles = 64U;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    VFX::VfxEmitterUpdateOp rate;
    rate.type = Asset::ParticleModuleType::SpawnRate;
    rate.rate.constant = 8.0F;
    program.emitterUpdateOps.push_back(rate);

    VFX::VfxEmitterState cpuState;
    cpuState.spawnCarry = {0.0};
    VfxGpuEmitterScheduleState schedule;
    const std::vector<VFX::VfxParameterValue> parameters;
    std::uint32_t spawnCount = 99U;
    std::string error;

    ASSERT_TRUE(BuildVfxGpuSpawnSchedule(program, cpuState, 0.0625F, 2.0F, true, false,
        1.0F, parameters, schedule, spawnCount, &error)) << error;
    EXPECT_EQ(spawnCount, 0U);
    ASSERT_EQ(schedule.spawnCarry.size(), 1U);
    EXPECT_DOUBLE_EQ(schedule.spawnCarry[0], 0.5);

    ASSERT_TRUE(BuildVfxGpuSpawnSchedule(program, cpuState, 0.0625F, 2.0F, true, false,
        1.0F, parameters, schedule, spawnCount, &error)) << error;
    EXPECT_EQ(spawnCount, 1U);
    EXPECT_DOUBLE_EQ(schedule.spawnCarry[0], 0.0);
    EXPECT_FLOAT_EQ(schedule.emitterAgeSeconds, 0.125F);
}

TEST(ParticleRenderBridgeTest, GpuSpawnScheduleCountsBurstOnlyWhenItsTimeIsCrossed) {
    VFX::ParticleProgram program;
    program.maxParticles = 64U;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    VFX::VfxEmitterUpdateOp burst;
    burst.type = Asset::ParticleModuleType::SpawnBurst;
    burst.time.constant = 0.1F;
    burst.count = 3;
    burst.cycles = 1;
    program.emitterUpdateOps.push_back(burst);

    VFX::VfxEmitterState cpuState;
    cpuState.spawnCarry = {0.0};
    VfxGpuEmitterScheduleState schedule;
    const std::vector<VFX::VfxParameterValue> parameters;
    std::uint32_t spawnCount = 99U;
    std::string error;

    ASSERT_TRUE(BuildVfxGpuSpawnSchedule(program, cpuState, 0.1F, 1.0F, true, false,
        1.0F, parameters, schedule, spawnCount, &error)) << error;
    EXPECT_EQ(spawnCount, 0U);

    ASSERT_TRUE(BuildVfxGpuSpawnSchedule(program, cpuState, 0.1F, 1.0F, true, false,
        1.0F, parameters, schedule, spawnCount, &error)) << error;
    EXPECT_EQ(spawnCount, 3U);
}

TEST(ParticleRenderBridgeTest, GpuSpawnScheduleSplitsLoopBoundaryAndClampsToEmitterCapacity) {
    VFX::ParticleProgram program;
    program.maxParticles = 4U;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    VFX::VfxEmitterUpdateOp rate;
    rate.type = Asset::ParticleModuleType::SpawnRate;
    rate.rate.constant = 1024.0F;
    program.emitterUpdateOps.push_back(rate);

    VFX::VfxEmitterState cpuState;
    cpuState.emitterAge = 0.96875F;
    cpuState.spawnCarry = {0.0};
    VfxGpuEmitterScheduleState schedule;
    const std::vector<VFX::VfxParameterValue> parameters;
    std::uint32_t spawnCount = 0U;
    std::string error;

    ASSERT_TRUE(BuildVfxGpuSpawnSchedule(program, cpuState, 0.0625F, 1.0F, true, false,
        1.0F, parameters, schedule, spawnCount, &error)) << error;
    EXPECT_EQ(spawnCount, 4U);
    EXPECT_FLOAT_EQ(schedule.emitterAgeSeconds, 0.03125F);
    EXPECT_DOUBLE_EQ(schedule.spawnCarry[0], 0.0);
}

TEST(ParticleRenderBridgeTest, GpuSpawnScheduleStoppedEmitterAdvancesClockWithoutEmitting) {
    VFX::ParticleProgram program;
    program.maxParticles = 16U;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    VFX::VfxEmitterUpdateOp rate;
    rate.type = Asset::ParticleModuleType::SpawnRate;
    rate.rate.constant = 100.0F;
    program.emitterUpdateOps.push_back(rate);

    VFX::VfxEmitterState cpuState;
    cpuState.emitterAge = 0.5F;
    cpuState.spawnCarry = {0.75};
    VfxGpuEmitterScheduleState schedule;
    const std::vector<VFX::VfxParameterValue> parameters;
    std::uint32_t spawnCount = 99U;
    std::string error;

    ASSERT_TRUE(BuildVfxGpuSpawnSchedule(program, cpuState, 0.1F, 2.0F, true, true,
        1.0F, parameters, schedule, spawnCount, &error)) << error;
    EXPECT_EQ(spawnCount, 0U);
    EXPECT_FLOAT_EQ(schedule.emitterAgeSeconds, 0.6F);
    EXPECT_DOUBLE_EQ(schedule.spawnCarry[0], 0.75);
}


TEST(ParticleRenderBridgeTest, GpuProgramCompatibility_RejectsUnsupportedSpaceModulesAndRenderers) {
    VFX::ParticleProgram program;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    std::string error;

    program.space = Asset::ParticleSimSpace::Local;
    EXPECT_FALSE(IsVfxGpuEmitterProgramCompatible(program, &error));
    program.space = Asset::ParticleSimSpace::World;

    VFX::VfxParticleUpdateOp unsupported;
    unsupported.type = Asset::ParticleModuleType::CurlNoise;
    program.particleUpdateOps.push_back(unsupported);
    EXPECT_FALSE(IsVfxGpuEmitterProgramCompatible(program, &error));
    program.particleUpdateOps.clear();

    program.renderers.front().type = Asset::ParticleModuleType::RibbonRenderer;
    EXPECT_FALSE(IsVfxGpuEmitterProgramCompatible(program, &error));
}

TEST(ParticleRenderBridgeTest, GpuProgramCompatibility_RejectsNonLiteralGravityAndInvalidDrag) {
    VFX::ParticleProgram program;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    std::string error;

    VFX::VfxParticleUpdateOp gravity;
    gravity.type = Asset::ParticleModuleType::Gravity;
    gravity.vecA.kind = Asset::ParticleValueKind::RandomRange;
    program.particleUpdateOps.push_back(gravity);
    EXPECT_FALSE(IsVfxGpuEmitterProgramCompatible(program, &error));
    program.particleUpdateOps.clear();

    VFX::VfxParticleUpdateOp drag;
    drag.type = Asset::ParticleModuleType::Drag;
    drag.floatA.constant = -1.0F;
    program.particleUpdateOps.push_back(drag);
    EXPECT_FALSE(IsVfxGpuEmitterProgramCompatible(program, &error));
}

TEST(ParticleRenderBridgeTest, BuildGpuSimulationParamsSumsLiteralGravityAndDrag) {
    VFX::ParticleProgram program;
    program.maxParticles = 512U;
    program.seed = 0x1234U;
    program.renderers.push_back(VFX::VfxRendererDesc{});

    VFX::VfxParticleUpdateOp gravityA;
    gravityA.type = Asset::ParticleModuleType::Gravity;
    gravityA.vecA.constant = Math::Vector3{0.0F, -9.8F, 1.0F};
    program.particleUpdateOps.push_back(gravityA);

    VFX::VfxParticleUpdateOp gravityB;
    gravityB.type = Asset::ParticleModuleType::Gravity;
    gravityB.vecA.constant = Math::Vector3{2.0F, 1.8F, -0.25F};
    program.particleUpdateOps.push_back(gravityB);

    VFX::VfxParticleUpdateOp dragA;
    dragA.type = Asset::ParticleModuleType::Drag;
    dragA.floatA.constant = 0.15F;
    program.particleUpdateOps.push_back(dragA);

    VFX::VfxParticleUpdateOp dragB;
    dragB.type = Asset::ParticleModuleType::Drag;
    dragB.floatA.constant = 0.35F;
    program.particleUpdateOps.push_back(dragB);

    VfxGpuSimulationParams params;
    params.spawnCount = 7U;
    std::string error;
    ASSERT_TRUE(BuildVfxGpuSimulationParams(program, 1.0F / 60.0F, params, &error)) << error;
    EXPECT_FLOAT_EQ(params.deltaSeconds, 1.0F / 60.0F);
    EXPECT_FLOAT_EQ(params.accelerationX, 2.0F);
    EXPECT_FLOAT_EQ(params.accelerationY, -8.0F);
    EXPECT_FLOAT_EQ(params.accelerationZ, 0.75F);
    EXPECT_FLOAT_EQ(params.dragCoefficient, 0.5F);
    EXPECT_EQ(params.maxParticles, 512U);
    EXPECT_EQ(params.randomSeed, 0x1234U);
    EXPECT_EQ(params.spawnCount, 0U);
    ASSERT_TRUE(BuildVfxGpuSimulationParams(
        program, 1.0F / 60.0F, params, &error, 1U, 7U)) << error;
    EXPECT_EQ(params.spawnCount, 7U);
    EXPECT_TRUE(error.empty());
}

TEST(ParticleRenderBridgeTest, BuildGpuSimulationParamsRejectsInvalidInputWithoutOverwritingOutput) {
    VFX::ParticleProgram program;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    VfxGpuSimulationParams params;
    params.deltaSeconds = 0.25F;
    params.accelerationY = 17.0F;
    params.maxParticles = 99U;
    std::string error;

    EXPECT_FALSE(BuildVfxGpuSimulationParams(
        program, std::numeric_limits<float>::quiet_NaN(), params, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FLOAT_EQ(params.deltaSeconds, 0.25F);
    EXPECT_FLOAT_EQ(params.accelerationY, 17.0F);
    EXPECT_EQ(params.maxParticles, 99U);

    program.maxParticles = 0U;
    EXPECT_FALSE(BuildVfxGpuSimulationParams(program, 1.0F / 60.0F, params, &error));
    EXPECT_FLOAT_EQ(params.deltaSeconds, 0.25F);
}

TEST(ParticleRenderBridgeTest, BuildGpuSimulationParamsUsesCpuEffectiveSeed) {
    VFX::ParticleProgram program;
    program.maxParticles = 64U;
    program.seed = 0U;
    program.renderers.push_back(VFX::VfxRendererDesc{});
    VfxGpuSimulationParams params;
    std::string error;

    ASSERT_TRUE(BuildVfxGpuSimulationParams(program, 1.0F / 60.0F, params, &error, 77U)) << error;
    EXPECT_EQ(params.randomSeed, 77U);

    program.seed = 123U;
    ASSERT_TRUE(BuildVfxGpuSimulationParams(program, 1.0F / 60.0F, params, &error, 77U)) << error;
    EXPECT_EQ(params.randomSeed, 123U);
}

TEST(ParticleRenderBridgeTest, GpuSpawnShaderAllocatesParticleIdsOnlyAfterCapacityReservation) {
    const std::size_t capacityCheck =
        Shader::VfxGpu::kSimulate.find("if (outputSlot >= capacity)");
    const std::size_t idAllocation =
        Shader::VfxGpu::kSimulate.find("atomicAdd(destinationCounters.nextParticleId, 1u)");
    ASSERT_NE(capacityCheck, std::string_view::npos);
    ASSERT_NE(idAllocation, std::string_view::npos);
    EXPECT_LT(capacityCheck, idAllocation);
}

TEST(ParticleRenderBridgeTest, GpuSpawnShaderUsesCpuParticleSeedHash) {
    EXPECT_NE(Shader::VfxGpu::kSimulate.find("uint HashVfxSeed(uint emitterSeed, uint particleId)"),
              std::string_view::npos);
    EXPECT_NE(Shader::VfxGpu::kSimulate.find(
                  "HashVfxSeed(params.countsAndSeed.z, particleId)"),
              std::string_view::npos);
    EXPECT_EQ(Shader::VfxGpu::kSimulate.find("HashSeed(particleId ^"), std::string_view::npos);
}

TEST(ParticleRenderBridgeTest, ResourceStoreKeepsUnsupportedProgramsOnCpuWithoutAllocatingGpuOwnership) {
    VFX::VfxWorld world;
    const Asset::ParticleSystemAsset sparks =
        VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Sparks);
    const VFX::VfxHandle handle = world.SpawnFromAsset("unsupported-gpu-program", sparks);
    ASSERT_TRUE(handle.IsValid());

    NullRenderDevice device;
    ComputeSystem computeSystem(device);
    VfxGpuEmitterResourceStore resources(device, computeSystem);
    std::string error;
    EXPECT_FALSE(resources.MigrateEmitter(world, handle, 0U, 91U, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(resources.GetEntryCount(), 0U);
    const VFX::VfxInstance* const instance = world.TryGetInstance(handle);
    ASSERT_NE(instance, nullptr);
    const VFX::VfxEmitterOwnership* const ownership =
        instance->GetSimulationOwnership().TryGet(0U);
    ASSERT_NE(ownership, nullptr);
    EXPECT_TRUE(ownership->CanSimulateCpu());
}

} // namespace AE::Render::Tests

