// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "posedrive_build_key.h"

#include "posedrive_shared_scaling.h"

#include <vector>

namespace AE::PoseDrive {

namespace {
constexpr std::uint64_t kPrime = 0x100000001B3ULL;
} // namespace

void BuildKeyHasher::Bytes(const void* data, const std::size_t size) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0U; i < size; ++i) {
        m_hash = (m_hash ^ bytes[i]) * kPrime;
    }
}

void BuildKeyHasher::Text(const std::string& text) noexcept {
    const std::uint64_t size = text.size();
    Value(size);
    Bytes(text.data(), text.size());
}

BuildKeyHasher::BuildKeyHasher(const PoseSchema& schema, const BuildOptions& options) {
    Value(kBuilderKeyVersion);
    Text(SerializePoseSchema(schema));
    Value(static_cast<std::uint32_t>(options.quantization));
    Value(static_cast<std::uint32_t>(options.index));
    Value(options.requireConformed);
    // A database built with a shared scaling holds other numbers than the same clips built alone.
    const bool scaled = options.scaling != nullptr;
    Value(scaled);
    if (scaled) {
        Value(options.scaling->layoutHash);
        const std::uint64_t count = options.scaling->means.size();
        Value(count);
        Bytes(options.scaling->means.data(), options.scaling->means.size() * sizeof(float));
        Bytes(options.scaling->stds.data(), options.scaling->stds.size() * sizeof(float));
    }
}

void BuildKeyHasher::AddClip(const BuildClip& clip, const SampledClip& sampled, const ClipVariant& variant) {
    Text(clip.clip->Id());
    Value(clip.looping);
    Value(variant.mirrored);
    Value(variant.speed);
    Value(clip.tags);
    const std::uint64_t ranges = clip.ranges.size();
    Value(ranges);
    for (const TagRange& range : clip.ranges) {
        Value(range.startSeconds);
        Value(range.endSeconds);
        Value(range.tags);
    }
    Value(clip.clip->Duration());
    Value(sampled.sampleCount);
    Value(sampled.jointCount);
    // Every vector carries its length first, so "no orientations" and "some orientations" cannot read alike.
    for (const std::vector<float>* values : {&sampled.rootPosition, &sampled.rootForward, &sampled.jointPosition, &sampled.jointRotation, &sampled.signals}) {
        const std::uint64_t count = values->size();
        Value(count);
        Bytes(values->data(), values->size() * sizeof(float));
    }
}

std::uint64_t BuildKeyHasher::Result() const noexcept {
    return m_hash == 0U ? 1U : m_hash;
}

BuildKeyResult ComputeBuildKey(const PoseSchema& schema, const BuildOptions& options, const std::span<const BuildClip> clips) {
    CompiledSchema compiled;
    if (const SchemaResult result = CompilePoseSchema(schema, compiled); !result.IsValid()) {
        return {false, 0U, result.field + ": " + result.message};
    }
    BuildKeyHasher hasher(schema, options);
    std::vector<WorldBone> world;
    std::uint64_t samples = 0U;
    for (const BuildClip& entry : clips) {
        if (entry.clip == nullptr || !entry.clip->Skeletal() || entry.clip->Bones().empty()) {
            return {false, 0U, "A clip is missing or has no skeleton."};
        }
        std::string problem;
        const std::vector<ClipVariant> variants = VariantsOf(entry, problem);
        if (variants.empty()) {
            return {false, 0U, problem};
        }
        for (const ClipVariant& variant : variants) {
            if (options.control != nullptr && options.control->cancel.load(std::memory_order_relaxed)) {
                return {false, 0U, "The build was cancelled."};
            }
            const std::uint32_t count = VariantSampleCount(*entry.clip, schema, entry.looping, variant);
            samples += count;
            if (samples > options.maxSamples) {
                return {false, 0U, "The database would hold too many samples."};
            }
            SampledClip sampled;
            if (const VariantOutcome outcome = SampleVariant(*entry.clip, schema, compiled, options.mirror, variant, entry.looping, count, world, sampled);
                !outcome.ok) {
                return {false, 0U, outcome.problem};
            }
            hasher.AddClip(entry, sampled, variant);
        }
    }
    return {true, hasher.Result(), {}};
}

} // namespace AE::PoseDrive
