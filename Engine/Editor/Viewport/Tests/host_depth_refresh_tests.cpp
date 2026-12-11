// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "ae/render/host_depth_refresh.h"
#include <gtest/gtest.h>

namespace ae::render {
namespace {

TEST(HostDepthRefresh, MissingOrResizedSnapshotCanPrimeThePbosImmediately) {
    for (std::uint64_t frame = 1; frame <= 32; ++frame) {
        EXPECT_TRUE(ShouldExportHostDepth(false, false, false, frame));
    }
}

TEST(HostDepthRefresh, HeldPointerAloneDoesNotExportDepthOnEveryFrame) {
    int idle = 0, held = 0, moving = 0, dragging = 0;
    for (std::uint64_t frame = 1; frame <= 96; ++frame) {
        idle += ShouldExportHostDepth(true, false, false, frame);
        held += ShouldExportHostDepth(true, false, true, frame);
        moving += ShouldExportHostDepth(true, true, false, frame);
        dragging += ShouldExportHostDepth(true, true, true, frame);
    }
    EXPECT_EQ(idle, 3);
    EXPECT_EQ(held, 12);
    EXPECT_EQ(moving, 12);
    EXPECT_EQ(dragging, 12);
}
} // namespace
} // namespace ae::render
