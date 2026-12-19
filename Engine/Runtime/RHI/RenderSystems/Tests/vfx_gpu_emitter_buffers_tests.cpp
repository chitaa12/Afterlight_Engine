// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "vfx_gpu_emitter_buffers.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "particle_render_bridge.h"
#include "vfx_templates.h"
#include "vfx_world.h"
#include "null_render_device.h"
#include "recorded_command.h"

namespace AE::Render::Tests {
namespace {

[[nodiscard]] VfxGpuParticleState MakeParticle(const std::uint32_t id) {
    VfxGpuParticleState particle;
    particle.positionX = 0.125F + static_cast<float>(id) * 0.3F;
    particle.positionY = -2.75F + static_cast<float>(id) * 0.17F;
    particle.positionZ = 13.375F - static_cast<float>(id) * 0.9F;
    particle.ageSeconds = 0.015F;
    particle.velocityX = 1.125F - static_cast<float>(id) * 0.23F;
    particle.velocityY = 0.775F + static_cast<float>(id) * 0.31F;
    particle.velocityZ = -4.25F + static_cast<float>(id) * 0.13F;
    particle.lifetimeSeconds = 0.5F + static_cast<float>(id) * 0.01F;
    particle.colorR = 0.25F;
    particle.colorG = 0.5F;
    particle.colorB = 0.75F;
    particle.colorA = 1.0F;
    particle.sizeX = 0.8F;
    particle.sizeY = 1.2F;
    particle.rotationRadians = 0.3F;
    particle.spinRadiansPerSecond = 0.7F;
    particle.id = id;
    particle.seed = id * 17U + 3U;
    particle.flags = kVfxGpuParticleAlive;
    return particle;
}

[[nodiscard]] std::vector<VfxGpuParticleState> MakeParticles(const std::size_t count) {
    std::vector<VfxGpuParticleState> particles;
    particles.reserve(count);
    for (std::size_t index = 0U; index < count; ++index) {
        particles.push_back(MakeParticle(static_cast<std::uint32_t>(index + 1U)));
    }
    return particles;
}

[[nodiscard]] VfxGpuSimulationParams MakeParams() {
    VfxGpuSimulationParams params;
    params.deltaSeconds = 1.0F / 60.0F;
    params.accelerationY = -9.81F;
    params.dragCoefficient = 0.15F;
    params.spawnLifetimeSeconds = 1.25F;
    params.spawnCount = 4U;
    params.randomSeed = 0x12345678U;
    params.spawnPositionX = 1.25F;
    params.spawnVelocityY = 2.5F;
    params.spawnColorR = 1.5F;
    params.spawnColorG = 0.4F;
    params.spawnSizeX = 0.75F;
    params.spawnSizeY = 1.1F;
    return params;
}

class VfxGpuEmitterBuffersTest : public ::testing::Test {
protected:
    NullRenderDevice device;
};

TEST(VfxGpuEmitterBuffersAbiTest, HostRecordsMatchTheVersionOneStd430Contract) {
    EXPECT_EQ(sizeof(VfxGpuParticleState), 80U);
    EXPECT_EQ(alignof(VfxGpuParticleState), 16U);
    EXPECT_EQ(offsetof(VfxGpuParticleState, velocityX), 16U);
    EXPECT_EQ(offsetof(VfxGpuParticleState, colorR), 32U);
    EXPECT_EQ(offsetof(VfxGpuParticleState, sizeX), 48U);
    EXPECT_EQ(offsetof(VfxGpuParticleState, id), 64U);
    EXPECT_EQ(sizeof(VfxGpuParticleCounters), 16U);
    EXPECT_EQ(sizeof(VfxGpuSimulationParams), 96U);
    EXPECT_EQ(offsetof(VfxGpuSimulationParams, spawnCount), 80U);
}

TEST_F(VfxGpuEmitterBuffersTest, InitializeAllocatesPersistentPingPongAndIndirectResources) {
    VfxGpuEmitterBuffers buffers(device);
    ASSERT_TRUE(buffers.Initialize(65U));

    EXPECT_TRUE(buffers.IsInitialized());
    EXPECT_FALSE(buffers.HasSeedState());
    EXPECT_EQ(buffers.GetCapacity(), 128U);
    EXPECT_NE(buffers.GetCurrentParticleBuffer(), kInvalidBufferHandle);
    EXPECT_NE(buffers.GetNextParticleBuffer(), kInvalidBufferHandle);
    EXPECT_NE(buffers.GetCurrentCounterBuffer(), kInvalidBufferHandle);
    EXPECT_NE(buffers.GetNextCounterBuffer(), kInvalidBufferHandle);
    EXPECT_NE(buffers.GetIndirectDrawCommandBuffer(), kInvalidBufferHandle);
    EXPECT_NE(buffers.GetSpriteInstanceBuffer(), kInvalidBufferHandle);
    EXPECT_NE(buffers.GetParameterBuffer(), kInvalidBufferHandle);
    EXPECT_EQ(device.GetLiveResourceCount(), 9U);

    BufferDesc particleDesc;
    ASSERT_EQ(device.GetBufferDesc(buffers.GetCurrentParticleBuffer(), particleDesc),
              RenderOperationResult::Success);
    EXPECT_EQ(particleDesc.usage, BufferUsage::Storage);
    EXPECT_EQ(particleDesc.memory, BufferMemory::DeviceLocal);
    EXPECT_EQ(particleDesc.sizeBytes, 128U * sizeof(VfxGpuParticleState));

    BufferDesc drawDesc;
    ASSERT_EQ(device.GetBufferDesc(buffers.GetIndirectDrawCommandBuffer(), drawDesc),
              RenderOperationResult::Success);
    EXPECT_EQ(drawDesc.usage, BufferUsage::IndirectStorage);

    EXPECT_TRUE(buffers.Initialize(32U));
    EXPECT_EQ(buffers.GetCapacity(), 128U);
    EXPECT_EQ(buffers.GetDiagnostics().bufferSetAllocations, 1U);
}

TEST_F(VfxGpuEmitterBuffersTest, SeedUploadPreservesParticleAbiAndInitializesCounters) {
    VfxGpuEmitterBuffers buffers(device);
    const auto particles = MakeParticles(7U);
    ASSERT_TRUE(buffers.UploadInitialState(particles));

    EXPECT_TRUE(buffers.HasSeedState());
    EXPECT_EQ(buffers.GetCapacity(), 8U);
    EXPECT_EQ(buffers.GetDiagnostics().seedUploads, 1U);

    std::vector<VfxGpuParticleState> readback(particles.size());
    ASSERT_TRUE(device.ReadbackBuffer(
        buffers.GetCurrentParticleBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(readback.data()),
                             readback.size() * sizeof(VfxGpuParticleState)}));
    EXPECT_EQ(readback, particles);

