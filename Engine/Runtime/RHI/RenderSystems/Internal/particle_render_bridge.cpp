// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "particle_render_bridge.h"

#include <memory>

#include "matrix4x4.h"
#include "quaternion.h"
#include "logging_macros.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>
#include <limits>
#include <string>
#include <unordered_set>

namespace AE::Render {

bool ValidateParticleRenderSnapshot(const ParticleRenderSnapshot& snapshot,
                                       const std::size_t maximumItems) noexcept {
    if (snapshot.items.size() > maximumItems || snapshot.sourceParticleCount < snapshot.items.size() ||
        (!snapshot.truncated && snapshot.sourceParticleCount != snapshot.items.size())) {
        return false;
    }
    for (const ParticleRenderItem& item : snapshot.items) {
        if (item.entity == Scene::kInvalidEntity || !std::isfinite(item.position.x) ||
            !std::isfinite(item.position.y) || !std::isfinite(item.position.z) ||
            !std::isfinite(item.remainingLifetimeSeconds) || item.remainingLifetimeSeconds < 0.0F ||
            !std::isfinite(item.sortDepth) || item.sequence == 0U) {
            return false;
        }
    }
    return true;
}

namespace {

[[nodiscard]] bool PackGpuParticleSeed(
    const VFX::VfxEmitterState& state,
    const VFX::VfxAttributeMask mask,
    std::vector<VfxGpuParticleState>& outParticles,
    std::string* const outError) {
    const auto reject = [outError](const char* const message) {
        if (outError != nullptr) {
            *outError = message;
        }
        return false;
    };
    if (outError != nullptr) {
        outError->clear();
    }
    if (state.liveCount > kVfxGpuMaximumParticleCapacity) {
        return reject("CPU VFX emitter exceeds the GPU particle capacity limit.");
    }

    const std::size_t count = state.liveCount;
    const auto hasCount = [count](const auto& lane) { return lane.size() >= count; };
    const bool hasVelocity = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Velocity);
    const bool hasColor = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Color);
    const bool hasSize = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Size);
    const bool hasRotation = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Rotation);
    const bool hasSpin = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Spin);
    if (!hasCount(state.posX) || !hasCount(state.posY) || !hasCount(state.posZ) ||
        !hasCount(state.age) || !hasCount(state.lifetime) ||
        !hasCount(state.id) || !hasCount(state.seed) ||
        (hasVelocity && (!hasCount(state.velX) || !hasCount(state.velY) || !hasCount(state.velZ))) ||
        (hasColor && (!hasCount(state.colR) || !hasCount(state.colG) ||
                      !hasCount(state.colB) || !hasCount(state.colA))) ||
        (hasSize && (!hasCount(state.sizeX) || !hasCount(state.sizeY))) ||
        (hasRotation && !hasCount(state.rotation)) || (hasSpin && !hasCount(state.spin))) {
        return reject("CPU VFX emitter has an incomplete SoA lane; GPU ownership was not transferred.");
    }

    std::vector<VfxGpuParticleState> candidate;
    candidate.reserve(count);
    std::unordered_set<std::uint32_t> uniqueIds;
    uniqueIds.reserve(count);
    for (std::size_t index = 0U; index < count; ++index) {
        VfxGpuParticleState particle;
        particle.positionX = state.posX[index];
        particle.positionY = state.posY[index];
        particle.positionZ = state.posZ[index];
        particle.ageSeconds = state.age[index];
        particle.lifetimeSeconds = state.lifetime[index];
        // Uncompiled CPU lanes are intentionally absent. The GPU record defaults match
        // the CPU spawn defaults: stationary, white, unit size and no rotation or spin.
        if (hasVelocity) {
            particle.velocityX = state.velX[index];
            particle.velocityY = state.velY[index];
            particle.velocityZ = state.velZ[index];
        }
        if (hasColor) {
            particle.colorR = state.colR[index];
            particle.colorG = state.colG[index];
            particle.colorB = state.colB[index];
            particle.colorA = state.colA[index];
        }
        if (hasSize) {
            particle.sizeX = state.sizeX[index];
            particle.sizeY = state.sizeY[index];
        }
        // The CPU VFX ABI stores rotation and spin in degrees (see VfxAttributeBit),
        // while the GPU particle ABI stores both values in radians.
        constexpr float kDegreesToRadians = 0.01745329251994329577F;
        if (hasRotation) {
            particle.rotationRadians = state.rotation[index] * kDegreesToRadians;
        }
        if (hasSpin) {
            particle.spinRadiansPerSecond = state.spin[index] * kDegreesToRadians;
        }
        particle.id = state.id[index];
        particle.seed = state.seed[index];
        particle.flags = kVfxGpuParticleAlive;

        const float values[] = {
            particle.positionX, particle.positionY, particle.positionZ, particle.ageSeconds,
            particle.velocityX, particle.velocityY, particle.velocityZ, particle.lifetimeSeconds,
            particle.colorR, particle.colorG, particle.colorB, particle.colorA,
            particle.sizeX, particle.sizeY, particle.rotationRadians, particle.spinRadiansPerSecond,
        };
        const bool finite = std::all_of(std::begin(values), std::end(values),
                                        [](const float value) { return std::isfinite(value); });
        if (!finite || particle.ageSeconds < 0.0F || particle.lifetimeSeconds <= 0.0F ||
            particle.sizeX < 0.0F || particle.sizeY < 0.0F ||
            particle.id == std::numeric_limits<std::uint32_t>::max() ||
            !uniqueIds.insert(particle.id).second) {
            return reject("CPU VFX emitter contains invalid particle attributes or duplicate IDs.");
        }
        candidate.push_back(particle);
    }

    outParticles = std::move(candidate);
    return true;
}

} // namespace

bool ParticleRenderBridge::BuildGpuParticleSeed(
    const VFX::VfxEmitterState& state,
    std::vector<VfxGpuParticleState>& outParticles,
    std::string* const outError) {
    constexpr auto allSeedAttributes = VFX::ToMask(VFX::VfxAttributeBit::Velocity) |
        VFX::ToMask(VFX::VfxAttributeBit::Color) | VFX::ToMask(VFX::VfxAttributeBit::Size) |
        VFX::ToMask(VFX::VfxAttributeBit::Rotation) | VFX::ToMask(VFX::VfxAttributeBit::Spin);
    return PackGpuParticleSeed(state, allSeedAttributes, outParticles, outError);
}

