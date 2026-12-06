// SPDX-License-Identifier: MIT
#pragma once

#include <functional>
#include <string>

namespace suitecut {
// Pops up a native menu over |view| (an NSView*) at (x, y), in the view's
// top-left points, and calls |done| with the chosen item's id, or -1 when
// the menu was dismissed. |items| is the JSON list the host's menu events
// carry (page/host_menus.cc): command, check, radio, separator and submenu
// items with id, label, enabled and checked.
//
// A layer page's context menu (no host menus) uses it in place of CEF's menu
// runner, which opens the menu at the system's pointer rather than at the
// press the app forwarded, and adds the system's Services to it.
//
// Main thread; returns at once and shows the menu from the run loop.
void PopUpNativeMenu(void* view, const std::string& items, double x, double y,
                     std::function<void(int chosen)> done);

// Calls |take| with the NSView* each <select> menu Chromium is about to run
// opens over, and a function to decide whether the menu shows. When |take|
// returns false the menu runs as usual. When it returns true the menu waits,
// running the application's tasks, until the decision (at most a second):
// shown, or not shown at all, which Chromium sees as a dismissal. Installed
// once; later calls are ignored. Main thread.
void InterceptSelectMenus(
    std::function<bool(void* view, std::function<void(bool show)> decide)> take);

// Whether a native menu (PopUpNativeMenu's or a <select>'s) is open over the
// window whose content view is |content_view| (an NSView*).
bool NativeMenuOver(void* content_view);

// Whether |view| is |ancestor| or inside it (both NSView*).
bool ViewIsIn(void* view, void* ancestor);
}  // namespace suitecut