    VfxGpuParticleCounters counters;
    ASSERT_TRUE(device.ReadbackBuffer(
        buffers.GetCurrentCounterBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(&counters), sizeof(counters)}));
    EXPECT_EQ(counters.liveCount, particles.size());
    EXPECT_EQ(counters.nextParticleId, 8U);

    VfxGpuParticleCounters emptyCounters{99U, 99U, 99U, 99U};
    ASSERT_TRUE(device.ReadbackBuffer(
        buffers.GetNextCounterBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(&emptyCounters), sizeof(emptyCounters)}));
    EXPECT_EQ(emptyCounters.liveCount, 0U);
    EXPECT_EQ(emptyCounters.spawnOverflowCount, 0U);
}

TEST_F(VfxGpuEmitterBuffersTest, SeedUploadPreservesExplicitCpuParticleIdCursor) {
    VfxGpuEmitterBuffers buffers(device);
    const auto particles = MakeParticles(2U);
    ASSERT_TRUE(buffers.UploadInitialState(particles, 99U));

    VfxGpuParticleCounters counters;
    ASSERT_TRUE(device.ReadbackBuffer(
        buffers.GetCurrentCounterBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(&counters), sizeof(counters)}));
    EXPECT_EQ(counters.liveCount, particles.size());
    EXPECT_EQ(counters.nextParticleId, 99U);
}