bool IsVfxGpuEmitterProgramCompatible(
    const VFX::ParticleProgram& program, std::string* const outError) {
    const auto reject = [outError](const char* const message) {
        if (outError != nullptr) {
            *outError = message;
        }
        return false;
    };
    if (outError != nullptr) {
        outError->clear();
    }

    // GPU spawn currently uses the ABI's default point-spawn record. Do not accept shape,
    // velocity, lifetime, color, size, or other particle-spawn modules until their exact CPU
    // sampling/RNG order is represented by the GPU kernel.
    if (!program.enabled || program.space != Asset::ParticleSimSpace::World ||
        !program.particleSpawnOps.empty()) {
        return reject("GPU VFX currently accepts only enabled world-space emitters with default point-spawn attributes; particle-spawn modules must remain on CPU.");
    }
    for (const VFX::VfxEmitterUpdateOp& op : program.emitterUpdateOps) {
        if (op.type != Asset::ParticleModuleType::SpawnRate &&
            op.type != Asset::ParticleModuleType::SpawnBurst) {
            return reject("GPU VFX currently supports Spawn Rate and Spawn Burst only; Per Distance and other emitter-update modules must remain on CPU.");
        }
    }

    // Only constant Gravity and Drag are represented by VfxGpuSimulationParams today.
    for (const VFX::VfxParticleUpdateOp& op : program.particleUpdateOps) {
        if (op.type == Asset::ParticleModuleType::Gravity) {
            if (op.vecA.kind != Asset::ParticleValueKind::Constant ||
                op.vecA.parameterIndex != VFX::kInvalidVfxParameterIndex || op.vecA.wireNode != 0U ||
                !Math::IsFinite(op.vecA.constant)) {
                return reject("GPU VFX Gravity currently requires a literal constant vector; keep parameterized, wired, or random gravity on CPU.");
            }
            continue;
        }
        if (op.type == Asset::ParticleModuleType::Drag) {
            if (op.floatA.kind != Asset::ParticleValueKind::Constant ||
                op.floatA.parameterIndex != VFX::kInvalidVfxParameterIndex || op.floatA.wireNode != 0U ||
                !std::isfinite(op.floatA.constant) || op.floatA.constant < 0.0F) {
                return reject("GPU VFX Drag currently requires a finite non-negative literal constant; keep parameterized or varying drag on CPU.");
            }
            continue;
        }
        return reject("GPU VFX does not yet implement every particle-update module in this program; keep the emitter on CPU.");
    }

    constexpr VFX::VfxAttributeMask unsupportedAttributes =
        VFX::ToMask(VFX::VfxAttributeBit::Frame) |
        VFX::ToMask(VFX::VfxAttributeBit::Mass) |
        VFX::ToMask(VFX::VfxAttributeBit::PrevPosition) |
        VFX::ToMask(VFX::VfxAttributeBit::SpawnColor) |
        VFX::ToMask(VFX::VfxAttributeBit::SpawnSize) |
        VFX::ToMask(VFX::VfxAttributeBit::SpawnOrigin);
    if ((program.attributeMask & unsupportedAttributes) != 0U) {
        return reject("GPU VFX particle attributes include data not represented by the current GPU particle ABI; keep the emitter on CPU.");
    }

    if (program.renderers.size() != 1U ||
        program.renderers.front().type != Asset::ParticleModuleType::SpriteRenderer) {
        return reject("GPU VFX currently supports exactly one Sprite Renderer; ribbon, mesh, light, and multi-renderer programs must remain on CPU.");
    }
    return true;
}

namespace {

[[nodiscard]] bool AddGpuSpawnCount(const std::uint64_t value, std::uint64_t& total) noexcept {
    if (value > std::numeric_limits<std::uint64_t>::max() - total) return false;
    total += value;
    return true;
}

[[nodiscard]] bool EvaluateGpuBurstCrossings(
    const VFX::VfxEmitterUpdateOp& op,
    const VFX::ParticleProgram& program,
    const std::vector<VFX::VfxParameterValue>& parameters,
    const float sliceStart, const float sliceEnd, const float sliceNormAge,
    const float effectiveSpawnScale, std::uint64_t& outCount) noexcept {
    outCount = 0ULL;
    if (op.count <= 0 || effectiveSpawnScale <= 0.0F || sliceEnd <= sliceStart) return true;

    const double scaled = effectiveSpawnScale == 1.0F
        ? static_cast<double>(op.count)
        : std::floor(static_cast<double>(op.count) * static_cast<double>(effectiveSpawnScale));
    if (!std::isfinite(scaled) || scaled < 0.0 ||
        scaled > static_cast<double>(std::numeric_limits<std::uint32_t>::max())) return false;
    const std::uint32_t scaledCount = static_cast<std::uint32_t>(scaled);
    if (scaledCount == 0U) return true;

    const float time = std::max(0.0F, VFX::EvaluateCompiledFloatInput(
        op.time, sliceNormAge, nullptr, program.curveTables, parameters));
    const float interval = std::max(0.0F, VFX::EvaluateCompiledFloatInput(
        op.interval, sliceNormAge, nullptr, program.curveTables, parameters));
    if (!std::isfinite(time) || !std::isfinite(interval)) return false;

    if (interval <= 1.0e-6F) {
        if (time >= sliceStart && time < sliceEnd) {
            const std::uint32_t repeats = op.cycles <= 1 ? 1U : static_cast<std::uint32_t>(op.cycles);
            outCount = static_cast<std::uint64_t>(scaledCount) * repeats;
        }
        return true;
    }

    const std::int64_t maxK = op.cycles > 0
        ? static_cast<std::int64_t>(op.cycles - 1) : 100000LL;
    const double dStart = std::floor(
        (static_cast<double>(sliceStart) - static_cast<double>(time)) /
        static_cast<double>(interval)) - 1.0;
    const double dEnd = std::ceil(
        (static_cast<double>(sliceEnd) - static_cast<double>(time)) /
        static_cast<double>(interval)) + 1.0;
    if (!std::isfinite(dStart) || !std::isfinite(dEnd) ||
        dStart > static_cast<double>(maxK) || dEnd < 0.0) return true;

    const std::int64_t kStart = dStart <= 0.0 ? 0LL : static_cast<std::int64_t>(dStart);
    const std::int64_t kEnd = dEnd >= static_cast<double>(maxK)
        ? maxK : static_cast<std::int64_t>(dEnd);
    std::uint64_t firings = 0ULL;
    for (std::int64_t k = kStart; k <= kEnd; ++k) {
        const float burstTime = time + static_cast<float>(k) * interval;
        if (burstTime >= sliceStart && burstTime < sliceEnd) ++firings;
    }
    outCount = firings * static_cast<std::uint64_t>(scaledCount);
    return true;
}

} // namespace

