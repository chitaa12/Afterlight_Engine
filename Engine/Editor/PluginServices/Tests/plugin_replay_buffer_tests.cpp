// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include <gtest/gtest.h>
#include "../Internal/plugin_replay_buffer.h"

#include <limits>

namespace AE::PluginServices {
namespace {

struct Sample {
    std::uint64_t renderedFrame;
    double seconds;
    int pose;
};
using Buffer = ReplayBuffer<Sample>;

TEST(PluginReplayBuffer, RefusesDuplicateFramesAndRewindReadsFrozenValue) {
    Buffer buffer;
    ASSERT_TRUE(buffer.Push({42, 0.0, 10}, sizeof(Sample)));
    EXPECT_FALSE(buffer.Push({42, 0.1, 99}, sizeof(Sample)));
    EXPECT_FALSE(buffer.Push({43, std::numeric_limits<double>::quiet_NaN(), 99}, sizeof(Sample)));
    EXPECT_FALSE(buffer.Push({43, -0.1, 99}, sizeof(Sample)));
    ASSERT_TRUE(buffer.Push({43, 0.1, 20}, sizeof(Sample)));
    std::uint64_t ordinal = 0;
    const auto* past = buffer.Find(1, ordinal);
    ASSERT_NE(past, nullptr);
    EXPECT_EQ(past->pose, 10);
    EXPECT_EQ(ordinal, 1U);
    const auto* latest = buffer.Find(0, ordinal);
    ASSERT_NE(latest, nullptr);
    EXPECT_EQ(latest->renderedFrame, 43U);
    EXPECT_EQ(latest->pose, 20);
    EXPECT_EQ(ordinal, 2U);
}

TEST(PluginReplayBuffer, EvictsByTimeAndPreservesOriginalOrdinals) {
    Buffer buffer;
    ASSERT_TRUE(buffer.Push({100, 0.0, 1}, 64));
    ASSERT_TRUE(buffer.Push({101, 5.0, 2}, 64));
    ASSERT_TRUE(buffer.Push({102, 10.25, 3}, 64));
    EXPECT_EQ(buffer.Oldest(), 2U);
    EXPECT_EQ(buffer.Newest(), 3U);
    std::uint64_t ordinal = 0;
    const auto* frame = buffer.Find(1, ordinal);
    ASSERT_NE(frame, nullptr);
    EXPECT_EQ(frame->renderedFrame, 101U);
    EXPECT_EQ(ordinal, 2U);
}

TEST(PluginReplayBuffer, BytesAndFrameCountStayBoundedAtHighRates) {
    Buffer buffer;
    EXPECT_FALSE(buffer.Push({1, 0.0, 0}, Buffer::kBytes + 1U));
    ASSERT_TRUE(buffer.Push({1, 0.0, 1}, Buffer::kBytes / 2U + 1U));
    ASSERT_TRUE(buffer.Push({2, 0.01, 2}, Buffer::kBytes / 2U + 1U));
    EXPECT_EQ(buffer.Oldest(), 2U);
    for (std::size_t i = 0; i < Buffer::kMaximumFrames + 4U; ++i) {
        ASSERT_TRUE(buffer.Push({3U + i, 0.02 + 0.001 * i, 3}, 1U));
    }
    EXPECT_EQ(buffer.Newest() - buffer.Oldest() + 1U, Buffer::kMaximumFrames);
}

} // namespace
} // namespace AE::PluginServices