TEST_F(VfxGpuEmitterBuffersTest, RejectsParticleIdCursorThatWouldReuseAnAliveParticleId) {
    VfxGpuEmitterBuffers buffers(device);
    ASSERT_TRUE(buffers.Initialize(4U));
    const auto particles = MakeParticles(3U);

    EXPECT_FALSE(buffers.UploadInitialState(particles, 3U));
    EXPECT_FALSE(buffers.HasSeedState());

    VfxGpuParticleCounters counters{99U, 99U, 99U, 99U};
    ASSERT_TRUE(device.ReadbackBuffer(
        buffers.GetCurrentCounterBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(&counters), sizeof(counters)}));
    EXPECT_EQ(counters.liveCount, 0U);
    EXPECT_EQ(counters.nextParticleId, 0U);

    ASSERT_TRUE(buffers.UploadInitialState(particles, 4U));
    EXPECT_TRUE(buffers.HasSeedState());
}
 
TEST_F(VfxGpuEmitterBuffersTest, RejectsInvalidOrDuplicateParticleSeedsWithoutTakingOwnership) {
    VfxGpuEmitterBuffers buffers(device);
    ASSERT_TRUE(buffers.Initialize(8U));

    auto duplicate = MakeParticles(2U);
    duplicate[1].id = duplicate[0].id;
    EXPECT_FALSE(buffers.UploadInitialState(duplicate));
    EXPECT_FALSE(buffers.HasSeedState());

    auto nonFinite = MakeParticles(1U);
    nonFinite[0].positionX = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(buffers.UploadInitialState(nonFinite));
    EXPECT_FALSE(buffers.HasSeedState());

    auto dead = MakeParticles(1U);
    dead[0].flags = 0U;
    EXPECT_FALSE(buffers.UploadInitialState(dead));
    EXPECT_FALSE(buffers.HasSeedState());

    EXPECT_EQ(buffers.GetDiagnostics().rejectedOperations, 3U);
}

TEST_F(VfxGpuEmitterBuffersTest, ParametersAreValidatedAndUseAThreeSlotFrameRing) {
    VfxGpuEmitterBuffers buffers(device);
    ASSERT_TRUE(buffers.UploadInitialState(MakeParticles(3U)));

    const BufferHandle firstSlot = buffers.GetParameterBuffer();
    VfxGpuSimulationParams params = MakeParams();
    ASSERT_TRUE(buffers.UploadParameters(params));
    EXPECT_EQ(buffers.GetDiagnostics().parameterUploads, 1U);

    params.deltaSeconds = std::numeric_limits<float>::infinity();
    EXPECT_FALSE(buffers.UploadParameters(params));
    EXPECT_EQ(buffers.GetParameterBuffer(), firstSlot);
    EXPECT_EQ(buffers.GetDiagnostics().rejectedOperations, 1U);
}