bool BuildVfxGpuSpawnSchedule(
    const VFX::ParticleProgram& program,
    const VFX::VfxEmitterState& cpuState,
    const float deltaSeconds,
    const float emitterDurationSeconds,
    const bool looping,
    const bool stopped,
    const float effectiveSpawnScale,
    const std::vector<VFX::VfxParameterValue>& parameters,
    VfxGpuEmitterScheduleState& inOutState,
    std::uint32_t& outSpawnCount,
    std::string* const outError) {
    const auto reject = [outError](const char* const message) {
        if (outError != nullptr) *outError = message;
        return false;
    };
    if (outError != nullptr) outError->clear();
    if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0F || deltaSeconds > 0.1F ||
        !std::isfinite(emitterDurationSeconds) ||
        !std::isfinite(cpuState.emitterAge) || cpuState.emitterAge < 0.0F) {
        return reject("GPU VFX scheduler requires finite frame delta, emitter duration, and CPU emitter age.");
    }
    if (program.maxParticles == 0U || program.maxParticles > kVfxGpuMaximumParticleCapacity) {
        return reject("GPU VFX scheduler emitter capacity is outside the supported particle limit.");
    }
    std::string compatibilityError;
    if (!IsVfxGpuEmitterProgramCompatible(program, &compatibilityError)) {
        if (outError != nullptr) *outError = std::move(compatibilityError);
        return false;
    }
    if (inOutState.initialized &&
        inOutState.spawnCarry.size() != program.emitterUpdateOps.size()) {
        return reject("GPU VFX scheduler state does not match the compiled emitter-update operation count.");
    }
    if (!inOutState.initialized &&
        cpuState.spawnCarry.size() != program.emitterUpdateOps.size()) {
        return reject("CPU emitter fractional spawn-carry state does not match the compiled emitter-update operation count.");
    }

    const float safeDuration = std::max(1.0e-4F, emitterDurationSeconds);
    const float spawnScale = std::isfinite(effectiveSpawnScale)
        ? std::max(0.0F, effectiveSpawnScale) : 0.0F;
    float candidateAge = inOutState.initialized
        ? inOutState.emitterAgeSeconds : cpuState.emitterAge;
    if (!std::isfinite(candidateAge) || candidateAge < 0.0F) {
        return reject("GPU VFX scheduler contains an invalid emitter clock.");
    }

    inOutState.pendingSpawnCarry.assign(
        inOutState.initialized ? inOutState.spawnCarry.begin() : cpuState.spawnCarry.begin(),
        inOutState.initialized ? inOutState.spawnCarry.end() : cpuState.spawnCarry.end());
    for (const double carry : inOutState.pendingSpawnCarry) {
        if (!std::isfinite(carry) || carry < 0.0 || carry >= 1.0) {
            return reject("GPU VFX scheduler contains an invalid fractional spawn carry.");
        }
    }

    inOutState.activeAgeSlices.clear();
    if (!stopped) {
        if (looping) {
            float remaining = deltaSeconds;
            float cursor = candidateAge >= safeDuration
                ? std::fmod(candidateAge, safeDuration) : candidateAge;
            while (remaining > 1.0e-7F) {
                const float advance = std::min(remaining, safeDuration - cursor);
                if (advance > 0.0F) {
                    inOutState.activeAgeSlices.push_back(
                        VfxGpuEmitterScheduleState::AgeSlice{cursor, cursor + advance});
                }
                remaining -= advance;
                cursor += advance;
                if (cursor >= safeDuration - 1.0e-7F) cursor = 0.0F;
            }
            candidateAge = cursor;
        } else {
            const float nextAge = candidateAge + deltaSeconds;
            if (!std::isfinite(nextAge)) return reject("GPU VFX scheduler emitter clock overflowed.");
            if (candidateAge < safeDuration) {
                const float clampedEnd = std::min(nextAge, safeDuration);
                if (clampedEnd > candidateAge) {
                    inOutState.activeAgeSlices.push_back(
                        VfxGpuEmitterScheduleState::AgeSlice{candidateAge, clampedEnd});
                }
            }
            candidateAge = nextAge;
        }
    } else {
        candidateAge += deltaSeconds;
        if (!std::isfinite(candidateAge)) return reject("Stopped GPU VFX emitter clock overflowed.");
    }

    std::uint64_t regularSpawnCount = 0ULL;
    if (!stopped && !inOutState.activeAgeSlices.empty()) {
        for (std::size_t opIndex = 0U; opIndex < program.emitterUpdateOps.size(); ++opIndex) {
            const VFX::VfxEmitterUpdateOp& op = program.emitterUpdateOps[opIndex];
            switch (op.type) {
                case Asset::ParticleModuleType::SpawnRate:
                    for (const auto& slice : inOutState.activeAgeSlices) {
                        const float midNormAge = std::clamp(
                            (0.5F * (slice.start + slice.end)) / safeDuration, 0.0F, 1.0F);
                        const float rate = std::max(0.0F, VFX::EvaluateCompiledFloatInput(
                            op.rate, midNormAge, nullptr, program.curveTables, parameters));
                        if (!std::isfinite(rate)) return reject("GPU Spawn Rate evaluated to a non-finite value.");
                        const double accumulated = inOutState.pendingSpawnCarry[opIndex] +
                            static_cast<double>(rate) * static_cast<double>(slice.end - slice.start) *
                            static_cast<double>(spawnScale);
                        if (!std::isfinite(accumulated) ||
                            accumulated > static_cast<double>(std::numeric_limits<std::uint32_t>::max())) {
                            return reject("GPU Spawn Rate accumulated beyond the supported per-frame spawn counter.");
                        }
                        const std::uint32_t whole = static_cast<std::uint32_t>(std::floor(accumulated));
                        inOutState.pendingSpawnCarry[opIndex] = accumulated - static_cast<double>(whole);
                        if (!AddGpuSpawnCount(whole, regularSpawnCount)) {
                            return reject("GPU Spawn Rate count overflowed the 64-bit scheduler accumulator.");
                        }
                    }
                    break;
                case Asset::ParticleModuleType::SpawnBurst:
                    for (const auto& slice : inOutState.activeAgeSlices) {
                        const float startNormAge = std::clamp(slice.start / safeDuration, 0.0F, 1.0F);
                        std::uint64_t burstCount = 0ULL;
                        if (!EvaluateGpuBurstCrossings(
                                op, program, parameters, slice.start, slice.end,
                                startNormAge, spawnScale, burstCount) ||
                            !AddGpuSpawnCount(burstCount, regularSpawnCount)) {
                            return reject("GPU Spawn Burst produced an invalid or overflowing spawn count.");
                        }
                    }
                    break;
                default:
                    return reject("GPU VFX scheduler encountered an unsupported emitter-update operation.");
            }
        }
    }

    const std::uint32_t candidateSpawnCount = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(regularSpawnCount, program.maxParticles));
    inOutState.spawnCarry.swap(inOutState.pendingSpawnCarry);
    inOutState.emitterAgeSeconds = candidateAge;
    inOutState.initialized = true;
    outSpawnCount = candidateSpawnCount;
    if (outError != nullptr) outError->clear();
    return true;
}

bool BuildVfxGpuSimulationParams(
    const VFX::ParticleProgram& program,
    const float deltaSeconds,
    VfxGpuSimulationParams& outParams,
    std::string* const outError,
    const std::uint32_t instanceSeed,
    const std::uint32_t spawnCount) {
    const auto reject = [outError](const char* const message) {
        if (outError != nullptr) {
            *outError = message;
        }
        return false;
    };
    if (!std::isfinite(deltaSeconds) || deltaSeconds < 0.0F) {
        return reject("GPU VFX frame delta must be finite and non-negative.");
    }
    if (program.maxParticles == 0U ||
        program.maxParticles > kVfxGpuMaximumParticleCapacity) {
        return reject("GPU VFX emitter capacity is outside the supported particle buffer limit.");
    }
    std::string compatibilityError;
    if (!IsVfxGpuEmitterProgramCompatible(program, &compatibilityError)) {
        if (outError != nullptr) {
            *outError = std::move(compatibilityError);
        }
        return false;
    }

    VfxGpuSimulationParams candidate{};
    candidate.deltaSeconds = deltaSeconds;
    candidate.maxParticles = program.maxParticles;
    candidate.randomSeed = program.seed != 0U ? program.seed : (instanceSeed != 0U ? instanceSeed : 1U);
    for (const VFX::VfxParticleUpdateOp& op : program.particleUpdateOps) {
        if (op.type == Asset::ParticleModuleType::Gravity) {
            candidate.accelerationX += op.vecA.constant.x;
            candidate.accelerationY += op.vecA.constant.y;
            candidate.accelerationZ += op.vecA.constant.z;
        } else if (op.type == Asset::ParticleModuleType::Drag) {
            candidate.dragCoefficient += op.floatA.constant;
        }
    }
    if (!std::isfinite(candidate.accelerationX) ||
        !std::isfinite(candidate.accelerationY) ||
        !std::isfinite(candidate.accelerationZ) ||
        !std::isfinite(candidate.dragCoefficient) ||
        candidate.dragCoefficient < 0.0F) {
        return reject("Combined GPU VFX Gravity/Drag values overflow the finite simulation parameter range.");
    }

    if (spawnCount > program.maxParticles) {
        return reject("GPU VFX scheduled spawn count exceeds the emitter's configured capacity.");
    }
    candidate.spawnCount = spawnCount;
    outParams = candidate;
    if (outError != nullptr) {
        outError->clear();
    }
    return true;
}

