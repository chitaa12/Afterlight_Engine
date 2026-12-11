// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "../Modules/Library/Internal/posedrive_clip_checks.h"

#include <array>
#include <gtest/gtest.h>

namespace AE::PoseDrive::Tests {
namespace {

TEST(PoseDriveClipChecks, SelectAllUsesOnlyVisibleIdsAndDoesNotCarryPriorChecks) {
    ClipChecks checks;
    const std::array<std::uint64_t, 2> visible{42, 17};
    EXPECT_FALSE(checks.IsActive());
    EXPECT_FALSE(checks.All({}));
    checks.Toggle(99);
    checks.SetVisible(visible, true);
    EXPECT_TRUE(checks.IsActive());
    EXPECT_TRUE(checks.All(visible));
    EXPECT_FALSE(checks.Contains(99));
    checks.Toggle(17);
    EXPECT_TRUE(checks.Contains(42));
    EXPECT_FALSE(checks.Contains(17));
    EXPECT_FALSE(checks.All(visible));
}

TEST(PoseDriveClipChecks, FilteringKeepsOnlyVisibleChecksAndNeverRechecksAHiddenClip) {
    ClipChecks checks;
    const std::array<std::uint64_t, 3> initial{8, 13, 21};
    const std::array<std::uint64_t, 1> filtered{13};
    checks.SetVisible(initial, true);
    checks.RetainVisible(filtered);
    EXPECT_TRUE(checks.All(filtered));
    checks.RetainVisible(initial);
    EXPECT_FALSE(checks.Contains(8));
    EXPECT_FALSE(checks.Contains(21));
    EXPECT_TRUE(checks.Contains(13));
}

TEST(PoseDriveClipChecks, UncheckingDoesNotFallThroughToFocusUntilTheUserPicksARow) {
    ClipChecks checks;
    const std::array<std::uint64_t, 1> visible{21};
    checks.Toggle(21);
    checks.UseFocusIfEmpty();
    EXPECT_TRUE(checks.IsActive());
    checks.Toggle(21);
    EXPECT_TRUE(checks.IsActive());
    EXPECT_FALSE(checks.Contains(21));
    checks.UseFocusIfEmpty();
    EXPECT_FALSE(checks.IsActive());
    checks.SetVisible(visible, true);
    checks.SetVisible(visible, false);
    EXPECT_TRUE(checks.IsActive());
    EXPECT_FALSE(checks.All(visible));
}

} // namespace
} // namespace AE::PoseDrive::Tests
