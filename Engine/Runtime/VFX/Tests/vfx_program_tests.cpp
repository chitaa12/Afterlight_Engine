// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "vfx_program.h"
#include "vfx_templates.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

#include <gtest/gtest.h>

#include "Support/test_scratch.h"

namespace AE::VFX::Tests {
namespace {

using namespace Asset;

[[nodiscard]] ParticleSystemAsset MakeCompilableBaseSystem() {
    ParticleSystemAsset sys;
    ParticleEmitterAsset em;
    em.name = "Main";
    em.maxParticles = 500U;
    em.emitterUpdate.push_back(MakeDefaultParticleModule(1U, ParticleModuleType::SpawnRate));
    em.particleSpawn.push_back(MakeDefaultParticleModule(2U, ParticleModuleType::InitialLifetime));
    em.render.push_back(MakeDefaultParticleModule(3U, ParticleModuleType::SpriteRenderer));
    sys.emitters.push_back(std::move(em));
    return sys;
}

[[nodiscard]] bool HasSeverity(const std::vector<ParticleCompileMessage>& msgs,
                                  const ParticleCompileMessage::Severity sev,
                                  const std::uint32_t moduleId = 0U,
                                  const bool matchId = false) {
    return std::any_of(msgs.begin(), msgs.end(), [&](const ParticleCompileMessage& msg) {
        return msg.severity == sev && (!matchId || msg.moduleId == moduleId);
    });
}

TEST(VfxProgramTest, RejectsEmptyAndDuplicateEmitterNames) {
    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;

    {
        auto sys = MakeCompilableBaseSystem();
        ParticleEmitterAsset duplicate;
        duplicate.name = "Main";
        sys.emitters.push_back(std::move(duplicate));

        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error));
        EXPECT_NE(std::find_if(messages.begin(), messages.end(), [](const ParticleCompileMessage& message) {
            return message.text.find("must be unique") != std::string::npos;
        }), messages.end());
    }

    {
        auto sys = MakeCompilableBaseSystem();
        ParticleEmitterAsset unnamed;
        unnamed.name.clear();
        sys.emitters.push_back(std::move(unnamed));

        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_NE(std::find_if(messages.begin(), messages.end(), [](const ParticleCompileMessage& message) {
            return message.text.find("must not be empty") != std::string::npos;
        }), messages.end());
    }
}

TEST(VfxProgramTest, RejectsDuplicateModuleIdsAcrossStagesAndDetachedNodes) {
    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;

    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].particleUpdate.push_back(
            MakeDefaultParticleModule(2U, ParticleModuleType::Gravity));
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_NE(std::find_if(messages.begin(), messages.end(), [](const ParticleCompileMessage& message) {
            return message.text.find("module IDs must be unique") != std::string::npos;
        }), messages.end());
    }

    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].detached.push_back(
            MakeDefaultParticleModule(3U, ParticleModuleType::SpriteRenderer));
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_NE(std::find_if(messages.begin(), messages.end(), [](const ParticleCompileMessage& message) {
            return message.text.find("module IDs must be unique") != std::string::npos;
        }), messages.end());
    }
}

TEST(VfxProgramTest, EveryStarterTemplateIsValidAndCompilesAllEmitters) {
    const auto& templates = GetParticleTemplates();
    ASSERT_FALSE(templates.empty());

    for (const ParticleTemplateInfo& info : templates) {
        SCOPED_TRACE(std::string(info.name));
        const ParticleSystemAsset system = CreateParticleTemplate(info.kind);

        ASSERT_TRUE(IsParticleSystemAssetValid(system));
        ASSERT_FALSE(system.emitters.empty());

        for (std::size_t emitterIndex = 0U; emitterIndex < system.emitters.size(); ++emitterIndex) {
            ParticleProgram program;
            std::vector<ParticleCompileMessage> messages;
            ASSERT_TRUE(CompileParticleEmitter(system, emitterIndex, program, messages));
            EXPECT_FALSE(program.renderers.empty());
            EXPECT_TRUE(std::none_of(messages.begin(), messages.end(), [](const ParticleCompileMessage& message) {
                return message.severity == ParticleCompileMessage::Severity::Error;
            }));
        }
    }
}