bool ParticleRenderBridge::MigrateEmitterToGpu(
    VFX::VfxInstance& instance,
    const std::size_t emitterIndex,
    const std::uint64_t transferSerial,
    VfxGpuEmitterBuffers& gpuBuffers,
    std::string* const outError) {
    const auto reject = [outError](const char* const message) {
        if (outError != nullptr) {
            *outError = message;
        }
        return false;
    };
    if (outError != nullptr) {
        outError->clear();
    }
    if (transferSerial == 0U || !instance.IsInitialized() ||
        emitterIndex >= instance.GetEmitterCount()) {
        return reject("GPU migration requires an initialized instance, valid emitter, and non-zero transfer serial.");
    }
    std::string compatibilityError;
    if (!IsVfxGpuEmitterProgramCompatible(instance.GetProgram(emitterIndex), &compatibilityError)) {
        if (outError != nullptr) {
            *outError = std::move(compatibilityError);
        }
        return false;
    }
    const VFX::ParticleProgram& program = instance.GetProgram(emitterIndex);
    if (gpuBuffers.HasSeedState()) {
        return reject("GPU migration requires an unseeded resource set; refusing to overwrite GPU-owned particle state.");
    }
    if (program.maxParticles == 0U || program.maxParticles > kVfxGpuMaximumParticleCapacity ||
        !gpuBuffers.EnsureCapacity(static_cast<std::size_t>(program.maxParticles))) {
        return reject("GPU migration could not reserve the emitter's full particle capacity; CPU ownership was retained.");
    }
    if (!instance.BeginEmitterSimulationTransfer(
            emitterIndex, VFX::VfxSimulationOwner::Gpu, transferSerial)) {
        return reject("GPU migration could not acquire the emitter ownership transfer.");
    }

    const VFX::VfxEmitterState& cpuState = instance.GetEmitterState(emitterIndex);
    std::vector<VfxGpuParticleState> seed;
    if (!PackGpuParticleSeed(cpuState, program.attributeMask, seed, outError)) {
        (void)instance.AbortEmitterSimulationTransfer(emitterIndex, transferSerial);
        return false;
    }
    if (!gpuBuffers.UploadInitialState(seed, cpuState.nextId)) {
        (void)instance.AbortEmitterSimulationTransfer(emitterIndex, transferSerial);
        return reject("GPU particle buffer allocation or initial-state upload failed; CPU ownership was retained.");
    }
    if (!instance.CompleteEmitterSimulationTransfer(emitterIndex, transferSerial, true)) {
        (void)instance.AbortEmitterSimulationTransfer(emitterIndex, transferSerial);
        return reject("GPU upload completed, but ownership commit failed; the emitter was not switched to GPU simulation.");
    }
    return true;
}


VfxGpuEmitterResourceStore::~VfxGpuEmitterResourceStore() = default;

VfxGpuEmitterResourceStore::Entry* VfxGpuEmitterResourceStore::FindEntry(
    const VFX::VfxHandle handle, const std::size_t emitterIndex) noexcept {
    const auto it = std::find_if(m_entries.begin(), m_entries.end(),
        [handle, emitterIndex](const Entry& entry) {
            return entry.handle == handle && entry.emitterIndex == emitterIndex;
        });
    return it != m_entries.end() ? &*it : nullptr;
}

const VfxGpuEmitterResourceStore::Entry* VfxGpuEmitterResourceStore::FindEntry(
    const VFX::VfxHandle handle, const std::size_t emitterIndex) const noexcept {
    const auto it = std::find_if(m_entries.begin(), m_entries.end(),
        [handle, emitterIndex](const Entry& entry) {
            return entry.handle == handle && entry.emitterIndex == emitterIndex;
        });
    return it != m_entries.end() ? &*it : nullptr;
}

bool VfxGpuEmitterResourceStore::MigrateEmitter(
    VFX::VfxWorld& world,
    const VFX::VfxHandle handle,
    const std::size_t emitterIndex,
    const std::uint64_t transferSerial,
    std::string* const outError) {
    if (outError != nullptr) {
        outError->clear();
    }
    if (!m_device.IsUsable()) {
        if (outError != nullptr) {
            *outError = "GPU VFX migration was rejected because the render device is unavailable; the emitter remains CPU-owned.";
        }
        return false;
    }
    VFX::VfxInstance* const instance = world.TryGetInstance(handle);
    if (!handle.IsValid() || instance == nullptr || emitterIndex >= instance->GetEmitterCount() ||
        transferSerial == 0U || FindEntry(handle, emitterIndex) != nullptr) {
        if (outError != nullptr) {
            *outError = "GPU resource ownership requires a live instance, valid emitter, non-zero serial, and no existing resource entry.";
        }
        return false;
    }

    std::string compatibilityError;
    if (!IsVfxGpuEmitterProgramCompatible(instance->GetProgram(emitterIndex), &compatibilityError)) {
        if (outError != nullptr) {
            *outError = std::move(compatibilityError);
        }
        return false;
    }

    Entry provisional;
    provisional.handle = handle;
    provisional.emitterIndex = emitterIndex;
    provisional.buffers = std::make_unique<VfxGpuEmitterBuffers>(m_device);
    provisional.simulation = std::make_unique<VfxGpuEmitterSimulation>(
        m_device, m_computeSystem, *provisional.buffers);
    const std::size_t requestedCapacity =
        static_cast<std::size_t>(instance->GetProgram(emitterIndex).maxParticles);
    if (requestedCapacity == 0U || requestedCapacity > kVfxGpuMaximumParticleCapacity) {
        if (outError != nullptr) {
            *outError = "Emitter particle capacity is outside the supported GPU buffer limit.";
        }
        return false;
    }
    const std::size_t initialCapacity = requestedCapacity;
    if (!provisional.simulation->Initialize(initialCapacity, outError)) {
        return false;
    }

    // GPU compute programs and persistent buffers must both be ready before CPU ownership
    // is paused and the seed upload is attempted.
    m_entries.push_back(std::move(provisional));
    Entry& retained = m_entries.back();
    if (!ParticleRenderBridge::MigrateEmitterToGpu(
            *instance, emitterIndex, transferSerial, *retained.buffers, outError)) {
        m_entries.pop_back();
        return false;
    }
    return true;
}

VfxGpuEmitterBuffers* VfxGpuEmitterResourceStore::TryGetBuffers(
    const VFX::VfxHandle handle, const std::size_t emitterIndex) noexcept {
    Entry* const entry = FindEntry(handle, emitterIndex);
    return entry != nullptr && !entry->retireRequested ? entry->buffers.get() : nullptr;
}

const VfxGpuEmitterBuffers* VfxGpuEmitterResourceStore::TryGetBuffers(
    const VFX::VfxHandle handle, const std::size_t emitterIndex) const noexcept {
    const Entry* const entry = FindEntry(handle, emitterIndex);
    return entry != nullptr && !entry->retireRequested ? entry->buffers.get() : nullptr;
}

VfxGpuEmitterSimulation* VfxGpuEmitterResourceStore::TryGetSimulation(
    const VFX::VfxHandle handle, const std::size_t emitterIndex) noexcept {
    Entry* const entry = FindEntry(handle, emitterIndex);
    return entry != nullptr && !entry->retireRequested ? entry->simulation.get() : nullptr;
}

const VfxGpuEmitterSimulation* VfxGpuEmitterResourceStore::TryGetSimulation(
    const VFX::VfxHandle handle, const std::size_t emitterIndex) const noexcept {
    const Entry* const entry = FindEntry(handle, emitterIndex);
    return entry != nullptr && !entry->retireRequested ? entry->simulation.get() : nullptr;
}

std::size_t VfxGpuEmitterResourceStore::RetireInstance(const VFX::VfxHandle handle) noexcept {
    for (Entry& entry : m_entries) {
        if (entry.handle == handle) {
            entry.retireRequested = true;
        }
    }
    const std::size_t previousSize = m_entries.size();
    std::erase_if(m_entries, [](const Entry& entry) {
        if (!entry.retireRequested) {
            return false;
        }
        // One lease is owned by VfxGpuEmitterBuffers and one temporary copy is made here.
        // Additional references belong to in-flight command buffers or frame draw lists.
        const std::shared_ptr<void> lease = entry.buffers->GetResourceLease();
        return !lease || lease.use_count() <= 2;
    });
    return previousSize - m_entries.size();
}

