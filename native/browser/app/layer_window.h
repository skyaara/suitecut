// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace suitecut {
// A windowed page shown in another process through a remote Core Animation
// layer (macOS). The page is a CEF windowed (Alloy) browser in a borderless
// window of its own that is never ordered in. Chromium's GPU process
// publishes the page's layers in a remote CAContext and puts a CALayerHost
// for it under RenderWidgetHostViewCocoa. The engine wraps that host in a
// CAContext of its own and gives the embedding app that context's id: the
// app shows it with a CALayerHost, and no frame crosses a process boundary.
//
// The engine's context id stays the same for the view's life: when
// Chromium's context changes (a cross-site navigation, a GPU process crash,
// the page shown again after hiding), the inner host is retargeted.
// Revoke() blanks the inner host and drops the context, so the id the app
// was given shows nothing from then on.
//
// The window's frame is kept on the app's view (`screen` below): the page
// renders at that screen's backing scale, and the native menus a windowed
// page opens (a <select>'s, a date picker's) appear over the app's view.
// The window stays ordered out: a window ordered back somewhere and moved
// came up blank after a cross-site navigation.
//
// Input a windowed page needs as native events (CEF's SendKeyEvent and
// SendMouseWheelEvent reach nothing in a window that isn't key) goes in
// through Key, Wheel, InsertText and the IME calls; pointer events work
// through CEF's own calls.
//
// Main thread only. Every call is harmless before the browser's view exists.
class LayerWindow {
 public:
  // A rectangle in global screen points, Cocoa's: the origin is the bottom
  // left of the primary display and y grows upward, as
  // -[NSWindow convertRectToScreen:] gives.
  struct Rect {
    double x = 0, y = 0, width = 0, height = 0;
  };
  // A key as the engine describes it (DOM key, code, text) and the
  // DevTools modifier bits: 1 Alt, 2 Control, 4 Meta, 8 Shift.
  struct Key {
    bool down = true;
    std::string key, code, text, unmodified_text;
    int modifiers = 0;
    bool repeat = false;
  };
  // A wheel event at a CSS point of the view, with DOM deltas in pixels
  // (positive down and right) and a trackpad's gesture phases.
  struct Wheel {
    double x = 0, y = 0, delta_x = 0, delta_y = 0;
    bool precise = false;
    std::string phase, momentum;  // as input.wheel names them; empty for none
    int modifiers = 0;
  };

  // A window |width| x |height| points, ordered out. Switches the process
  // from the Prohibited activation policy to Accessory, which may own
  // windows (it stays out of the Dock and the app switcher).
  static std::unique_ptr<LayerWindow> Create(int width, int height);
  ~LayerWindow();
  LayerWindow(const LayerWindow&) = delete;
  LayerWindow& operator=(const LayerWindow&) = delete;

  // The NSView to give CefWindowInfo::SetAsChild.
  void* ContentView() const;

  // Makes the engine's context (if there is none) and returns its id.
  uint32_t Publish();
  // Blanks the inner host and drops the context: the id shows nothing.
  void Revoke();
  bool Published() const;

  // Puts the window's frame on |screen|, the app view's rectangle, and the
  // page's view and the inner host at its size. Returns the backing scale
  // of the screen it lies on.
  double Place(const Rect& screen);
  double Scale() const;
  int Width() const;
  int Height() const;

  // Whether the app shows the page: while it does, the inner host shows
  // Chromium's context and the window says it is key, so the page has focus.
  // Otherwise the inner host is blank and the page loses focus.
  void SetShown(bool shown);
  bool Shown() const;
  // Whether the page draws: its view hidden stops drawing and
  // requestAnimationFrame, as for a background tab. A view shown again gets
  // a new context from Chromium, which the inner host follows.
  void SetDrawing(bool drawing);

  // Looks for Chromium's current context now, instead of at the next poll.
  void Retarget();
  // Chromium's context the inner host shows, or 0.
  uint32_t ChromiumContext() const;

  // Input. Each returns false when the page has no view to take it yet.
  bool SendKey(const Key& key);
  bool SendWheel(const Wheel& wheel);
  bool InsertText(const std::string& text);
  // An IME composition: |selection| within it and the |replacement| range
  // of the field's text, [start, end] in UTF-16 code units; -1 for none.
  bool SetComposition(const std::string& text, int selection_start, int selection_end,
                      int replacement_start, int replacement_end);
  bool CommitComposition(const std::string& text, int replacement_start, int replacement_end);
  bool CancelComposition();

  // Diagnostics: the window's frame, scale, key claim and contexts as JSON.
  std::string Describe() const;

  // Called once as the window goes (the page's Source is going).
  void OnDestroy(std::function<void()> gone);

  struct Impl;

 private:
  explicit LayerWindow(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

// The macOS virtual key code for a DOM `code` ("KeyA", "ArrowLeft"), or -1.
int MacKeyCode(const std::string& code);
}  // namespace suitecut
