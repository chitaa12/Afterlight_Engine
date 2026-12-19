// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "Support/test_scratch.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include <gtest/gtest.h>

namespace {

/// The plugin's own code - the runtime core and the library - is built the way an outside plugin is, and may include
/// its own headers, the plugin SDK's `ae_*` headers, the standard library and nlohmann/json. AEBT compiles it against
/// those include paths alone; this keeps a header that happens to be found some other way out of it.
TEST(PoseDriveApiBoundary, ThePluginsOwnCodeIncludesNothingOfTheEngine) {
    const std::filesystem::path modules = AE::Tests::RepositoryRoot() / "Engine/Plugins/Animation/PoseDrive" / "Modules";
    std::set<std::string> own;
    for (const char* module : {"Runtime", "Library"}) {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(modules / module)) {
            if (entry.is_regular_file()) {
                own.insert(entry.path().filename().string());
            }
        }
    }
    std::size_t checked = 0U;
    for (const char* module : {"Runtime", "Library"}) {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(modules / module)) {
            const std::string extension = entry.path().extension().string();
            if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".h")) {
                continue;
            }
            ++checked;
            std::ifstream in(entry.path());
            std::string line;
            while (std::getline(in, line)) {
                const std::size_t hash = line.find("#include ");
                if (hash == std::string::npos) {
                    continue;
                }
                const char open = line[hash + 9U];
                const std::size_t start = hash + 10U;
                const std::string name = line.substr(start, line.find(open == '<' ? '>' : '"', start) - start);
                const bool sdk = name.rfind("ae_", 0U) == 0U;
                const bool standard = open == '<' && name.find('.') == std::string::npos;
                const bool json = name == "nlohmann/json.hpp";
                EXPECT_TRUE(own.contains(name) || sdk || standard || json)
                    << entry.path().filename().string() << " includes " << name << ", which is not the plugin's own or the SDK's";
            }
        }
    }
    EXPECT_GT(checked, 0U);
}

} // namespace