std::size_t VfxGpuEmitterResourceStore::SynchronizeCompletedEmitters(
    VFX::VfxWorld& world, const std::uint64_t frameNumber) noexcept {
    // A lost/unusable device cannot provide trustworthy counters. Never attempt a cold
    // readback against invalid backend state; RetireInvalid applies the explicit loss policy.
    if (!m_device.IsUsable()) {
        return 0U;
    }
    constexpr std::uint64_t kCompletionReadbackIntervalFrames = 8U;
    std::size_t synchronized = 0U;
    for (Entry& entry : m_entries) {
        if (entry.retireRequested || entry.simulation == nullptr || entry.buffers == nullptr) {
            continue;
        }
        VFX::VfxInstance* const instance = world.TryGetInstance(entry.handle);
        if (instance == nullptr || entry.emitterIndex >= instance->GetEmitterCount() ||
            !entry.simulation->NeedsCompletionReadback(*instance, entry.emitterIndex)) {
            continue;
        }
        if (entry.hasCompletionReadbackFrame && frameNumber >= entry.lastCompletionReadbackFrame &&
            frameNumber - entry.lastCompletionReadbackFrame < kCompletionReadbackIntervalFrames) {
            continue;
        }

        VfxGpuParticleCounters counters{};
        const BufferHandle counterBuffer = entry.simulation->GetCounterBuffer();
        if (counterBuffer == kInvalidBufferHandle ||
            !m_device.ReadbackBuffer(counterBuffer,
                std::span<std::byte>{reinterpret_cast<std::byte*>(&counters), sizeof(counters)}) ||
            counters.liveCount > entry.simulation->GetCapacity()) {
            continue;
        }
        if (instance->UpdateGpuEmitterLiveCount(
                entry.emitterIndex, counters.liveCount, true)) {
            entry.lastCompletionReadbackFrame = frameNumber;
            entry.hasCompletionReadbackFrame = true;
            ++synchronized;
        }
    }
    return synchronized;
}

std::size_t VfxGpuEmitterResourceStore::RetireInvalid(VFX::VfxWorld& world) noexcept {
    const bool deviceAvailable = m_device.IsUsable();
    for (Entry& entry : m_entries) {
        VFX::VfxInstance* const instance = world.TryGetInstance(entry.handle);
        if (instance == nullptr || entry.emitterIndex >= instance->GetEmitterCount()) {
            entry.retireRequested = true;
            continue;
        }
        const VFX::VfxEmitterOwnership* const ownership =
            instance->GetSimulationOwnership().TryGet(entry.emitterIndex);
        if (!deviceAvailable) {
            // The current GPU ABI has no complete GPU->CPU snapshot path. Continuing to expose
            // stale CPU arrays would be incorrect, while retaining GPU ownership would keep the
            // instance alive forever. Fail closed: retire this emitter's particles and resources.
            if (ownership != nullptr && ownership->CanSimulateGpu()) {
                static_cast<void>(instance->UpdateGpuEmitterLiveCount(entry.emitterIndex, 0U, true));
                AE_WARNING("VFX GPU emitter {} on instance {} was retired after render-device loss; live GPU particles could not be recovered.",
                           entry.emitterIndex, entry.handle.index);
            }
            entry.retireRequested = true;
            continue;
        }
        if (ownership == nullptr) {
            entry.retireRequested = true;
            continue;
        }
        // A pending transfer may still need the current resource set for rollback or
        // synchronization. Keep it until the transition reaches a stable state.
        if (ownership->phase == VFX::VfxOwnershipPhase::TransferPending) {
            continue;
        }
        if (!ownership->CanSimulateGpu()) {
            entry.retireRequested = true;
        }
    }

    const std::size_t previousSize = m_entries.size();
    std::erase_if(m_entries, [](const Entry& entry) {
        if (!entry.retireRequested) {
            return false;
        }
        const std::shared_ptr<void> lease = entry.buffers->GetResourceLease();
        return !lease || lease.use_count() <= 2;
    });
    return previousSize - m_entries.size();
}

bool ParticleRenderBridge::BuildGpuSpriteAppearance(
    const VFX::VfxInstance& instance,
    const std::size_t emitterIndex,
    const std::uint64_t attachEntityKey,
    VfxSpriteBatch& outAppearance) {
    if (!instance.IsInitialized() || emitterIndex >= instance.GetEmitterCount()) {
        return false;
    }
    const VFX::ParticleProgram& program = instance.GetProgram(emitterIndex);
    const auto renderer = std::find_if(program.renderers.begin(), program.renderers.end(),
        [](const VFX::VfxRendererDesc& desc) {
            return desc.type == Asset::ParticleModuleType::SpriteRenderer;
        });
    if (renderer == program.renderers.end()) {
        return false;
    }

    const VFX::VfxRendererDesc& desc = *renderer;
    const auto& parameters = instance.GetParameters();
    constexpr float sampleAge = 0.0F;
    VfxSpriteBatch candidate;
    candidate.facing = std::clamp(desc.facing, 0, 3);
    candidate.blend = std::clamp(desc.blend, 0, 2);
    candidate.rows = std::max(desc.rows, 1);
    candidate.cols = std::max(desc.cols, 1);
    candidate.frameBlend = desc.frameBlend != 0 ? 1 : 0;
    candidate.stretchScale = std::max(0.0F, VFX::EvaluateCompiledFloatInput(
        desc.stretchScale, sampleAge, nullptr, program.curveTables, parameters));
    candidate.alphaCutoff = std::clamp(VFX::EvaluateCompiledFloatInput(
        desc.alphaCutoff, sampleAge, nullptr, program.curveTables, parameters), 0.0F, 1.0F);
    candidate.softDistance = std::max(0.0F, VFX::EvaluateCompiledFloatInput(
        desc.softDistance, sampleAge, nullptr, program.curveTables, parameters));
    candidate.cameraFadeNear = std::max(0.0F, VFX::EvaluateCompiledFloatInput(
        desc.cameraFadeNear, sampleAge, nullptr, program.curveTables, parameters));
    candidate.cameraFadeFar = std::max(0.0F, VFX::EvaluateCompiledFloatInput(
        desc.cameraFadeFar, sampleAge, nullptr, program.curveTables, parameters));
    candidate.emissive = std::max(0.0F, VFX::EvaluateCompiledFloatInput(
        desc.emissive, sampleAge, nullptr, program.curveTables, parameters));
    Math::Vector3 axis = VFX::EvaluateCompiledVectorInput(desc.axis, nullptr, parameters);
    if (!Math::IsFinite(axis) || Math::LengthSquared(axis) < 1.0e-8F) {
        axis = Math::Vector3{0.0F, 1.0F, 0.0F};
    } else {
        axis = Math::Normalize(axis);
    }
    candidate.axis = axis;
    candidate.texturePath = desc.texturePath;
    candidate.materialPath = desc.materialPath;
    candidate.attachEntityKey = attachEntityKey;
    outAppearance = std::move(candidate);
    return true;
}

ParticleRenderSnapshot ParticleRenderBridge::Extract(
    const Scene::ParticleRuntime& runtime, const std::size_t maximumItems) {
    ParticleRenderSnapshot snapshot;
    if (maximumItems == 0U) {
        snapshot.truncated = runtime.GetInstanceCount() != 0U;
        return snapshot;
    }

    const Scene::ParticleRuntimeSnapshot runtimeSnapshot = runtime.GetSnapshot();
    for (const Scene::ParticleRuntimeInstanceSnapshot& instance : runtimeSnapshot.instances) {
        if (!instance.enabled) {
            continue;
        }
        const std::optional<Scene::ParticleStateSnapshot> particleSnapshot =
            runtime.GetParticleSnapshot(instance.entity);
        if (!particleSnapshot.has_value()) {
            continue;
        }
        snapshot.sourceParticleCount += particleSnapshot->particles.size();
        for (const Scene::ParticleState& particle : particleSnapshot->particles) {
            if (snapshot.items.size() >= maximumItems) {
                snapshot.truncated = true;
                continue;
            }
            snapshot.items.push_back({instance.entity, particle.position, particle.remainingLifetimeSeconds,
                                      particle.position.z, particle.sequence});
        }
    }
    if (snapshot.sourceParticleCount > snapshot.items.size()) {
        snapshot.truncated = true;
    }
    return snapshot;
}

