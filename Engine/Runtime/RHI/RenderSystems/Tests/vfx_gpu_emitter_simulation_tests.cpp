// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "vfx_gpu_emitter_simulation.h"
#include "particle_render_bridge.h"
#include "vfx_templates.h"
#include "vfx_values.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "event_system.h"
#include "compute_system.h"
#include "null_render_device.h"
#include "window_manager.h"

#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <GL/gl.h>

#include "gl_render_device.h"

namespace AE::Render::Tests {
namespace {

[[nodiscard]] VfxGpuParticleState MakeGpuParticle(const std::uint32_t id,
                                                   const float lifetime = 5.0F) {
    VfxGpuParticleState particle;
    particle.positionX = 0.125F + static_cast<float>(id) * 0.3F;
    particle.positionY = -2.75F + static_cast<float>(id) * 0.17F;
    particle.positionZ = 13.375F - static_cast<float>(id) * 0.9F;
    particle.ageSeconds = 0.015F;
    particle.velocityX = 1.125F - static_cast<float>(id) * 0.23F;
    particle.velocityY = 0.775F + static_cast<float>(id) * 0.31F;
    particle.velocityZ = -4.25F + static_cast<float>(id) * 0.13F;
    particle.lifetimeSeconds = lifetime;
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

[[nodiscard]] std::vector<VfxGpuParticleState> MakeGpuParticles(
    const std::size_t count, const float lifetime = 5.0F) {
    std::vector<VfxGpuParticleState> particles;
    particles.reserve(count);
    for (std::size_t index = 0U; index < count; ++index) {
        particles.push_back(MakeGpuParticle(static_cast<std::uint32_t>(index + 1U), lifetime));
    }
    return particles;
}

[[nodiscard]] std::vector<VfxGpuParticleState> SimulateCpuReference(
    const std::vector<VfxGpuParticleState>& source,
    const VfxGpuSimulationParams& params) {
    std::vector<VfxGpuParticleState> result;
    result.reserve(std::min<std::size_t>(params.maxParticles, source.size() + params.spawnCount));
    const float dt = params.deltaSeconds;
    std::uint32_t nextParticleId = 0U;

    for (VfxGpuParticleState particle : source) {
        nextParticleId = std::max(nextParticleId, particle.id + 1U);
        if ((particle.flags & kVfxGpuParticleAlive) == 0U) {
            continue;
        }
        particle.velocityX +=
            (params.accelerationX - particle.velocityX * params.dragCoefficient) * dt;
        particle.velocityY +=
            (params.accelerationY - particle.velocityY * params.dragCoefficient) * dt;
        particle.velocityZ +=
            (params.accelerationZ - particle.velocityZ * params.dragCoefficient) * dt;
        particle.positionX += particle.velocityX * dt;
        particle.positionY += particle.velocityY * dt;
        particle.positionZ += particle.velocityZ * dt;
        particle.ageSeconds += dt;
        particle.lifetimeSeconds -= dt;
        particle.rotationRadians += particle.spinRadiansPerSecond * dt;
        if (particle.lifetimeSeconds > 0.0F) {
            result.push_back(particle);
        }
    }

    for (std::uint32_t index = 0U; index < params.spawnCount; ++index) {
        VfxGpuParticleState particle;
        particle.positionX = params.spawnPositionX;
        particle.positionY = params.spawnPositionY;
        particle.positionZ = params.spawnPositionZ;
        particle.velocityX = params.spawnVelocityX;
        particle.velocityY = params.spawnVelocityY;
        particle.velocityZ = params.spawnVelocityZ;
        particle.lifetimeSeconds = params.spawnLifetimeSeconds;
        particle.colorR = params.spawnColorR;
        particle.colorG = params.spawnColorG;
        particle.colorB = params.spawnColorB;
        particle.colorA = params.spawnColorA;
        particle.sizeX = params.spawnSizeX;
        particle.sizeY = params.spawnSizeY;
        particle.rotationRadians = params.spawnRotationRadians;
        particle.spinRadiansPerSecond = params.spawnSpinRadiansPerSecond;
        particle.id = nextParticleId++;
        particle.seed = VFX::HashVfxSeed(params.randomSeed,particle.id);
        particle.flags = kVfxGpuParticleAlive;
        result.push_back(particle);
    }

    std::sort(result.begin(), result.end(),
              [](const VfxGpuParticleState& lhs, const VfxGpuParticleState& rhs) {
                  return lhs.id < rhs.id;
              });
    if (result.size() > params.maxParticles) {
        result.resize(params.maxParticles);
    }
    return result;
}

void ExpectGpuParticlesMatchCpuReference(
    const std::vector<VfxGpuParticleState>& actual,
    const std::vector<VfxGpuParticleState>& expected) {
    ASSERT_EQ(actual.size(), expected.size());
    for (std::size_t index = 0U; index < expected.size(); ++index) {
        const VfxGpuParticleState& a = actual[index];
        const VfxGpuParticleState& e = expected[index];
        SCOPED_TRACE("particle id " + std::to_string(e.id));
        EXPECT_EQ(a.id, e.id);
        EXPECT_EQ(a.seed, e.seed);
        EXPECT_EQ(a.flags, e.flags);
        EXPECT_NEAR(a.positionX, e.positionX, 2.0e-5F);
        EXPECT_NEAR(a.positionY, e.positionY, 2.0e-5F);
        EXPECT_NEAR(a.positionZ, e.positionZ, 2.0e-5F);
        EXPECT_NEAR(a.velocityX, e.velocityX, 2.0e-5F);
        EXPECT_NEAR(a.velocityY, e.velocityY, 2.0e-5F);
        EXPECT_NEAR(a.velocityZ, e.velocityZ, 2.0e-5F);
        EXPECT_NEAR(a.ageSeconds, e.ageSeconds, 2.0e-5F);
        EXPECT_NEAR(a.lifetimeSeconds, e.lifetimeSeconds, 2.0e-5F);
        EXPECT_NEAR(a.colorR, e.colorR, 2.0e-5F);
        EXPECT_NEAR(a.colorG, e.colorG, 2.0e-5F);
        EXPECT_NEAR(a.colorB, e.colorB, 2.0e-5F);
        EXPECT_NEAR(a.colorA, e.colorA, 2.0e-5F);
        EXPECT_NEAR(a.sizeX, e.sizeX, 2.0e-5F);
        EXPECT_NEAR(a.sizeY, e.sizeY, 2.0e-5F);
        EXPECT_NEAR(a.rotationRadians, e.rotationRadians, 2.0e-5F);
        EXPECT_NEAR(a.spinRadiansPerSecond, e.spinRadiansPerSecond, 2.0e-5F);
    }
}

[[nodiscard]] VfxGpuSimulationParams MakeGpuParams(const std::uint32_t spawnCount) {
    VfxGpuSimulationParams params;
    params.deltaSeconds = 1.0F / 60.0F;
    params.accelerationY = -9.81F;
    params.dragCoefficient = 0.15F;
    params.spawnLifetimeSeconds = 1.25F;
    params.spawnSizeX = 0.75F;
    params.spawnSizeY = 1.1F;
    params.spawnPositionX = 1.25F;
    params.spawnPositionY = -0.5F;
    params.spawnPositionZ = 2.0F;
    params.spawnVelocityX = 0.25F;
    params.spawnVelocityY = 2.5F;
    params.spawnVelocityZ = -0.75F;
    params.spawnColorR = 1.5F;
    params.spawnColorG = 0.4F;
    params.spawnColorB = 0.2F;
    params.spawnColorA = 0.9F;
    params.spawnCount = spawnCount;
    params.randomSeed = 0x12345678U;
    return params;
}

[[nodiscard]] Window::WindowDesc MakeVfxGpuTestWindowDesc() {
    Window::WindowDesc desc;
    desc.title = "ae_vfx_gpu_emitter_simulation_ae_tests";
    desc.width = 64;
    desc.height = 64;
    desc.glVersionMajor = 4;
    desc.glVersionMinor = 5;
    return desc;
}

class VfxGpuEmitterSimulationGlTest : public ::testing::Test {
protected:
    void SetUp() override {
        windowManager =
            std::make_unique<Window::WindowManager>(eventSystem, MakeVfxGpuTestWindowDesc());
        if (!windowManager->IsValid()) {
            GTEST_SKIP() << "No display available for OpenGL compute tests (run under xvfb-run).";
        }

        renderDevice = std::make_unique<GlRenderDevice>(*windowManager);
        if (!renderDevice->IsUsable()) {
            GTEST_SKIP() << "GlRenderDevice is unusable on this display.";
        }
        if (renderDevice->GetCapabilities().storageBuffers != RenderFeatureSupport::Native) {
            GTEST_SKIP() << "This OpenGL context does not expose native compute/storage buffers.";
        }

        computeSystem = std::make_unique<ComputeSystem>(*renderDevice);
        simulation =
            std::make_unique<VfxGpuEmitterSimulation>(*renderDevice, *computeSystem);
        std::string infoLog;
        ASSERT_TRUE(simulation->Initialize(16U, &infoLog)) << infoLog;
    }

    void RunStep(const VfxGpuSimulationParams& params) {
        std::unique_ptr<ICommandBuffer> commands = renderDevice->CreateCommandBuffer();
        ASSERT_NE(commands, nullptr);
        ASSERT_TRUE(simulation->Step(*commands, params));
        renderDevice->Submit(std::move(commands));
    }

    [[nodiscard]] VfxGpuParticleCounters ReadCounters() {
        VfxGpuParticleCounters counters{};
        EXPECT_TRUE(renderDevice->ReadbackBuffer(
            simulation->GetCounterBuffer(),
            std::span<std::byte>{reinterpret_cast<std::byte*>(&counters), sizeof(counters)}));
        return counters;
    }

    [[nodiscard]] DrawIndexedIndirectCommand ReadDrawCommand() {
        DrawIndexedIndirectCommand command{};
        EXPECT_TRUE(renderDevice->ReadbackBuffer(
            simulation->GetIndirectDrawCommandBuffer(),
            std::span<std::byte>{reinterpret_cast<std::byte*>(&command), sizeof(command)}));
        return command;
    }

    [[nodiscard]] std::vector<VfxGpuParticleState> ReadRawParticles(const std::size_t count) {
        std::vector<VfxGpuParticleState> particles(count);
        if (count != 0U) {
            EXPECT_TRUE(renderDevice->ReadbackBuffer(
                simulation->GetParticleBuffer(),
                std::span<std::byte>{reinterpret_cast<std::byte*>(particles.data()),
                                     particles.size() * sizeof(VfxGpuParticleState)}));
        }
        return particles;
    }

    [[nodiscard]] std::vector<VfxGpuParticleState> ReadParticles(const std::size_t count) {
        auto particles = ReadRawParticles(count);
        std::sort(particles.begin(), particles.end(),
                  [](const VfxGpuParticleState& lhs, const VfxGpuParticleState& rhs) {
                      return lhs.id < rhs.id;
                  });
        return particles;
    }

    Events::EventSystem eventSystem;
    std::unique_ptr<Window::WindowManager> windowManager;
    std::unique_ptr<GlRenderDevice> renderDevice;
    std::unique_ptr<ComputeSystem> computeSystem;
    std::unique_ptr<VfxGpuEmitterSimulation> simulation;
};

TEST(VfxGpuEmitterSimulationContractTest, NullBackendNeverClaimsNativeGpuExecution) {
    NullRenderDevice device;
    ComputeSystem computeSystem(device);
    VfxGpuEmitterSimulation simulation(device, computeSystem);
    std::string infoLog;

    EXPECT_FALSE(simulation.Initialize(32U, &infoLog));
    EXPECT_FALSE(simulation.IsReady());
    EXPECT_NE(infoLog.find("CPU fallback"), std::string::npos);
}


TEST(VfxGpuEmitterSimulationContractTest, CanBindExternallyOwnedGpuBuffersWithoutDuplicatingThem) {
    NullRenderDevice device;
    ComputeSystem computeSystem(device);
    VfxGpuEmitterBuffers retained(device);
    const auto particles = MakeGpuParticles(2U);
    ASSERT_TRUE(retained.UploadInitialState(particles));
    const std::size_t resourceCount = device.GetLiveResourceCount();

    VfxGpuEmitterSimulation simulation(device, computeSystem, retained);
    EXPECT_EQ(&simulation.GetBuffers(), &retained);
    EXPECT_TRUE(simulation.GetBuffers().HasSeedState());
    EXPECT_EQ(simulation.GetParticleBuffer(), retained.GetCurrentParticleBuffer());
    EXPECT_EQ(device.GetLiveResourceCount(), resourceCount)
        << "binding externally owned buffers must not allocate a second particle buffer set";
    EXPECT_FALSE(simulation.Initialize(16U))
        << "Null RHI must not claim compute execution even with externally owned buffers";
    EXPECT_EQ(&simulation.GetBuffers(), &retained);
    EXPECT_EQ(device.GetLiveResourceCount(), resourceCount);
}


TEST_F(VfxGpuEmitterSimulationGlTest, ResourceStoreOwnsTheBuffersUsedForComputeAndDrawHandoff) {
    VFX::VfxWorld world;
    Asset::ParticleSystemAsset gpuCompatible =
        VFX::CreateParticleTemplate(VFX::ParticleTemplateKind::Sparks);
    // This test covers resource/dispatch ownership, not module-graph translation. Keep the
    // fixture inside the currently supported constant-kernel subset; richer programs must stay CPU-owned.
    gpuCompatible.emitters[0].emitterUpdate.clear();
    gpuCompatible.emitters[0].particleSpawn.clear();
    gpuCompatible.emitters[0].particleUpdate.clear();
    const VFX::VfxHandle handle = world.SpawnFromAsset("gpu-resource-store-dispatch", gpuCompatible);
    ASSERT_TRUE(handle.IsValid());

    VfxGpuEmitterResourceStore resources(*renderDevice, *computeSystem);
    std::string infoLog;
    ASSERT_TRUE(resources.MigrateEmitter(world, handle, 0U, 71U, &infoLog)) << infoLog;
    VfxGpuEmitterBuffers* const buffers = resources.TryGetBuffers(handle, 0U);
    VfxGpuEmitterSimulation* const emitterSimulation = resources.TryGetSimulation(handle, 0U);
    ASSERT_NE(buffers, nullptr);
    ASSERT_NE(emitterSimulation, nullptr);
    ASSERT_TRUE(emitterSimulation->IsReady());
    EXPECT_EQ(&emitterSimulation->GetBuffers(), buffers);
    EXPECT_TRUE(buffers->HasSeedState());
    const auto logicalCapacity = world.TryGetInstance(handle)->GetProgram(0U).maxParticles;
    EXPECT_EQ(buffers->GetCapacity(),std::bit_ceil(static_cast<std::size_t>(logicalCapacity)));
    EXPECT_TRUE(world.TryGetInstance(handle)->GetSimulationOwnership()
                    .TryGet(0U)->CanSimulateGpu());

    VfxGpuSimulationParams params = MakeGpuParams(0U);
    params.accelerationX = 0.0F;
    params.accelerationY = 0.0F;
    params.accelerationZ = 0.0F;
    params.dragCoefficient = 0.0F;
    params.maxParticles = logicalCapacity;
    std::unique_ptr<ICommandBuffer> commands = renderDevice->CreateCommandBuffer();
    ASSERT_NE(commands, nullptr);
    ASSERT_TRUE(emitterSimulation->Step(*commands, params));
    VfxDrawList drawList;
    VfxSpriteBatch appearance;
    appearance.blend = 1;
    appearance.texturePath = "textures/vfx/spark.aetex";
    ASSERT_TRUE(emitterSimulation->AppendDrawBatch(drawList, std::move(appearance)));
    ASSERT_EQ(drawList.gpuSpriteBatches.size(), 1U);
    EXPECT_EQ(drawList.gpuSpriteBatches[0].spriteInstanceBuffer,
              buffers->GetSpriteInstanceBuffer());
    EXPECT_EQ(drawList.gpuSpriteBatches[0].indirectDrawCommandBuffer,
              buffers->GetIndirectDrawCommandBuffer());
    EXPECT_EQ(drawList.gpuSpriteBatches[0].resourceLease, buffers->GetResourceLease());

    renderDevice->Submit(std::move(commands));
    EXPECT_EQ(emitterSimulation->GetDiagnostics().dispatchesRecorded, 1U);
    VfxGpuParticleCounters counters{};
    ASSERT_TRUE(renderDevice->ReadbackBuffer(emitterSimulation->GetCounterBuffer(),
        std::as_writable_bytes(std::span{&counters,1U})));
    EXPECT_EQ(counters.liveCount, world.TryGetInstance(handle)->GetEmitterState(0U).liveCount);
    EXPECT_EQ(resources.RetireInvalid(world), 0U);

    std::unique_ptr<ICommandBuffer> retainedCommands = renderDevice->CreateCommandBuffer();
    ASSERT_NE(retainedCommands, nullptr);
    ASSERT_TRUE(buffers->RetainIn(*retainedCommands));
    ASSERT_TRUE(world.Kill(handle));
    EXPECT_EQ(resources.RetireInvalid(world), 0U)
        << "the frame draw list and recorded command buffer still retain GPU resources";
    EXPECT_EQ(resources.GetEntryCount(), 1U);
    EXPECT_EQ(resources.TryGetSimulation(handle, 0U), nullptr)
        << "retired emitters must stop accepting new dispatch requests";

    drawList.Clear();
    EXPECT_EQ(resources.RetireInvalid(world), 0U)
        << "the command-buffer lease must still keep the simulation and pipelines alive";
    retainedCommands.reset();
    EXPECT_EQ(resources.RetireInvalid(world), 1U);
    EXPECT_EQ(resources.GetEntryCount(), 0U);
}

TEST_F(VfxGpuEmitterSimulationGlTest, SeedsDirectlyFromCpuEmitterSoaState) {
    VFX::VfxEmitterState cpuState;
    cpuState.liveCount = 1U;
    cpuState.posX = {2.0F};
    cpuState.posY = {3.0F};
    cpuState.posZ = {4.0F};
    cpuState.velX = {0.5F};
    cpuState.velY = {0.25F};
    cpuState.velZ = {-0.5F};
    cpuState.age = {0.1F};
    cpuState.lifetime = {2.0F};
    cpuState.colR = {0.2F};
    cpuState.colG = {0.4F};
    cpuState.colB = {0.6F};
    cpuState.colA = {0.8F};
    cpuState.sizeX = {1.25F};
    cpuState.sizeY = {0.75F};
    cpuState.rotation = {30.F}; // CPU state stores degrees, GPU state uses radians.
    cpuState.spin = {45.F};
    cpuState.id = {41U};
    cpuState.seed = {73U};

    std::string infoLog;
    ASSERT_TRUE(simulation->SeedFromCpuState(cpuState, &infoLog)) << infoLog;
    VfxGpuSimulationParams params = MakeGpuParams(0U);
    params.maxParticles = static_cast<std::uint32_t>(simulation->GetCapacity());
    const auto expected = SimulateCpuReference(
        std::vector<VfxGpuParticleState>{VfxGpuParticleState{
            2.0F, 3.0F, 4.0F, 0.1F,
            0.5F, 0.25F, -0.5F, 2.0F,
            0.2F, 0.4F, 0.6F, 0.8F,
            1.25F, 0.75F, std::numbers::pi_v<float>/6.F, std::numbers::pi_v<float>/4.F,
            41U, 73U, kVfxGpuParticleAlive, 0U}},
        params);
    RunStep(params);
    const auto counters = ReadCounters();
    ASSERT_EQ(counters.liveCount, 1U);
    ExpectGpuParticlesMatchCpuReference(ReadParticles(counters.liveCount), expected);
}

TEST_F(VfxGpuEmitterSimulationGlTest, StepUpdatesCompactsAndSpawnsWithoutPerStepParticleReadback) {
    auto initial = MakeGpuParticles(3U);
    initial[0].lifetimeSeconds = 0.004F;
    ASSERT_TRUE(simulation->Seed(initial));

    VfxGpuSimulationParams params = MakeGpuParams(2U);
    params.maxParticles = static_cast<std::uint32_t>(simulation->GetCapacity());
    const auto expectedParticles = SimulateCpuReference(initial, params);
    RunStep(params);

    const VfxGpuParticleCounters counters = ReadCounters();
    EXPECT_EQ(counters.liveCount, 4U);
    EXPECT_EQ(counters.nextParticleId, 6U);
    EXPECT_EQ(counters.spawnOverflowCount, 0U);

    const DrawIndexedIndirectCommand draw = ReadDrawCommand();
    EXPECT_EQ(draw.indexCount, 6U);
    EXPECT_EQ(draw.instanceCount, counters.liveCount);

    const auto rawParticles = ReadRawParticles(counters.liveCount);
    std::vector<VfxSpriteGpuInstance> spriteInstances(counters.liveCount);
    ASSERT_TRUE(renderDevice->ReadbackBuffer(
        simulation->GetSpriteInstanceBuffer(),
        std::span<std::byte>{reinterpret_cast<std::byte*>(spriteInstances.data()),
                             spriteInstances.size() * sizeof(VfxSpriteGpuInstance)}));
    ASSERT_EQ(rawParticles.size(), spriteInstances.size());
    for (std::size_t index = 0U; index < rawParticles.size(); ++index) {
        const VfxGpuParticleState& state = rawParticles[index];
        const VfxSpriteGpuInstance& sprite = spriteInstances[index];
        EXPECT_FLOAT_EQ(sprite.posX, state.positionX);
        EXPECT_FLOAT_EQ(sprite.posY, state.positionY);
        EXPECT_FLOAT_EQ(sprite.posZ, state.positionZ);
        EXPECT_FLOAT_EQ(sprite.rotationRad, state.rotationRadians);
        EXPECT_FLOAT_EQ(sprite.velX, state.velocityX);
        EXPECT_FLOAT_EQ(sprite.velY, state.velocityY);
        EXPECT_FLOAT_EQ(sprite.velZ, state.velocityZ);
        EXPECT_FLOAT_EQ(sprite.sizeX, state.sizeX);
        EXPECT_FLOAT_EQ(sprite.sizeY, state.sizeY);
        EXPECT_FLOAT_EQ(sprite.frame, 0.0F);
        float decodedR = 0.0F, decodedG = 0.0F, decodedB = 0.0F, decodedA = 0.0F;
        UnpackVfxRgba8Unorm(std::bit_cast<std::uint32_t>(sprite.packedColorBits),
                            sprite.colorHdrScale, decodedR, decodedG, decodedB, decodedA);
        EXPECT_NEAR(decodedR, state.colorR, 0.01F);
        EXPECT_NEAR(decodedG, state.colorG, 0.01F);
        EXPECT_NEAR(decodedB, state.colorB, 0.01F);
        EXPECT_NEAR(decodedA, state.colorA, 0.01F);
    }

    const auto particles = ReadParticles(counters.liveCount);
    ASSERT_EQ(particles.size(), 4U);
    ExpectGpuParticlesMatchCpuReference(particles, expectedParticles);
    EXPECT_EQ(particles[0].id, 2U);
    EXPECT_EQ(particles[1].id, 3U);
    EXPECT_EQ(particles[2].id, 4U);
    EXPECT_EQ(particles[3].id, 5U);

    const VfxGpuParticleState original = initial[1];
    const float dt = params.deltaSeconds;
    const float expectedVelocityY = original.velocityY +
        (params.accelerationY - original.velocityY*params.dragCoefficient)*dt;
    const float expectedPositionY = original.positionY + expectedVelocityY * dt;
    EXPECT_NEAR(particles[0].velocityY, expectedVelocityY, 2.0e-5F);
    EXPECT_NEAR(particles[0].positionY, expectedPositionY, 2.0e-5F);
    EXPECT_NEAR(particles[0].ageSeconds, original.ageSeconds + dt, 2.0e-5F);
    EXPECT_NEAR(particles[0].lifetimeSeconds, original.lifetimeSeconds - dt, 2.0e-5F);

    for (const VfxGpuParticleState& particle : particles) {
        EXPECT_TRUE(std::isfinite(particle.positionX));
        EXPECT_TRUE(std::isfinite(particle.positionY));
        EXPECT_TRUE(std::isfinite(particle.positionZ));
        EXPECT_TRUE(std::isfinite(particle.lifetimeSeconds));
        EXPECT_GT(particle.lifetimeSeconds, 0.0F);
    }
    VfxDrawList drawList;
    VfxSpriteBatch appearance;
    appearance.blend = 1;
    appearance.texturePath = "textures/vfx/spark.aetex";
    appearance.rows = 2;
    appearance.cols = 4;
    ASSERT_TRUE(simulation->AppendDrawBatch(drawList, std::move(appearance)));
    VfxSpriteBatch duplicateAppearance;
    duplicateAppearance.blend = 1;
    EXPECT_FALSE(simulation->AppendDrawBatch(drawList, std::move(duplicateAppearance)));
    ASSERT_EQ(drawList.gpuSpriteBatches.size(), 1U);
    EXPECT_TRUE(drawList.HasTranslucentBatches());
    EXPECT_EQ(drawList.gpuSpriteBatches[0].spriteInstanceBuffer,
              simulation->GetSpriteInstanceBuffer());
    EXPECT_EQ(drawList.gpuSpriteBatches[0].indirectDrawCommandBuffer,
              simulation->GetIndirectDrawCommandBuffer());
    EXPECT_TRUE(drawList.gpuSpriteBatches[0].appearance.instances.empty());
    drawList.Clear();
    EXPECT_TRUE(drawList.gpuSpriteBatches.empty());

    EXPECT_EQ(glGetError(), static_cast<GLenum>(GL_NO_ERROR));
}

TEST_F(VfxGpuEmitterSimulationGlTest, SpawnOverflowIsBoundedAndDrawCountMatchesAcceptedParticles) {
    const auto initial = MakeGpuParticles(3U);
    ASSERT_TRUE(simulation->Seed(initial));

    VfxGpuSimulationParams overflowParams = MakeGpuParams(4U);
    overflowParams.maxParticles = 4U;
    RunStep(overflowParams);

    const VfxGpuParticleCounters counters = ReadCounters();
    EXPECT_EQ(counters.liveCount, 4U);
    EXPECT_EQ(counters.spawnOverflowCount, 3U);

    const DrawIndexedIndirectCommand draw = ReadDrawCommand();
    EXPECT_EQ(draw.instanceCount, 4U);
    EXPECT_LE(draw.instanceCount, 4U);

    const auto particles = ReadParticles(counters.liveCount);
    ASSERT_EQ(particles.size(), 4U);
    // GPU output order is unspecified. Only accepted spawns consume IDs;
    // the accepted IDs must be unique and contiguous regardless of scheduling.
    const auto firstSpawnId = initial.back().id + 1U;
    auto nextSpawnId = firstSpawnId;
    std::uint32_t previousId = 0U;
    for (const VfxGpuParticleState& particle : particles) {
        EXPECT_NE(particle.flags & kVfxGpuParticleAlive, 0U);
        EXPECT_GT(particle.id,previousId);
        previousId = particle.id;
        if (particle.id >= firstSpawnId) {
            EXPECT_EQ(particle.id,nextSpawnId++);
            EXPECT_EQ(particle.seed,VFX::HashVfxSeed(overflowParams.randomSeed,particle.id));
        }
    }
    EXPECT_EQ(counters.nextParticleId,nextSpawnId);
}

TEST_F(VfxGpuEmitterSimulationGlTest, RejectsSpawnRangeThatWouldWrapParticleIds) {
    const std::vector<VfxGpuParticleState> initial{
        MakeGpuParticle(std::numeric_limits<std::uint32_t>::max() - 2U)};
    ASSERT_TRUE(simulation->Seed(initial));

    VfxGpuSimulationParams params = MakeGpuParams(2U);
    std::unique_ptr<ICommandBuffer> commands = renderDevice->CreateCommandBuffer();
    ASSERT_NE(commands, nullptr);
    EXPECT_FALSE(simulation->Step(*commands, params));
    EXPECT_EQ(simulation->GetDiagnostics().dispatchesRecorded, 0U);
    EXPECT_EQ(simulation->GetDiagnostics().rejectedOperations, 1U);
}

TEST_F(VfxGpuEmitterSimulationGlTest, MultipleFramesKeepTheSimulationStateOnTheGpu) {
    const auto initial = MakeGpuParticles(2U);
    ASSERT_TRUE(simulation->Seed(initial));

    VfxGpuSimulationParams firstStep = MakeGpuParams(1U);
    firstStep.maxParticles = static_cast<std::uint32_t>(simulation->GetCapacity());
    const VfxGpuSimulationParams secondStep = firstStep;
    const auto afterFirstStep = SimulateCpuReference(initial, firstStep);
    const auto afterSecondStep = SimulateCpuReference(afterFirstStep, secondStep);

    RunStep(firstStep);
    RunStep(secondStep);

    const VfxGpuParticleCounters counters = ReadCounters();
    EXPECT_EQ(counters.liveCount, 4U);
    EXPECT_EQ(counters.nextParticleId, 5U);
    EXPECT_EQ(ReadDrawCommand().instanceCount, 4U);
    EXPECT_EQ(simulation->GetDiagnostics().dispatchesRecorded, 2U);
    EXPECT_EQ(simulation->GetDiagnostics().seedUploads, 1U);
    EXPECT_EQ(simulation->GetDiagnostics().parameterUploads, 2U);

    // Compare by stable particle identity after the second ping-pong transition. The GPU's
    // atomic compaction order is intentionally unspecified and must not affect parity.
    ExpectGpuParticlesMatchCpuReference(ReadParticles(counters.liveCount), afterSecondStep);
}

} // namespace
} // namespace AE::Render::Tests
