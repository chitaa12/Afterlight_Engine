// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <string_view>

namespace AE::Render::Shader::VfxGpu {

/// Desktop OpenGL 4.3 first implementation. Vulkan remains on CPU fallback until matching baked
/// SPIR-V is generated and portability tests cover this exact source.
inline constexpr std::string_view kClearCounters = R"GLSL(#version 430 core
layout(local_size_x = 1) in;

layout(std430, binding = 0) readonly buffer SourceCounterBlock {
    uint sourceLiveCount;
    uint sourceNextParticleId;
    uint sourceSpawnOverflowCount;
    uint sourceReserved;
} sourceCounters;

layout(std430, binding = 1) buffer DestinationCounterBlock {
    uint liveCount;
    uint nextParticleId;
    uint spawnOverflowCount;
    uint reserved;
} destinationCounters;

layout(std430, binding = 2) buffer DrawCommandBlock {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
} drawCommand;

void main() {
    destinationCounters.liveCount = 0u;
    destinationCounters.nextParticleId = sourceCounters.sourceNextParticleId;
    destinationCounters.spawnOverflowCount = 0u;
    destinationCounters.reserved = 0u;
    drawCommand.instanceCount = 0u;
}
)GLSL";

/// One invocation updates one source particle OR creates one requested spawn. Survivors are
/// compacted with an atomic slot allocator into the destination buffer; the same accepted count
/// feeds DrawIndexedIndirect. Ordering is intentionally unspecified, identity is stable.
inline constexpr std::string_view kSimulate = R"GLSL(#version 430 core
layout(local_size_x = 64) in;

struct VfxGpuParticleState {
    vec4 positionAge;
    vec4 velocityLifetime;
    vec4 color;
    vec4 sizeRotationSpin;
    uvec4 identityFlags;
};

struct VfxSpriteInstanceData {
    vec4 positionAndRotation;
    vec4 velocityAndFrame;
    vec4 sizeAndColor;
};

layout(std430, binding = 0) readonly buffer SourceParticleBlock {
    VfxGpuParticleState sourceParticles[];
};

layout(std430, binding = 1) writeonly buffer DestinationParticleBlock {
    VfxGpuParticleState destinationParticles[];
};

layout(std430, binding = 2) readonly buffer SourceCounterBlock {
    uint sourceLiveCount;
    uint sourceNextParticleId;
    uint sourceSpawnOverflowCount;
    uint sourceReserved;
} sourceCounters;

layout(std430, binding = 3) buffer DestinationCounterBlock {
    uint liveCount;
    uint nextParticleId;
    uint spawnOverflowCount;
    uint reserved;
} destinationCounters;

layout(std430, binding = 4) buffer DrawCommandBlock {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
} drawCommand;

layout(std430, binding = 6) writeonly buffer VfxSpriteInstanceBlock {
    VfxSpriteInstanceData spriteInstances[];
};

layout(std430, binding = 5) readonly buffer VfxSimulationParams {
    vec4 frameAcceleration;       // dt, acceleration.xyz
    vec4 spawnDynamics;           // drag, lifetime, size.x, size.y
    vec4 spawnPositionRotation;   // position.xyz, rotation
    vec4 spawnVelocitySpin;       // velocity.xyz, spin
    vec4 spawnColor;
    uvec4 countsAndSeed;           // spawnCount, maxParticles, randomSeed, flags
} params;

// Must stay bit-identical to VFX::HashVfxSeed(emitterSeed, particleId).
// GLSL uint arithmetic wraps modulo 2^32, matching the CPU unsigned implementation.
uint HashVfxSeed(uint emitterSeed, uint particleId) {
    uint h = emitterSeed * 0x9e3779b1u + 0x85ebca77u;
    h ^= particleId + 0xc2b2ae3du + (h << 6u) + (h >> 2u);
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    h *= 0x846ca68bu;
    h ^= h >> 16u;
    return h;
}

