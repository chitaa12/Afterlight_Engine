// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "editor_folder_kind.h"

namespace AE::Editor {
namespace {

TEST(FolderKindTest, TheNameSaysWhatTheFolderIsFor) {
    EXPECT_EQ(FolderKindForName("Blueprints"), FolderKind::Blueprints);
    EXPECT_EQ(FolderKindForName("BP"), FolderKind::Blueprints);
    EXPECT_EQ(FolderKindForName("C++"), FolderKind::Code);
    EXPECT_EQ(FolderKindForName("cpp"), FolderKind::Code);
    EXPECT_EQ(FolderKindForName("Source"), FolderKind::Code);
    EXPECT_EQ(FolderKindForName("UI"), FolderKind::Widgets);
    EXPECT_EQ(FolderKindForName("Textures"), FolderKind::Textures);
    EXPECT_EQ(FolderKindForName("Materials"), FolderKind::Materials);
    EXPECT_EQ(FolderKindForName("Audio"), FolderKind::Audio);
    EXPECT_EQ(FolderKindForName("Levels"), FolderKind::Levels);
    EXPECT_EQ(FolderKindForName("VFX"), FolderKind::Effects);
    EXPECT_EQ(FolderKindForName("Fonts"), FolderKind::Fonts);
}

TEST(FolderKindTest, CaseSpacesDashesAndUnderscoresDoNotMatter) {
    EXPECT_EQ(FolderKindForName("BLUEPRINTS"), FolderKind::Blueprints);
    EXPECT_EQ(FolderKindForName("sound fx"), FolderKind::Audio);
    EXPECT_EQ(FolderKindForName("Sound_FX"), FolderKind::Audio);
    EXPECT_EQ(FolderKindForName("anim-ations"), FolderKind::Animation);
}

TEST(FolderKindTest, AnyOtherNameIsPlainEvenWhenItContainsAKeyword) {
    EXPECT_EQ(FolderKindForName("Enemies"), FolderKind::Plain);
    EXPECT_EQ(FolderKindForName("My Blueprints Backup"), FolderKind::Plain) << "only a name that is the word";
    EXPECT_EQ(FolderKindForName(""), FolderKind::Plain);
    EXPECT_EQ(FolderKindForName("   "), FolderKind::Plain);
}

TEST(FolderKindTest, KnownExtensionsMapToCategoriesWithoutReadingFiles) {
    EXPECT_EQ(FolderKindForExtension(".acpp"), FolderKind::Blueprints);
    EXPECT_EQ(FolderKindForExtension(".ACPP"), FolderKind::Blueprints);
    EXPECT_EQ(FolderKindForExtension(".asset"), FolderKind::Assets) << "an envelope kind is not available from the suffix";
    EXPECT_EQ(FolderKindForExtension(".plugin"), FolderKind::Plugins);
    EXPECT_EQ(FolderKindForExtension(".cpp"), FolderKind::Code);
    EXPECT_EQ(FolderKindForExtension(".png"), FolderKind::Textures);
    EXPECT_EQ(FolderKindForExtension(".wav"), FolderKind::Audio);
    EXPECT_EQ(FolderKindForExtension(".fbx"), FolderKind::Models);
    EXPECT_EQ(FolderKindForExtension(".txt"), FolderKind::Plain);
    EXPECT_EQ(FolderKindForExtension(""), FolderKind::Plain);
}

TEST(FolderKindTest, CurrentAfterlightExtensionsKeepTheirEditorCategories) {
    EXPECT_EQ(FolderKindForExtension(".ashd"), FolderKind::Shaders);
    EXPECT_EQ(FolderKindForExtension(".astd"), FolderKind::Materials);
    EXPECT_EQ(FolderKindForExtension(".arig"), FolderKind::Animation);
    EXPECT_EQ(FolderKindForExtension(".acast"), FolderKind::Animation);
    EXPECT_EQ(FolderKindForExtension(".aorm"), FolderKind::Textures);
    for (const auto* legacy : {".ascn", ".amdl", ".atex", ".amat", ".aanm", ".askl", ".aanl", ".amnt",
                               ".avfx", ".aaud", ".afnt", ".abp", ".awbp", ".apdb", ".aprtr", ".atrv", ".aenv", ".aint", ".atkd"}) {
        EXPECT_EQ(FolderKindForExtension(legacy), FolderKind::Plain) << legacy;
    }
}

TEST(FolderKindTest, AFolderHoldingMostlyOneKindTakesThatKind) {
    const std::vector<std::string> blueprints{".acpp", ".acpp", ".acpp", ".astd"};
    EXPECT_EQ(FolderKindForContents(blueprints), FolderKind::Blueprints) << "3 of 4";
    const std::vector<std::string> mixed{".acpp", ".png", ".wav", ".cpp"};
    EXPECT_EQ(FolderKindForContents(mixed), FolderKind::Plain) << "no kind has most of it";
    const std::vector<std::string> none{".txt", ".md"};
    EXPECT_EQ(FolderKindForContents(none), FolderKind::Plain);
    EXPECT_EQ(FolderKindForContents({}), FolderKind::Plain);
}

TEST(FolderKindTest, FilesOfNoKindDoNotCountAgainstAKind) {
    const std::vector<std::string> code{".cpp", ".h", ".md", ".txt", ".json"};
    EXPECT_EQ(FolderKindForContents(code), FolderKind::Code);
}

TEST(FolderKindTest, TheNameWinsOverTheContents) {
    const std::vector<std::string> textures{".png", ".png", ".png"};
    EXPECT_EQ(ResolveFolderKind("Audio", textures), FolderKind::Audio);
    EXPECT_EQ(ResolveFolderKind("Stuff", textures), FolderKind::Textures);
    EXPECT_EQ(ResolveFolderKind("Stuff", {}), FolderKind::Plain);
}

TEST(FolderKindTest, EveryKindHasItsOwnLineUnderTheName) {
    std::vector<std::string_view> seen;
    for (int i = 0; i <= static_cast<int>(FolderKind::Plugins); ++i) {
        const std::string_view text = FolderKindLabel(static_cast<FolderKind>(i));
        EXPECT_FALSE(text.empty()) << i;
        for (const std::string_view other : seen) {
            EXPECT_NE(text, other) << "each kind reads differently";
        }
        seen.push_back(text);
    }
    EXPECT_EQ(FolderKindLabel(FolderKind::Plain), "Folder");
    EXPECT_EQ(FolderKindLabel(FolderKind::Code), "Code");
    EXPECT_EQ(FolderKindLabel(FolderKind::Blueprints), "Blueprint");
}

} // namespace
} // namespace AE::Editor