TEST_F(VfxGpuEmitterBuffersTest, RecordsCounterClearThenSimulationAndSwapsOnlyAfterBothAreRecorded) {
    VfxGpuEmitterBuffers buffers(device);
    ASSERT_TRUE(buffers.UploadInitialState(MakeParticles(9U)));
    ASSERT_TRUE(buffers.UploadParameters(MakeParams()));

    ComputeSystem computeSystem(device);
    ComputeProgramDesc clearDesc;
    clearDesc.sourceCode = "null-model clear kernel";
    clearDesc.debugName = "VfxParticleCounterClear";
    const PipelineHandle clearProgram = computeSystem.CreateProgram(clearDesc);
    ASSERT_NE(clearProgram, kInvalidPipelineHandle);

    ComputeProgramDesc simulationDesc;
    simulationDesc.sourceCode = "null-model VFX simulation kernel";
    simulationDesc.debugName = "VfxParticleSimulation";
    const PipelineHandle simulationProgram = computeSystem.CreateProgram(simulationDesc);
    ASSERT_NE(simulationProgram, kInvalidPipelineHandle);

    const BufferHandle inputBefore = buffers.GetCurrentParticleBuffer();
    const BufferHandle outputBefore = buffers.GetNextParticleBuffer();
    const BufferHandle parameterBefore = buffers.GetParameterBuffer();
    std::unique_ptr<ICommandBuffer> commands = device.CreateCommandBuffer();
    ASSERT_NE(commands, nullptr);

    ASSERT_TRUE(buffers.RecordStep(*commands, computeSystem, clearProgram, simulationProgram));
    EXPECT_EQ(buffers.GetCurrentParticleBuffer(), outputBefore);
    EXPECT_EQ(buffers.GetNextParticleBuffer(), inputBefore);
    EXPECT_NE(buffers.GetParameterBuffer(), parameterBefore);
    EXPECT_EQ(buffers.GetDiagnostics().dispatchesRecorded, 1U);
    EXPECT_EQ(computeSystem.GetQueuedDispatchCount(), 0U);

    device.Submit(std::move(commands));
    const auto& recorded = device.GetLastSubmittedCommands();
    ASSERT_EQ(recorded.size(), 14U);

    std::size_t dispatchCount = 0U;
    std::size_t storageBindCount = 0U;
    for (const RecordedCommand& command : recorded) {
        if (std::holds_alternative<DispatchCommand>(command)) {
            ++dispatchCount;
        } else if (std::holds_alternative<BindStorageBufferCommand>(command)) {
            ++storageBindCount;
        }
    }
    EXPECT_EQ(dispatchCount, 2U);
    EXPECT_EQ(storageBindCount, 10U);

    EXPECT_FALSE(buffers.RecordStep(*device.CreateCommandBuffer(), computeSystem,
                                   clearProgram, simulationProgram))
        << "a new parameter snapshot is required before another step";
}

TEST_F(VfxGpuEmitterBuffersTest, GrownGenerationStaysAliveWhileAnOlderCommandBufferRetainsIt) {
    VfxGpuEmitterBuffers buffers(device);
    ASSERT_TRUE(buffers.Initialize(64U));
    const BufferHandle oldParticleBuffer = buffers.GetCurrentParticleBuffer();

    std::unique_ptr<ICommandBuffer> oldCommands = device.CreateCommandBuffer();
    ASSERT_NE(oldCommands, nullptr);
    ASSERT_TRUE(buffers.RetainIn(*oldCommands));

    ASSERT_TRUE(buffers.EnsureCapacity(65U));
    EXPECT_EQ(buffers.GetCapacity(), 128U);
    EXPECT_NE(buffers.GetCurrentParticleBuffer(), oldParticleBuffer);
    EXPECT_EQ(device.GetLiveResourceCount(), 18U);

    oldCommands.reset();
    EXPECT_EQ(device.CollectRetiredBuffers(), 9U);
    EXPECT_EQ(device.GetLiveResourceCount(), 9U);
}

TEST_F(VfxGpuEmitterBuffersTest, RefusesGrowthAfterSeedingWithoutLosingGpuOwnedParticles) {
    VfxGpuEmitterBuffers buffers(device);
    const auto particles = MakeParticles(2U);
    ASSERT_TRUE(buffers.UploadInitialState(particles));
    const BufferHandle originalBuffer = buffers.GetCurrentParticleBuffer();

    EXPECT_FALSE(buffers.EnsureCapacity(9U));
    EXPECT_EQ(buffers.GetCapacity(), 2U);
    EXPECT_EQ(buffers.GetCurrentParticleBuffer(), originalBuffer);
    EXPECT_TRUE(buffers.HasSeedState());

    std::vector<VfxGpuParticleState> readback(particles.size());
    ASSERT_TRUE(device.ReadbackBuffer(
        originalBuffer,
        std::span<std::byte>{reinterpret_cast<std::byte*>(readback.data()),
                             readback.size() * sizeof(VfxGpuParticleState)}));
    EXPECT_EQ(readback, particles);
    EXPECT_EQ(buffers.GetDiagnostics().rejectedOperations, 1U);
}

