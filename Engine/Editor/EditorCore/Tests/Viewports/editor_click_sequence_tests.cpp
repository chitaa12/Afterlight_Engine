// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include <gtest/gtest.h>

#include <memory>

#include "../../Internal/shell/editor_click_sequence.h"

namespace AE::Editor {
namespace {

constexpr int Left = 0;
constexpr int Right = 1;
constexpr float PairSlop = 12.0F;
constexpr float DragSlop = 6.0F;

TEST(EditorClickSequence, IntentionalDoubleClickAndTripleTextSelection) {
    auto tile = std::make_shared<int>(1);
    EditorClickSequence seq;
    EXPECT_EQ(seq.Press(Left, 1.0, 50, 50, tile, PairSlop), 1);
    EXPECT_EQ(seq.Release(Left, 52, 50, tile, DragSlop), 1);
    EXPECT_EQ(seq.Press(Left, 1.2, 61, 50, tile, PairSlop), 2);
    EXPECT_EQ(seq.Release(Left, 61, 50, tile, DragSlop), 2);
    EXPECT_EQ(seq.Press(Left, 1.4, 61, 50, tile, PairSlop), 3);
    EXPECT_EQ(seq.Release(Left, 61, 50, tile, DragSlop), 3);
}

TEST(EditorClickSequence, FastDragThenSingleTapDoesNotOpen) {
    auto tile = std::make_shared<int>(1);
    EditorClickSequence seq;
    EXPECT_EQ(seq.Press(Left, 1.0, 50, 50, tile, PairSlop), 1);
    seq.Move(73, 50, DragSlop);
    seq.Move(50, 50, DragSlop); // returning to the origin does not make a drag a click
    EXPECT_EQ(seq.Release(Left, 50, 50, tile, DragSlop), 0);
    EXPECT_EQ(seq.Press(Left, 1.155, 50, 50, tile, PairSlop), 1);
    EXPECT_EQ(seq.Release(Left, 50, 50, tile, DragSlop), 1);
}

TEST(EditorClickSequence, SecondPressMayStillBecomeADrag) {
    auto tile = std::make_shared<int>(1);
    EditorClickSequence seq;
    EXPECT_EQ(seq.Press(Left, 1.0, 50, 50, tile, PairSlop), 1);
    EXPECT_EQ(seq.Release(Left, 50, 50, tile, DragSlop), 1);
    EXPECT_EQ(seq.Press(Left, 1.2, 50, 50, tile, PairSlop), 2);
    EXPECT_EQ(seq.Release(Left, 58, 50, tile, DragSlop), 0); // no intervening motion callback
    EXPECT_EQ(seq.Press(Left, 1.3, 50, 50, tile, PairSlop), 1);
}

TEST(EditorClickSequence, ButtonAndExactWidgetTargetMustMatch) {
    auto a = std::make_shared<int>(1);
    auto b = std::make_shared<int>(2);
    EditorClickSequence seq;
    EXPECT_EQ(seq.Press(Right, 1.0, 50, 50, a, PairSlop), 1);
    EXPECT_EQ(seq.Release(Right, 50, 50, a, DragSlop), 1);
    EXPECT_EQ(seq.Press(Left, 1.1, 50, 50, a, PairSlop), 1);
    EXPECT_EQ(seq.Release(Left, 50, 50, a, DragSlop), 1);
    EXPECT_EQ(seq.Press(Left, 1.2, 50, 50, b, PairSlop), 1);
    EXPECT_EQ(seq.Release(Left, 50, 50, a, DragSlop), 0);
}

TEST(EditorClickSequence, CancelledTouchAndDestroyedTargetsDoNotArmNextClick) {
    auto tile = std::make_shared<int>(1);
    EditorClickSequence seq;
    EXPECT_EQ(seq.Press(Left, 1.0, 50, 50, tile, PairSlop), 1);
    seq.Cancel();
    EXPECT_EQ(seq.Release(Left, 50, 50, tile, DragSlop), 0);
    EXPECT_EQ(seq.Press(Left, 1.1, 50, 50, tile, PairSlop), 1);
    EXPECT_EQ(seq.Release(Left, 50, 50, tile, DragSlop), 1);
    tile.reset();
    auto newTile = std::make_shared<int>(1);
    EXPECT_EQ(seq.Press(Left, 1.2, 50, 50, newTile, PairSlop), 1);
}

TEST(EditorClickSequence, SlowClicksAndNewPressWithoutReleaseStartFresh) {
    auto tile = std::make_shared<int>(1);
    EditorClickSequence seq;
    EXPECT_EQ(seq.Press(Left, 1.0, 50, 50, tile, PairSlop), 1);
    EXPECT_EQ(seq.Release(Left, 50, 50, tile, DragSlop), 1);
    EXPECT_EQ(seq.Press(Left, 1.65, 50, 50, tile, PairSlop), 1);
    EXPECT_EQ(seq.Press(Left, 1.75, 50, 50, tile, PairSlop), 1);
}

} // namespace
} // namespace AE::Editor