void ParticleRenderBridge::ExtractVfx(
    const VFX::VfxWorld& world,
    VfxDrawList& outDrawList,
    const Math::Vector3& cameraPosition,
    const Math::Vector3& cameraForward,
    const std::size_t maxInstances) {
    outDrawList.Clear();

    std::vector<VFX::VfxActiveInstanceRef> activeRefs;
    world.CollectActiveInstances(activeRefs);
    if (activeRefs.empty()) {
        return;
    }

    Math::Vector3 safeForward{0.0F, 0.0F, -1.0F};
    const bool hasValidForward = Math::IsFinite(cameraForward) &&
                                 Math::LengthSquared(cameraForward) > 1.0e-8F;
    if (hasValidForward) {
        safeForward = Math::Normalize(cameraForward);
    }
    const Math::Vector3 safeCameraPos =
        Math::IsFinite(cameraPosition) ? cameraPosition : Math::Vector3{};
    constexpr float kDegToRad = 3.14159265358979323846F / 180.0F;

    for (const VFX::VfxActiveInstanceRef& activeRef : activeRefs) {
        if (activeRef.instance == nullptr || !activeRef.instance->IsInitialized()) {
            continue;
        }
        const VFX::VfxInstance& inst = *activeRef.instance;
        const VFX::VfxOwner owner = activeRef.owner != nullptr ? *activeRef.owner : VFX::VfxOwner{};
        Math::Quaternion ownerRotation{};
        if (!Math::TryNormalize(owner.rotation, ownerRotation)) {
            ownerRotation = Math::Quaternion{};
        }
        const Math::Vector3 ownerPosition =
            Math::IsFinite(owner.position) ? owner.position : Math::Vector3{};

        const std::vector<VFX::VfxParameterValue>& parameters = inst.GetParameters();
        const float duration = std::max(inst.GetDuration(), 1.0e-4F);
        const std::size_t emitterCount = inst.GetEmitterCount();

        for (std::size_t emitterIdx = 0U; emitterIdx < emitterCount; ++emitterIdx) {
            const VFX::ParticleProgram& program = inst.GetProgram(emitterIdx);
            const VFX::VfxEmitterOwnership* const ownership =
                inst.GetSimulationOwnership().TryGet(emitterIdx);
            // This bridge only extracts CPU-resident particle arrays. Pending transfers and GPU-owned
            // emitters must never leak stale CPU data into sprite, ribbon, mesh, or light batches.
            if (ownership == nullptr || !ownership->CanSimulateCpu()) {
                continue;
            }
            const VFX::VfxEmitterState& state = inst.GetEmitterState(emitterIdx);
            if (!program.enabled || state.liveCount == 0U || program.renderers.empty()) {
                continue;
            }

            const float emitterNormAge = std::clamp(state.emitterAge / duration, 0.0F, 1.0F);
            const VFX::VfxAttributeMask mask = program.attributeMask;
            const bool hasPos = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Position);
            const bool hasVel = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Velocity);
            const bool hasCol = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Color);
            const bool hasSize = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Size);
            const bool hasRot = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Rotation);
            const bool hasFrame = VFX::HasVfxAttribute(mask, VFX::VfxAttributeBit::Frame);
            const bool isLocalSpace = program.space == Asset::ParticleSimSpace::Local;

            for (const VFX::VfxRendererDesc& rendererDesc : program.renderers) {
                if (rendererDesc.type == Asset::ParticleModuleType::RibbonRenderer) {
                    if (state.liveCount < 2U || !hasPos) {
                        continue;
                    }
                    const float ribbonWidth = std::max(
                        0.01F, VFX::EvaluateCompiledFloatInput(
                                   rendererDesc.width, emitterNormAge, nullptr, program.curveTables, parameters));
                    const float tileLen = std::max(
                        0.05F, VFX::EvaluateCompiledFloatInput(
                                   rendererDesc.tileLength, emitterNormAge, nullptr, program.curveTables, parameters));
                    const std::size_t maxTrail =
                        static_cast<std::size_t>(std::max(rendererDesc.trailLength, 2));
                    std::vector<std::size_t> order(state.liveCount);
                    for (std::size_t k = 0U; k < state.liveCount; ++k) {
                        order[k] = k;
                    }
                    std::sort(order.begin(), order.end(), [&](const std::size_t a, const std::size_t b) {
                        return state.id[a] < state.id[b];
                    });
                    if (order.size() > maxTrail) {
                        order.erase(order.begin(),
                                    order.begin() + static_cast<std::ptrdiff_t>(order.size() - maxTrail));
                    }

                    VfxRibbonBatch ribbon;
                    ribbon.blend = std::clamp(rendererDesc.blend, 0, 2);
                    ribbon.alphaCutoff = std::clamp(
                        VFX::EvaluateCompiledFloatInput(
                            rendererDesc.alphaCutoff, emitterNormAge, nullptr, program.curveTables, parameters),
                        0.0F, 1.0F);
                    ribbon.softDistance = std::max(
                        0.0F, VFX::EvaluateCompiledFloatInput(
                                  rendererDesc.softDistance, emitterNormAge, nullptr, program.curveTables, parameters));
                    ribbon.cameraFadeNear = std::max(
                        0.0F, VFX::EvaluateCompiledFloatInput(
                                  rendererDesc.cameraFadeNear, emitterNormAge, nullptr, program.curveTables, parameters));
                    ribbon.cameraFadeFar = std::max(
                        0.0F, VFX::EvaluateCompiledFloatInput(
                                  rendererDesc.cameraFadeFar, emitterNormAge, nullptr, program.curveTables, parameters));
                    ribbon.emissive = std::max(
                        0.0F, VFX::EvaluateCompiledFloatInput(
                                  rendererDesc.emissive, emitterNormAge, nullptr, program.curveTables, parameters));
                    ribbon.texturePath = rendererDesc.texturePath;
                    ribbon.materialPath = rendererDesc.materialPath;
                    ribbon.attachEntityKey = activeRef.attachEntityKey;

                    const auto worldPosOf = [&](const std::size_t idx) {
                        Math::Vector3 p{state.posX[idx], state.posY[idx], state.posZ[idx]};
                        if (isLocalSpace) {
                            p = ownerPosition + Math::RotateVector(ownerRotation, p);
                        }
                        return p;
                    };
                    float accumDist = 0.0F;
                    for (std::size_t k = 0U; k + 1U < order.size(); ++k) {
                        const std::size_t i0 = order[k];
                        const std::size_t i1 = order[k + 1U];
                        const Math::Vector3 p0 = worldPosOf(i0);
                        const Math::Vector3 p1 = worldPosOf(i1);
                        if (!Math::IsFinite(p0) || !Math::IsFinite(p1)) {
                            continue;
                        }
                        const Math::Vector3 seg = p1 - p0;
                        const float segLen = Math::Length(seg);
                        if (segLen <= 1.0e-5F) {
                            continue;
                        }
                        const Math::Vector3 tangent = seg * (1.0F / segLen);
                        const Math::Vector3 toCam = safeCameraPos - ((p0 + p1) * 0.5F);
                        const Math::Vector3 viewDir =
                            Math::LengthSquared(toCam) > 1.0e-6F ? Math::Normalize(toCam) : -safeForward;
                        Math::Vector3 side = Math::Cross(tangent, viewDir);
                        side = Math::LengthSquared(side) > 1.0e-6F
                                   ? Math::Normalize(side)
                                   : Math::Vector3{1.0F, 0.0F, 0.0F};
                        const float halfW0 = (hasSize ? std::max(0.01F, state.sizeX[i0]) : 1.0F) *
                                             ribbonWidth * 0.5F;
                        const float halfW1 = (hasSize ? std::max(0.01F, state.sizeX[i1]) : 1.0F) *
                                             ribbonWidth * 0.5F;
                        const float u0 = accumDist / tileLen;
                        accumDist += segLen;
                        const float u1 = accumDist / tileLen;

                        const auto makeVtx = [&](const Math::Vector3& pos, const float u, const float v,
                                                 const std::size_t srcIdx) {
                            VfxSpriteFallbackVertex vtx{};
                            vtx.position = pos;
                            vtx.uv = Math::Vector2{u, v};
                            vtx.red = hasCol ? state.colR[srcIdx] : 1.0F;
                            vtx.green = hasCol ? state.colG[srcIdx] : 1.0F;
                            vtx.blue = hasCol ? state.colB[srcIdx] : 1.0F;
                            vtx.alpha = hasCol ? state.colA[srcIdx] : 1.0F;
                            vtx.frame = hasFrame ? state.frame[srcIdx] : 0.0F;
                            return vtx;
                        };
                        const VfxSpriteFallbackVertex a = makeVtx(p0 - side * halfW0, u0, 0.0F, i0);
                        const VfxSpriteFallbackVertex b = makeVtx(p0 + side * halfW0, u0, 1.0F, i0);
                        const VfxSpriteFallbackVertex c = makeVtx(p1 + side * halfW1, u1, 1.0F, i1);
                        const VfxSpriteFallbackVertex d = makeVtx(p1 - side * halfW1, u1, 0.0F, i1);
                        ribbon.vertices.push_back(a);
                        ribbon.vertices.push_back(b);
                        ribbon.vertices.push_back(c);
                        ribbon.vertices.push_back(a);
                        ribbon.vertices.push_back(c);
                        ribbon.vertices.push_back(d);
                    }
                    if (!ribbon.vertices.empty()) {
                        outDrawList.stats.ribbonVerticesExtracted += ribbon.vertices.size();
                        ++outDrawList.stats.ribbonBatchesExtracted;
                        outDrawList.ribbonBatches.push_back(std::move(ribbon));
                    }
                    continue;
                }
                if (rendererDesc.type == Asset::ParticleModuleType::LightRenderer) {
                    if (!hasPos) {
                        continue;
                    }
                    const float lightRange = VFX::EvaluateCompiledFloatInput(
                        rendererDesc.radius, emitterNormAge, nullptr, program.curveTables, parameters);
                    const float lightIntensity = VFX::EvaluateCompiledFloatInput(
                        rendererDesc.intensity, emitterNormAge, nullptr, program.curveTables, parameters);
                    if (!std::isfinite(lightRange) || lightRange <= 0.0F ||
                        !std::isfinite(lightIntensity) || lightIntensity <= 0.0F) {
                        continue;
                    }

                    const std::size_t remainingBudget =
                        outDrawList.stats.lightCandidatesExtracted < kMaximumVfxLightCandidatesPerFrame
                            ? (kMaximumVfxLightCandidatesPerFrame -
                               outDrawList.stats.lightCandidatesExtracted)
                            : 0U;
                    const std::size_t countToExtract = std::min(state.liveCount, remainingBudget);
                    if (state.liveCount > countToExtract) {
                        outDrawList.stats.lightCandidatesTruncated += state.liveCount - countToExtract;
                    }
                    for (std::size_t particleIndex = 0U; particleIndex < countToExtract; ++particleIndex) {
                        Math::Vector3 position{state.posX[particleIndex], state.posY[particleIndex],
                                               state.posZ[particleIndex]};
                        if (isLocalSpace) {
                            position = ownerPosition + Math::RotateVector(ownerRotation, position);
                        }
                        if (!Math::IsFinite(position)) {
                            continue;
                        }

                        Math::Vector3 color{1.0F, 1.0F, 1.0F};
                        float alpha = 1.0F;
                        if (hasCol) {
                            const float red = state.colR[particleIndex];
                            const float green = state.colG[particleIndex];
                            const float blue = state.colB[particleIndex];
                            alpha = state.colA[particleIndex];
                            if (!std::isfinite(red) || !std::isfinite(green) || !std::isfinite(blue) ||
                                !std::isfinite(alpha)) {
                                continue;
                            }
                            color = Math::Vector3{std::max(0.0F, red), std::max(0.0F, green),
                                                  std::max(0.0F, blue)};
                            alpha = std::clamp(alpha, 0.0F, 1.0F);
                        }
                        const float effectiveIntensity = lightIntensity * alpha;
                        if (effectiveIntensity <= 0.0F || !std::isfinite(effectiveIntensity)) {
                            continue;
                        }
                        outDrawList.lightCandidates.push_back(
                            VfxLightInstance{position, color, effectiveIntensity, lightRange});
                        ++outDrawList.stats.lightCandidatesExtracted;
                    }
                    continue;
                }
                if (rendererDesc.type == Asset::ParticleModuleType::MeshRenderer) {
                    if (!hasPos || rendererDesc.meshPath.empty()) {
                        continue;
                    }
                    const std::size_t remainingBudget =
                        outDrawList.stats.meshInstancesExtracted < kMaximumVfxMeshInstancesPerFrame
                            ? (kMaximumVfxMeshInstancesPerFrame - outDrawList.stats.meshInstancesExtracted)
                            : 0U;
                    const std::size_t countToExtract = std::min(state.liveCount, remainingBudget);
                    if (state.liveCount > countToExtract) {
                        outDrawList.stats.meshInstancesTruncated += state.liveCount - countToExtract;
                    }
                    if (countToExtract == 0U) {
                        continue;
                    }

                    VfxMeshBatch batch;
                    batch.meshPath = rendererDesc.meshPath;
                    batch.materialPath = rendererDesc.materialPath;
                    batch.attachEntityKey = activeRef.attachEntityKey;
                    batch.instances.reserve(countToExtract);
                    Math::Vector3 localAxis =
                        VFX::EvaluateCompiledVectorInput(rendererDesc.axis, nullptr, parameters);
                    if (!Math::IsFinite(localAxis) || Math::LengthSquared(localAxis) <= 1.0e-8F) {
                        localAxis = Math::Vector3{0.0F, 1.0F, 0.0F};
                    } else {
                        localAxis = Math::Normalize(localAxis);
                    }
                    const Math::Vector3 worldAxis =
                        isLocalSpace ? Math::Normalize(Math::RotateVector(ownerRotation, localAxis)) : localAxis;

                    for (std::size_t particleIndex = 0U; particleIndex < countToExtract; ++particleIndex) {
                        Math::Vector3 position{state.posX[particleIndex], state.posY[particleIndex],
                                               state.posZ[particleIndex]};
                        Math::Vector3 velocity = hasVel
                            ? Math::Vector3{state.velX[particleIndex], state.velY[particleIndex],
                                            state.velZ[particleIndex]}
                            : Math::Vector3{};
                        if (isLocalSpace) {
                            position = ownerPosition + Math::RotateVector(ownerRotation, position);
                            velocity = Math::RotateVector(ownerRotation, velocity);
                        }
                        if (!Math::IsFinite(position)) {
                            continue;
                        }
                        if (!Math::IsFinite(velocity)) {
                            velocity = Math::Vector3{};
                        }

                        const float rotationDegrees =
                            hasRot && std::isfinite(state.rotation[particleIndex])
                                ? state.rotation[particleIndex] : 0.0F;
                        Math::Quaternion particleRotation{};
                        if (rendererDesc.orient == 1 && Math::LengthSquared(velocity) > 1.0e-8F) {
                            if (!Math::TryMakeLookAt(velocity, worldAxis, particleRotation) &&
                                !Math::TryMakeLookAt(velocity, Math::Vector3{0.0F, 0.0F, 1.0F},
                                                     particleRotation) &&
                                !Math::TryMakeLookAt(velocity, Math::Vector3{1.0F, 0.0F, 0.0F},
                                                     particleRotation)) {
                                particleRotation = Math::Quaternion{};
                            }
                        }
                        Math::Quaternion spinRotation{};
                        if (!Math::TryMakeAxisAngle(worldAxis, rotationDegrees * kDegToRad, spinRotation)) {
                            spinRotation = Math::Quaternion{};
                        }
                        particleRotation = Math::Multiply(particleRotation, spinRotation);
                        Math::Quaternion normalizedRotation{};
                        if (!Math::TryNormalize(particleRotation, normalizedRotation)) {
                            normalizedRotation = Math::Quaternion{};
                        }

                        const float sizeX = hasSize && std::isfinite(state.sizeX[particleIndex])
                            ? std::max(0.0F, state.sizeX[particleIndex]) : 1.0F;
                        const float sizeY = hasSize && std::isfinite(state.sizeY[particleIndex])
                            ? std::max(0.0F, state.sizeY[particleIndex]) : 1.0F;
                        const Math::Vector3 scale{sizeX, sizeY, sizeX};
                        const Math::Matrix4x4 worldMatrix =
                            Math::Matrix4x4::ComposeTrs(position, normalizedRotation, scale);
                        const Math::Vector3 relativePosition = position - safeCameraPos;
                        const float sortDepth = hasValidForward
                            ? Math::Dot(relativePosition, safeForward)
                            : Math::Length(relativePosition);
                        const float opacity = hasCol && std::isfinite(state.colA[particleIndex])
                            ? std::clamp(state.colA[particleIndex], 0.0F, 1.0F) : 1.0F;
                        batch.instances.push_back(VfxMeshInstance{
                            worldMatrix, std::isfinite(sortDepth) ? sortDepth : 0.0F, opacity});
                    }

                    if (!batch.instances.empty()) {
                        outDrawList.stats.meshInstancesExtracted += batch.instances.size();
                        ++outDrawList.stats.meshBatchesExtracted;
                        outDrawList.meshBatches.push_back(std::move(batch));
                    }
                    continue;
                }
                if (rendererDesc.type != Asset::ParticleModuleType::SpriteRenderer) {
                    continue;
                }

                VfxSpriteBatch batch;
                batch.facing = std::clamp(rendererDesc.facing, 0, 3);
                batch.blend = std::clamp(rendererDesc.blend, 0, 2);
                batch.rows = std::max(rendererDesc.rows, 1);
                batch.cols = std::max(rendererDesc.cols, 1);
                batch.frameBlend = rendererDesc.frameBlend != 0 ? 1 : 0;
                batch.stretchScale = std::max(
                    0.0F, VFX::EvaluateCompiledFloatInput(
                              rendererDesc.stretchScale, emitterNormAge, nullptr, program.curveTables, parameters));
                batch.alphaCutoff = std::clamp(
                    VFX::EvaluateCompiledFloatInput(
                        rendererDesc.alphaCutoff, emitterNormAge, nullptr, program.curveTables, parameters),
                    0.0F, 1.0F);
                batch.softDistance = std::max(
                    0.0F, VFX::EvaluateCompiledFloatInput(
                              rendererDesc.softDistance, emitterNormAge, nullptr, program.curveTables, parameters));
                batch.cameraFadeNear = std::max(
                    0.0F, VFX::EvaluateCompiledFloatInput(
                              rendererDesc.cameraFadeNear, emitterNormAge, nullptr, program.curveTables, parameters));
                batch.cameraFadeFar = std::max(
                    0.0F, VFX::EvaluateCompiledFloatInput(
                              rendererDesc.cameraFadeFar, emitterNormAge, nullptr, program.curveTables, parameters));
                batch.emissive = std::max(
                    0.0F, VFX::EvaluateCompiledFloatInput(
                              rendererDesc.emissive, emitterNormAge, nullptr, program.curveTables, parameters));
                Math::Vector3 axis =
                    VFX::EvaluateCompiledVectorInput(rendererDesc.axis, nullptr, parameters);
                if (!Math::IsFinite(axis) || Math::LengthSquared(axis) < 1.0e-8F) {
                    axis = Math::Vector3{0.0F, 1.0F, 0.0F};
                } else {
                    axis = Math::Normalize(axis);
                }
                batch.axis = axis;
                batch.texturePath = rendererDesc.texturePath;
                batch.materialPath = rendererDesc.materialPath;
                batch.attachEntityKey = activeRef.attachEntityKey;

                const std::size_t remainingBudget =
                    outDrawList.stats.instancesExtracted < maxInstances
                        ? (maxInstances - outDrawList.stats.instancesExtracted)
                        : 0U;
                const std::size_t countToExtract = std::min(state.liveCount, remainingBudget);
                if (state.liveCount > countToExtract) {
                    outDrawList.stats.instancesTruncated += (state.liveCount - countToExtract);
                }
                if (countToExtract == 0U) {
                    continue;
                }

                batch.instances.reserve(countToExtract);
                batch.sortDepths.reserve(countToExtract);

                for (std::size_t i = 0U; i < countToExtract; ++i) {
                    Math::Vector3 pos = hasPos
                        ? Math::Vector3{state.posX[i], state.posY[i], state.posZ[i]}
                        : Math::Vector3{};
                    Math::Vector3 vel = hasVel
                        ? Math::Vector3{state.velX[i], state.velY[i], state.velZ[i]}
                        : Math::Vector3{};
                    if (isLocalSpace) {
                        pos = ownerPosition + Math::RotateVector(ownerRotation, pos);
                        vel = Math::RotateVector(ownerRotation, vel);
                    }
                    if (!Math::IsFinite(pos)) {
                        continue;
                    }
                    if (!Math::IsFinite(vel)) {
                        vel = Math::Vector3{};
                    }

                    const float colR = hasCol ? state.colR[i] : 1.0F;
                    const float colG = hasCol ? state.colG[i] : 1.0F;
                    const float colB = hasCol ? state.colB[i] : 1.0F;
                    const float colA = hasCol ? state.colA[i] : 1.0F;
                    const Math::Vector2 size = hasSize
                        ? Math::Vector2{std::max(0.0F, state.sizeX[i]), std::max(0.0F, state.sizeY[i])}
                        : Math::Vector2{1.0F, 1.0F};
                    const float rotRad = (hasRot && std::isfinite(state.rotation[i]))
                        ? (state.rotation[i] * kDegToRad)
                        : 0.0F;
                    const float frame = (hasFrame && std::isfinite(state.frame[i])) ? state.frame[i] : 0.0F;

                    batch.instances.push_back(MakeVfxSpriteGpuInstance(
                        pos, rotRad, vel, frame, size, colR, colG, colB, colA));

                    const Math::Vector3 relToCam = pos - safeCameraPos;
                    const float depth = hasValidForward
                        ? Math::Dot(relToCam, safeForward)
                        : Math::Length(relToCam);
                    batch.sortDepths.push_back(std::isfinite(depth) ? depth : 0.0F);
                }

                if (!batch.instances.empty()) {
                    outDrawList.stats.instancesExtracted += batch.instances.size();
                    ++outDrawList.stats.batchesExtracted;
                    if (batch.blend == 2) {
                        ++outDrawList.stats.opaqueBatchesExtracted;
                    } else {
                        ++outDrawList.stats.translucentBatchesExtracted;
                    }
                    outDrawList.batches.push_back(std::move(batch));
                }
            }
        }
    }
}

} // namespace AE::Render

