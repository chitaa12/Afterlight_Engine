// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include "prism/Widget.h"

namespace AE::Editor {

/// A toolbar button for touch screens that opens the floating Controls panel: Undo, Redo, the
/// Ctrl/Shift/Alt latches, Delete, Duplicate, Save, Copy and Paste - the keys a phone has no keyboard
/// for. Always available on Android, even with an external input device. Null on desktop.
[[nodiscard]] prism::Ref<prism::Widget> MakeTouchControlsButton();

} // namespace AE::Editor
