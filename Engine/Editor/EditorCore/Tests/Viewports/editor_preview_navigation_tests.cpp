// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <gtest/gtest.h>

#include "editor_preview_navigation.h"

namespace AE::Editor {
namespace {

using Button = EditorViewportInput::Button;
constexpr auto kLeft = EditorViewportInput::Index(Button::Left);
constexpr auto kMiddle = EditorViewportInput::Index(Button::Middle);
const Math::Vector2 kViewSize{300.0F, 200.0F};

EditorViewportInput PressInside() {
    EditorViewportInput input;
    input.hovered = true;
    input.imageOrigin = {20.0F, 40.0F};
    input.mousePos = input.pressPos[kLeft] = {80.0F, 90.0F};
    input.down[kLeft] = input.clicked[kLeft] = true;
    input.mouseDelta = {80.0F, 90.0F};
    return input;
}

TEST(PreviewOrbitInputTest, MouseDragRequiresAPressInsideAndDoesNotUseTheWarp) {
    PreviewOrbitInput orbit;
    auto input = PressInside();
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    input.clicked[kLeft] = false;
    input.dragDistance[kLeft] = 10.0F;
    input.mousePos = {90.0F, 85.0F};
    const auto first = orbit.Update(input, kViewSize);
    ASSERT_TRUE(first);
    EXPECT_FLOAT_EQ(first->x, 10.0F);
    EXPECT_FLOAT_EQ(first->y, -5.0F);
    input.mouseDelta = {4.0F, 2.0F};
    const auto next = orbit.Update(input, kViewSize);
    ASSERT_TRUE(next);
    EXPECT_FLOAT_EQ(next->x, 4.0F);
    EXPECT_FLOAT_EQ(next->y, 2.0F);
}

TEST(PreviewOrbitInputTest, TouchSlopAndOrbitSpeedUseLogicalPixels) {
    PreviewOrbitInput orbit;
    auto input = PressInside();
    input.touchNavigation = true;
    input.dpiScale = 2.0F;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    input.clicked[kLeft] = false;
    input.mousePos.x += 10.0F;
    input.dragDistance[kLeft] = 10.0F;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    input.mousePos.x += 6.0F;
    input.dragDistance[kLeft] = 16.0F;
    const auto delta = orbit.Update(input, kViewSize);
    ASSERT_TRUE(delta);
    EXPECT_FLOAT_EQ(delta->x, 8.0F);
}

TEST(PreviewOrbitInputTest, TwoFingerPinchDoesNotOrbitOrModifyTheZoomNotches) {
    PreviewOrbitInput orbit;
    auto input = PressInside();
    input.touchNavigation = true;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    input.clicked[kLeft] = false;
    input.mousePos.x += 8.0F;
    input.dragDistance[kLeft] = 8.0F;
    ASSERT_TRUE(orbit.Update(input, kViewSize));
    input.down[kLeft] = false;
    input.down[kMiddle] = true;
    input.mouseDelta.x = 60.0F;
    input.wheel = 0.7F;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    EXPECT_FLOAT_EQ(input.wheel, 0.7F);
    input.down[kMiddle] = false;
    input.down[kLeft] = true;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
}

TEST(PreviewOrbitInputTest, AnOutsidePressAndLeavingThePreviewCannotStealAnotherControlsDrag) {
    PreviewOrbitInput orbit;
    auto input = PressInside();
    input.pressPos[kLeft].x = 0.0F;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    input.clicked[kLeft] = false;
    input.dragDistance[kLeft] = 40.0F;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    input = PressInside();
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    input.clicked[kLeft] = false;
    input.dragDistance[kLeft] = 20.0F;
    input.hovered = false;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
    input.hovered = true;
    EXPECT_FALSE(orbit.Update(input, kViewSize));
}

} // namespace
} // namespace AE::Editor