TEST(VfxProgramTest, EveryStarterTemplateSurvivesSaveLoadAndCompiles) {
    const auto dir = ::AE::Tests::MakeTestCaseDirectory("starter-template-roundtrip");

    for (const ParticleTemplateInfo& info : GetParticleTemplates()) {
        SCOPED_TRACE(std::string(info.name));
        const ParticleSystemAsset original = CreateParticleTemplate(info.kind);
        const std::filesystem::path assetPath =
            dir / (std::string(info.name) + ".asset");

        ASSERT_TRUE(IsParticleSystemAssetValid(original));
        ASSERT_TRUE(SaveParticleSystemAsset(original, assetPath));

        ParticleSystemAsset loaded;
        ASSERT_TRUE(LoadParticleSystemAsset(assetPath, loaded));
        EXPECT_EQ(loaded, original);

        for (std::size_t emitterIndex = 0U; emitterIndex < loaded.emitters.size(); ++emitterIndex) {
            ParticleProgram program;
            std::vector<ParticleCompileMessage> messages;
            ASSERT_TRUE(CompileParticleEmitter(loaded, emitterIndex, program, messages));
            EXPECT_FALSE(program.renderers.empty());
            EXPECT_TRUE(std::none_of(messages.begin(), messages.end(), [](const ParticleCompileMessage& message) {
                return message.severity == ParticleCompileMessage::Severity::Error;
            }));
        }
    }

    std::filesystem::remove_all(dir);
}

TEST(VfxProgramTest, ReportsAllRequiredCompileErrors) {
    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;

    // 1. Wrong stage
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].particleSpawn.push_back(MakeDefaultParticleModule(20U, ParticleModuleType::Gravity));
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 20U, true));
    }

    // 2. Wire to missing node & cycle in Math nodes
    {
        auto sys = MakeCompilableBaseSystem();
        auto cond = MakeDefaultParticleModule(21U, ParticleModuleType::KillByCondition);
        cond.floats["Condition"].kind = ParticleValueKind::Wire;
        cond.floats["Condition"].wireNode = 999U;
        sys.emitters[0].particleUpdate.push_back(std::move(cond));
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 21U, true));
    }
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].mathNodes = {
            {50U, "add", {51U}, 0.0F, 0.0F, 0.0F},
            {51U, "mul", {50U}, 0.0F, 0.0F, 0.0F},
        };
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error));
    }

    // 3. UserParameter wrong type
    {
        auto sys = MakeCompilableBaseSystem();
        sys.parameters.push_back({"MyColor", ParticleUserParameterType::Color, {1.0F, 1.0F, 1.0F}, 1.0F});
        sys.emitters[0].emitterUpdate[0].floats["Rate"].kind = ParticleValueKind::UserParameter;
        sys.emitters[0].emitterUpdate[0].floats["Rate"].parameter = "MyColor";
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 1U, true));
    }

    // 4. Render stage with no enabled renderer
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].render.clear();
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error));
    }
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].render[0].enabled = false;
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error));
    }

    // 5. SpriteRenderer / RibbonRenderer texture non-.aetex or missing file
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].render[0].strings["Texture"] = "not_a_texture.png";
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 3U, true));
    }
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].render[0].strings["Texture"] = "missing_spark.aetex";
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 3U, true));
    }

    // 6. MeshRenderer & ShapeMeshSurface missing mesh
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].render[0] = MakeDefaultParticleModule(30U, ParticleModuleType::MeshRenderer);
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 30U, true));
    }
    {
        auto sys = MakeCompilableBaseSystem();
        auto shape = MakeDefaultParticleModule(31U, ParticleModuleType::ShapeMeshSurface);
        shape.strings["Mesh"] = "missing.aemodel";
        sys.emitters[0].particleSpawn.push_back(std::move(shape));
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 31U, true));
    }

    // 7. EventOnDeath / EventOnCollision missing target or self-target
    {
        auto sys = MakeCompilableBaseSystem();
        auto ev = MakeDefaultParticleModule(40U, ParticleModuleType::EventOnDeath);
        ev.strings["TargetEmitter"] = "NonExistent";
        sys.emitters[0].particleUpdate.push_back(std::move(ev));
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 40U, true));
    }
    {
        auto sys = MakeCompilableBaseSystem();
        auto ev = MakeDefaultParticleModule(41U, ParticleModuleType::EventOnCollision);
        ev.strings["TargetEmitter"] = "Main";
        sys.emitters[0].particleUpdate.push_back(std::move(ev));
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error, 41U, true));
    }
}

