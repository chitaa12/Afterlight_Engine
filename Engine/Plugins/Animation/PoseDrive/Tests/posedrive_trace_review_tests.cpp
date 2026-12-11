// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "../Modules/Library/Internal/posedrive_trace_review.h"
#include <gtest/gtest.h>

namespace AE::PoseDrive {

TEST(PoseDriveTraceReview, EmptyAndArmedCapturesHaveNothingToInspectOrOverwrite) {
    for (const bool pathMode : {true, false}) {
        const auto layout = TraceReviewLayout::For(false, false, true, pathMode);
        EXPECT_FALSE(layout.HasHistory());
        EXPECT_FALSE(layout.CostsVisible());
        EXPECT_FALSE(layout.paths);
        EXPECT_FALSE(layout.replay);
    }
}

TEST(PoseDriveTraceReview, PoseOnlyAndDecisionOnlyCapturesRemainReviewableAndProtectedIndependently) {
    const auto pose = TraceReviewLayout::For(false, true, true, true);
    EXPECT_TRUE(pose.HasHistory());
    EXPECT_TRUE(pose.replay);
    EXPECT_FALSE(pose.decisions);
    EXPECT_FALSE(pose.paths);
    const auto decision = TraceReviewLayout::For(true, false, true, false);
    EXPECT_TRUE(decision.HasHistory());
    EXPECT_FALSE(decision.replay);
    EXPECT_TRUE(decision.CostsVisible());
}

TEST(PoseDriveTraceReview, PathComparisonAndScoreTablesDoNotFightForTheSameSpace) {
    const auto paths = TraceReviewLayout::For(true, true, true, true);
    EXPECT_TRUE(paths.paths);
    EXPECT_FALSE(paths.CostsVisible());
    EXPECT_TRUE(paths.replay);
    const auto fallback = TraceReviewLayout::For(true, true, false, true);
    EXPECT_FALSE(fallback.paths);
    EXPECT_TRUE(fallback.CostsVisible());
}

TEST(PoseDriveTraceReview, APreviousTakeOrMultipleChoicesNeverAutoSelectsAnotherSource) {
    EXPECT_EQ(1, TraceSourceSelection(0, 1, false));
    EXPECT_EQ(0, TraceSourceSelection(0, 0, false));
    EXPECT_EQ(0, TraceSourceSelection(0, 2, false));
    EXPECT_EQ(0, TraceSourceSelection(0, 1, true));
    EXPECT_EQ(2, TraceSourceSelection(2, 2, true));
}

} // namespace AE::PoseDrive