TEST_F(VfxGpuEmitterBuffersTest, CpuToGpuMigrationUploadsSnapshotBeforeCommittingOwnership) {
    VFX::VfxWorld world;
    Asset::ParticleSystemAsset asset = VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Empty);
    asset.emitters.front().particleSpawn.clear();
    const VFX::VfxHandle handle = world.SpawnFromAsset("gpu-migration-test", asset);
    ASSERT_TRUE(handle.IsValid());
    world.Tick(0.25F);

    VFX::VfxInstance* const instance = world.TryGetInstance(handle);
    ASSERT_NE(instance, nullptr);
    ASSERT_GT(instance->GetEmitterCount(), 0U);
    const auto& state = instance->GetEmitterState(0U);
    ASSERT_GT(state.liveCount, 0U);
    ASSERT_TRUE(state.velX.empty());
    ASSERT_TRUE(state.colR.empty());
    ASSERT_TRUE(state.sizeX.empty());
    ASSERT_TRUE(state.rotation.empty());
    ASSERT_TRUE(state.spin.empty());
    ASSERT_TRUE(instance->GetSimulationOwnership().TryGet(0U)->CanSimulateCpu());

    VfxGpuEmitterBuffers buffers(device);
    std::string error;
    ASSERT_TRUE(ParticleRenderBridge::MigrateEmitterToGpu(
        *instance, 0U, 17U, buffers, &error)) << error;

    const VFX::VfxEmitterOwnership* const ownership =
        instance->GetSimulationOwnership().TryGet(0U);
    ASSERT_NE(ownership, nullptr);
    EXPECT_TRUE(ownership->CanSimulateGpu());
    EXPECT_TRUE(buffers.HasSeedState());

    VfxGpuParticleCounters counters;
    ASSERT_TRUE(device.ReadbackBuffer(
        buffers.GetCurrentCounterBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(&counters), sizeof(counters)}));
    EXPECT_EQ(counters.liveCount, state.liveCount);
    EXPECT_EQ(counters.nextParticleId, state.nextId);

    std::vector<VfxGpuParticleState> uploaded(state.liveCount);
    ASSERT_TRUE(device.ReadbackBuffer(
        buffers.GetCurrentParticleBuffer(),
        std::as_writable_bytes(std::span{uploaded})));
    for (std::size_t i = 0U; i < uploaded.size(); ++i) {
        VfxGpuParticleState expected;
        expected.positionX = state.posX[i];
        expected.positionY = state.posY[i];
        expected.positionZ = state.posZ[i];
        expected.ageSeconds = state.age[i];
        expected.lifetimeSeconds = state.lifetime[i];
        expected.id = state.id[i];
        expected.seed = state.seed[i];
        EXPECT_EQ(uploaded[i], expected);
    }
}

TEST_F(VfxGpuEmitterBuffersTest, CpuToGpuMigrationRejectsUnsupportedSpawnWithoutTakingOwnership) {
    VFX::VfxWorld world;
    const auto sparks = VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Sparks);
    const auto handle = world.SpawnFromAsset("gpu-unsupported-migration-test", sparks);
    ASSERT_TRUE(handle.IsValid());
    world.Tick(1.0F / 30.0F);

    VFX::VfxInstance* const instance = world.TryGetInstance(handle);
    ASSERT_NE(instance, nullptr);
    ASSERT_GT(instance->GetEmitterState(0U).liveCount, 0U);
    const std::size_t liveResources = device.GetLiveResourceCount();
    VfxGpuEmitterBuffers buffers(device);
    std::string error;
    EXPECT_FALSE(ParticleRenderBridge::MigrateEmitterToGpu(*instance, 0U, 17U, buffers, &error));
    EXPECT_NE(error.find("particle-spawn"), std::string::npos);
    EXPECT_TRUE(instance->GetSimulationOwnership().TryGet(0U)->CanSimulateCpu());
    EXPECT_FALSE(buffers.HasSeedState());
    EXPECT_EQ(device.GetLiveResourceCount(), liveResources);
}