TEST(VfxProgramTest, FailedCompilePreservesLastGoodProgram) {
    auto validSystem = MakeCompilableBaseSystem();
    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;
    ASSERT_TRUE(CompileParticleEmitter(validSystem, 0U, program, messages));
    ASSERT_EQ(program.emitterName, "Main");

    const std::string previousEmitterName = program.emitterName;
    const bool previousEnabled = program.enabled;
    const Asset::ParticleSimSpace previousSpace = program.space;
    const Asset::ParticleSimTarget previousTarget = program.target;
    const std::uint32_t previousMaxParticles = program.maxParticles;
    const std::uint32_t previousSeed = program.seed;
    const VfxAttributeMask previousAttributeMask = program.attributeMask;
    const std::size_t previousSpawnOpCount = program.particleSpawnOps.size();
    const std::size_t previousUpdateOpCount = program.particleUpdateOps.size();
    const std::size_t previousRendererCount = program.renderers.size();

    auto invalidSystem = MakeCompilableBaseSystem();
    invalidSystem.emitters[0].name = "Broken";
    invalidSystem.emitters[0].target = Asset::ParticleSimTarget::Gpu;
    invalidSystem.emitters[0].render.clear();

    EXPECT_FALSE(CompileParticleEmitter(invalidSystem, 0U, program, messages));
    EXPECT_FALSE(messages.empty());

    EXPECT_EQ(program.emitterName, previousEmitterName);
    EXPECT_EQ(program.enabled, previousEnabled);
    EXPECT_EQ(program.space, previousSpace);
    EXPECT_EQ(program.target, previousTarget);
    EXPECT_EQ(program.maxParticles, previousMaxParticles);
    EXPECT_EQ(program.seed, previousSeed);
    EXPECT_EQ(program.attributeMask, previousAttributeMask);
    EXPECT_EQ(program.particleSpawnOps.size(), previousSpawnOpCount);
    EXPECT_EQ(program.particleUpdateOps.size(), previousUpdateOpCount);
    EXPECT_EQ(program.renderers.size(), previousRendererCount);
}

TEST(VfxProgramTest, ReportsAllRequiredCompileWarnings) {
    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;

    // 1. CollisionDepth on CPU
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].target = ParticleSimTarget::Cpu;
        sys.emitters[0].particleUpdate.push_back(MakeDefaultParticleModule(10U, ParticleModuleType::CollisionDepth));
        EXPECT_TRUE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Warning, 10U, true));
    }

    // 2. CollisionPhysics with maxParticles > 2000
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].maxParticles = 2500U;
        sys.emitters[0].particleUpdate.push_back(
            MakeDefaultParticleModule(11U, ParticleModuleType::CollisionPhysics));
        EXPECT_TRUE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Warning, 11U, true));
    }

    // 3. maxParticles > 100,000 on CPU
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].target = ParticleSimTarget::Cpu;
        sys.emitters[0].maxParticles = 150'000U;
        EXPECT_TRUE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Warning));
    }

    // 4. Two shapes in Particle Spawn (only the last is kept)
    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].particleSpawn.push_back(MakeDefaultParticleModule(12U, ParticleModuleType::ShapePoint));
        sys.emitters[0].particleSpawn.push_back(MakeDefaultParticleModule(13U, ParticleModuleType::ShapeBox));
        EXPECT_TRUE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Warning, 12U, true));
        int shapeCount = 0;
        ParticleModuleType keptShape = ParticleModuleType::ShapePoint;
        for (const auto& op : program.particleSpawnOps) {
            if (op.type == ParticleModuleType::ShapePoint || op.type == ParticleModuleType::ShapeBox) {
                ++shapeCount;
                keptShape = op.type;
            }
        }
        EXPECT_EQ(shapeCount, 1);
        EXPECT_EQ(keptShape, ParticleModuleType::ShapeBox);
    }
}