void main() {
    const uint index = gl_GlobalInvocationID.x;
    const uint capacity = params.countsAndSeed.y;
    const uint sourceCount = min(sourceCounters.sourceLiveCount, capacity);
    const uint spawnCount = params.countsAndSeed.x;
    if (index >= sourceCount + spawnCount) {
        return;
    }

    VfxGpuParticleState particle;
    if (index < sourceCount) {
        particle = sourceParticles[index];
        if ((particle.identityFlags.z & 1u) == 0u) {
            return;
        }

        const float dt = params.frameAcceleration.x;
        // Match the CPU VfxInstance integrator exactly: Gravity and Drag both
        // accumulate acceleration, then velocity is advanced once by a * dt.
        precise float nextVelocityX = particle.velocityLifetime.x +
            (params.frameAcceleration.y - particle.velocityLifetime.x * params.spawnDynamics.x) * dt;
        precise float nextVelocityY = particle.velocityLifetime.y +
            (params.frameAcceleration.z - particle.velocityLifetime.y * params.spawnDynamics.x) * dt;
        precise float nextVelocityZ = particle.velocityLifetime.z +
            (params.frameAcceleration.w - particle.velocityLifetime.z * params.spawnDynamics.x) * dt;

        precise float nextPositionX = particle.positionAge.x + nextVelocityX * dt;
        precise float nextPositionY = particle.positionAge.y + nextVelocityY * dt;
        precise float nextPositionZ = particle.positionAge.z + nextVelocityZ * dt;
        precise float nextAge = particle.positionAge.w + dt;
        precise float nextLifetime = particle.velocityLifetime.w - dt;
        if (nextLifetime <= 0.0) {
            return;
        }

        particle.positionAge = vec4(nextPositionX, nextPositionY, nextPositionZ, nextAge);
        particle.velocityLifetime =
            vec4(nextVelocityX, nextVelocityY, nextVelocityZ, nextLifetime);
        particle.sizeRotationSpin.z += particle.sizeRotationSpin.w * dt;
    } else {
        particle.positionAge = vec4(params.spawnPositionRotation.xyz, 0.0);
        particle.velocityLifetime = vec4(params.spawnVelocitySpin.xyz, params.spawnDynamics.y);
        particle.color = params.spawnColor;
        particle.sizeRotationSpin =
            vec4(params.spawnDynamics.zw, params.spawnPositionRotation.w, params.spawnVelocitySpin.w);
        particle.identityFlags = uvec4(0u, 0u, 1u, 0u);
    }

    const uint outputSlot = atomicAdd(destinationCounters.liveCount, 1u);
    if (outputSlot >= capacity) {
        atomicMin(destinationCounters.liveCount, capacity);
        atomicAdd(destinationCounters.spawnOverflowCount, 1u);
        return;
    }

    // CPU VFX allocates IDs only for particles that are actually appended to the emitter.
    if (index >= sourceCount) {
        const uint particleId = atomicAdd(destinationCounters.nextParticleId, 1u);
        particle.identityFlags.x = particleId;
        particle.identityFlags.y = HashVfxSeed(params.countsAndSeed.z, particleId);
    }

    destinationParticles[outputSlot] = particle;

    VfxSpriteInstanceData sprite;
    sprite.positionAndRotation =
        vec4(particle.positionAge.xyz, particle.sizeRotationSpin.z);
    sprite.velocityAndFrame = vec4(particle.velocityLifetime.xyz, 0.0);

    const vec3 safeRgb = max(particle.color.rgb, vec3(0.0));
    const float hdrScale = max(max(max(safeRgb.r, safeRgb.g), safeRgb.b), 1.0);
    const vec4 normalizedColor =
        vec4(safeRgb / hdrScale, clamp(particle.color.a, 0.0, 1.0));
    const uvec4 rgba8 = uvec4(floor(clamp(normalizedColor, 0.0, 1.0) * 255.0 + 0.5));
    const uint packedColor = rgba8.r | (rgba8.g << 8u) | (rgba8.b << 16u) | (rgba8.a << 24u);
    sprite.sizeAndColor = vec4(particle.sizeRotationSpin.xy, uintBitsToFloat(packedColor), hdrScale);
    spriteInstances[outputSlot] = sprite;

    atomicAdd(drawCommand.instanceCount, 1u);
}
)GLSL";

} // namespace AE::Render::Shader::VfxGpu