TEST_F(VfxGpuEmitterBuffersTest, ResourceStoreRefusesOwnershipWithoutAComputeBackend) {
    VFX::VfxWorld world;
    const Asset::ParticleSystemAsset sparks =
        VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Sparks);
    const VFX::VfxHandle handle = world.SpawnFromAsset("gpu-resource-store-test", sparks);
    ASSERT_TRUE(handle.IsValid());
    world.Tick(1.0F / 30.0F);

    ComputeSystem computeSystem(device);
    VfxGpuEmitterResourceStore resources(device, computeSystem);
    std::string error;
    EXPECT_FALSE(resources.MigrateEmitter(world, handle, 0U, 31U, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(resources.GetEntryCount(), 0U);
    EXPECT_EQ(resources.TryGetBuffers(handle, 0U), nullptr);
    EXPECT_EQ(resources.TryGetSimulation(handle, 0U), nullptr);
    EXPECT_TRUE(world.TryGetInstance(handle)->GetSimulationOwnership().TryGet(0U)->CanSimulateCpu());
    EXPECT_EQ(device.GetLiveResourceCount(), 0U);
}

TEST_F(VfxGpuEmitterBuffersTest, ResourceStoreDoesNotBindRecycledHandlesWhenBackendIsUnavailable) {
    VFX::VfxWorld world;
    const Asset::ParticleSystemAsset sparks =
        VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Sparks);
    const VFX::VfxHandle first = world.SpawnFromAsset("gpu-resource-generation-test", sparks);
    ASSERT_TRUE(first.IsValid());
    world.Tick(1.0F / 30.0F);

    ComputeSystem computeSystem(device);
    VfxGpuEmitterResourceStore resources(device, computeSystem);
    std::string error;
    EXPECT_FALSE(resources.MigrateEmitter(world, first, 0U, 41U, &error));
    ASSERT_TRUE(world.Kill(first));

    const VFX::VfxHandle recycled = world.SpawnFromAsset("gpu-resource-generation-test", sparks);
    ASSERT_TRUE(recycled.IsValid());
    EXPECT_EQ(recycled.index, first.index);
    EXPECT_NE(recycled.generation, first.generation);
    EXPECT_EQ(resources.TryGetBuffers(recycled, 0U), nullptr);
    EXPECT_EQ(resources.TryGetSimulation(recycled, 0U), nullptr);
    EXPECT_EQ(resources.RetireInvalid(world), 0U);
    EXPECT_EQ(resources.GetEntryCount(), 0U);
    EXPECT_EQ(device.GetLiveResourceCount(), 0U);
}

TEST_F(VfxGpuEmitterBuffersTest, ResourceStoreRollsBackProvisionalEntryWhenTransferCannotStart) {
    VFX::VfxWorld world;
    const Asset::ParticleSystemAsset sparks =
        VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Sparks);
    const VFX::VfxHandle handle = world.SpawnFromAsset("gpu-resource-rollback-test", sparks);
    ASSERT_TRUE(handle.IsValid());
    VFX::VfxInstance* const instance = world.TryGetInstance(handle);
    ASSERT_NE(instance, nullptr);
    ASSERT_TRUE(instance->BeginEmitterSimulationTransfer(
        0U, VFX::VfxSimulationOwner::Gpu, 53U));

    ComputeSystem computeSystem(device);
    VfxGpuEmitterResourceStore resources(device, computeSystem);
    std::string error;
    EXPECT_FALSE(resources.MigrateEmitter(world, handle, 0U, 54U, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(resources.GetEntryCount(), 0U);
    EXPECT_EQ(resources.TryGetBuffers(handle, 0U), nullptr);
    EXPECT_EQ(device.GetLiveResourceCount(), 0U);
    ASSERT_TRUE(instance->AbortEmitterSimulationTransfer(0U, 53U));
    ASSERT_TRUE(instance->GetSimulationOwnership().TryGet(0U)->CanSimulateCpu());
}

TEST_F(VfxGpuEmitterBuffersTest, RejectsZeroAndExcessiveCapacity) {
    VfxGpuEmitterBuffers buffers(device);
    EXPECT_FALSE(buffers.Initialize(0U));
    EXPECT_FALSE(buffers.Initialize(kVfxGpuMaximumParticleCapacity + 1U));
    EXPECT_FALSE(buffers.IsInitialized());
    EXPECT_EQ(buffers.GetDiagnostics().rejectedOperations, 2U);
}

} // namespace
} // namespace AE::Render::Tests