TEST(VfxProgramTest, RejectsUnavailableGpuAndRendererBackends) {
    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;

    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].target = ParticleSimTarget::Gpu;
        EXPECT_FALSE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Error));
    }

    {
        auto sys = MakeCompilableBaseSystem();
        sys.emitters[0].target = ParticleSimTarget::Auto;
        ASSERT_TRUE(CompileParticleEmitter(sys, 0U, program, messages));
        EXPECT_EQ(program.target, ParticleSimTarget::Cpu);
        EXPECT_TRUE(HasSeverity(messages, ParticleCompileMessage::Severity::Warning));
    }

}

TEST(VfxProgramTest, CompilesLightRendererAndRequestsParticleColorAttributes) {
    auto sys = MakeCompilableBaseSystem();
    auto light = MakeDefaultParticleModule(34U, ParticleModuleType::LightRenderer);
    light.floats["Radius"].constant = 4.5F;
    light.floats["Intensity"].constant = 3.25F;
    sys.emitters[0].render[0] = std::move(light);

    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;
    ASSERT_TRUE(CompileParticleEmitter(sys, 0U, program, messages));
    ASSERT_EQ(program.renderers.size(), 1U);
    EXPECT_EQ(program.renderers[0].type, ParticleModuleType::LightRenderer);
    EXPECT_FLOAT_EQ(program.renderers[0].radius.constant, 4.5F);
    EXPECT_FLOAT_EQ(program.renderers[0].intensity.constant, 3.25F);
    EXPECT_TRUE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Position));
    EXPECT_TRUE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Color));
    EXPECT_TRUE(messages.empty());
}

TEST(VfxProgramTest, CompilesMeshRendererAndRetainsAssetAndOrientationSettings) {
    const auto dir = ::AE::Tests::MakeTestCaseDirectory("prog-mesh-renderer");
    {
        std::ofstream meshFile(dir / "particle.aemodel", std::ios::binary);
        meshFile << "test asset placeholder";
    }

    auto sys = MakeCompilableBaseSystem();
    auto mesh = MakeDefaultParticleModule(33U, ParticleModuleType::MeshRenderer);
    mesh.strings["Mesh"] = "particle.aemodel";
    mesh.strings["Material"] = "";
    mesh.ints["Orient"] = 1;
    mesh.vectors["Axis"].constant = Math::Vector3{0.0F, 1.0F, 0.0F};
    sys.emitters[0].render[0] = std::move(mesh);

    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;
    ASSERT_TRUE(CompileParticleEmitter(sys, 0U, VfxCompileContext{dir}, program, messages));
    ASSERT_EQ(program.renderers.size(), 1U);
    EXPECT_EQ(program.renderers[0].type, ParticleModuleType::MeshRenderer);
    EXPECT_EQ(program.renderers[0].meshPath, "particle.aemodel");
    EXPECT_EQ(program.renderers[0].orient, 1);
    EXPECT_TRUE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Position));
    EXPECT_TRUE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Velocity));
    EXPECT_TRUE(messages.empty());

    std::filesystem::remove_all(dir);
}

TEST(VfxProgramTest, AllocatesMinimalAttributeMaskAndValidatesExistingTexture) {
    const auto dir = ::AE::Tests::MakeTestCaseDirectory("prog-tex");
    {
        std::ofstream texFile(dir / "spark.aetex", std::ios::binary);
        texFile << "stub";
    }

    auto sys = MakeCompilableBaseSystem();
    sys.emitters[0].particleSpawn.push_back(MakeDefaultParticleModule(5U, ParticleModuleType::ShapePoint));
    sys.emitters[0].render[0].strings["Texture"] = "spark.aetex";

    ParticleProgram program;
    std::vector<ParticleCompileMessage> messages;
    ASSERT_TRUE(CompileParticleEmitter(sys, 0U, VfxCompileContext{dir}, program, messages));
    EXPECT_TRUE(messages.empty());
    EXPECT_TRUE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Position));
    EXPECT_FALSE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Velocity));
    EXPECT_FALSE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Color));
    EXPECT_FALSE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Size));
    EXPECT_FALSE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Rotation));
    EXPECT_FALSE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Frame));
    EXPECT_FALSE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::Mass));
    EXPECT_FALSE(HasVfxAttribute(program.attributeMask, VfxAttributeBit::PrevPosition));

    std::filesystem::remove_all(dir);
}

} // namespace
} // namespace AE::VFX::Tests
