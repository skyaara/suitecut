// SPDX-License-Identifier: MIT
// A windowed page an embedding app shows through a remote Core Animation
// layer (app/layer_window.h). The session creates the page with
// `newPage {layer: true}` and drives its view with one command:
//
//   {"command":"layerView","action":"attach","screenRect":{x,y,width,height},
//    "visible"?:bool}            -> {contextId, width, height, scale}
//   {"action":"place","screenRect":{...}}  -> {width, height, scale}
//   {"action":"visible","visible":bool}    -> {}
//   {"action":"detach"}                    -> {}  (revokes the contextId)
//   {"action":"describe"}                  -> the window's state, for tests
//
// screenRect is the app view's rectangle in Cocoa's global screen points.
// The page is drawn while the app shows it, and for the grace after any
// command, like a hidden background tab otherwise (page/visibility.cc).
#include <set>

#include "page/source.h"

#if defined(__APPLE__)
#include "app/native_menu.h"
#endif
namespace suitecut::browser {

#if defined(__APPLE__)
namespace {
// The live layer pages, to find the one a native menu opens in.
std::set<Source*>& LayerPages() {
  static auto* pages = new std::set<Source*>;
  return *pages;
}
}  // namespace

auto Source::LayerPage() const -> bool { return layer_ != nullptr; }

auto Source::UseLayerWindow(CefWindowInfo& window) -> bool {
  if (ChromeWindowMode()) return false;
  layer_ = suitecut::LayerWindow::Create(width_, height_);
  if (!layer_) return false;
  // Out with the window, which goes with this Source: a page whose browser
  // never came (an aborted popup) has no OnBeforeClose.
  LayerPages().insert(this);
  layer_->OnDestroy([this] { LayerPages().erase(this); });
  // Chromium runs a <select>'s menu itself: with host menus, the engine
  // holds it back while it reads the select, then sends the select to the
  // host instead (or lets the menu run, for a select it can't read).
  suitecut::InterceptSelectMenus([](void* view, std::function<void(bool)> decide) {
    for (auto* page : LayerPages()) {
      if (!page->layer_ || !suitecut::ViewIsIn(view, page->layer_->ContentView())) continue;
      if (page->browser_ && !page->closing_page_ && page->HostMenus()) {
        page->LayerSelectMenu(std::move(decide));
        return true;
      }
      // A native menu takes the person's pointer and keyboard: only for
      // their own press, never for an agent's click.
      decide(page->browser_ && !page->closing_page_ && page->LayerPersonOpensMenu());
      return true;
    }
    return false;
  });
  window.SetAsChild(layer_->ContentView(), CefRect(0, 0, width_, height_));
  window.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
  return true;
}

namespace {
bool RectIn(Dict message, suitecut::LayerWindow::Rect& rect) {
  const auto value = message->GetDictionary("screenRect");
  if (!value) return false;
  double numbers[4];
  const char* keys[4] = {"x", "y", "width", "height"};
  for (int i = 0; i < 4; ++i) {
    const auto type = value->GetType(keys[i]);
    if (type != VTYPE_INT && type != VTYPE_DOUBLE) return false;
    numbers[i] = type == VTYPE_INT ? value->GetInt(keys[i]) : value->GetDouble(keys[i]);
    if (!std::isfinite(numbers[i])) return false;
  }
  if (numbers[2] < 1 || numbers[3] < 1) return false;
  rect = {numbers[0], numbers[1], numbers[2], numbers[3]};
  return true;
}
}  // namespace

auto Source::LayerCommand(int id, Dict message) -> void {
  auto reply = [this, id](Dict result) {
    const auto text = result ? Json(result) : std::string("{}");
    writer_.Reply(id, true, "", std::vector<uint8_t>(text.begin(), text.end()));
  };
  if (!layer_) {
    writer_.Reply(id, false, "Native page is not a layer page");
    return;
  }
  const auto action = message->GetString("action").ToString();
  // The page's size and scale follow its window: the app's view.
  auto placed = [this] {
    width_ = layer_->Width();
    height_ = layer_->Height();
    if (!context_settings_ || !context_settings_->device_scale) scale_ = layer_->Scale();
    auto result = CefDictionaryValue::Create();
    result->SetInt("width", width_);
    result->SetInt("height", height_);
    result->SetDouble("scale", layer_->Scale());
    return result;
  };
  // Not shown: the page stops drawing once nothing else needs it, and a
  // native menu it opened (a context menu, a <select>'s) closes: it would
  // stay on screen over a view the app no longer shows.
  auto unshown = [this] {
    LayerCloseMenus();
    layer_shown_ = false;
    layer_->SetShown(false);
    live_until_ = 0;
    CheckLiveness();
  };
  if (action == "attach" || action == "place") {
    suitecut::LayerWindow::Rect rect;
    if (!RectIn(message, rect)) {
      writer_.Reply(id, false, "A layer view's screenRect has x, y, width and height");
      return;
    }
    const auto visible_type = message->GetType("visible");
    if (visible_type != VTYPE_INVALID && visible_type != VTYPE_BOOL) {
      writer_.Reply(id, false, "visible is true or false");
      return;
    }
    if (action == "place" && !layer_attached_) {
      writer_.Reply(id, false, "The page has no layer view");
      return;
    }
    layer_->Place(rect);
    auto result = placed();
    if (action == "attach") {
      const uint32_t context = layer_->Publish();
      if (!context) {
        writer_.Reply(id, false, "Core Animation refused a remote context");
        return;
      }
      layer_attached_ = true;
      // Context ids are 32-bit unsigned: a string keeps them exact.
      result->SetString("contextId", std::to_string(context));
      const bool visible = visible_type != VTYPE_BOOL || message->GetBool("visible");
      if (visible) {
        layer_shown_ = true;
        layer_->SetShown(true);
        KeepLive();
      } else {
        unshown();
      }
    }
    reply(result);
    return;
  }
  if (action == "visible") {
    if (message->GetType("visible") != VTYPE_BOOL) {
      writer_.Reply(id, false, "visible is true or false");
      return;
    }
    if (!layer_attached_) {
      writer_.Reply(id, false, "The page has no layer view");
      return;
    }
    if (message->GetBool("visible")) {
      layer_shown_ = true;
      layer_->SetShown(true);
      KeepLive();
    } else {
      unshown();
    }
    reply(nullptr);
    return;
  }
  if (action == "detach") {
    layer_attached_ = false;
    layer_->Revoke();
    unshown();
    reply(nullptr);
    return;
  }
  if (action == "describe") {
    auto parsed = CefParseJSON(layer_->Describe(), JSON_PARSER_RFC);
    auto result = parsed ? parsed->GetDictionary() : nullptr;
    if (result) {
      result->SetBool("attached", layer_attached_);
      result->SetBool("pageHidden", page_hidden_);
    }
    reply(result);
    return;
  }
  writer_.Reply(id, false, "A layerView action is attach, place, visible, detach or describe");
}

auto Source::LayerInput(std::shared_ptr<InputWork> work, const std::string& method, Dict params)
    -> bool {
  if (!layer_ || !params) return false;
  NoteInput(method, params);
  if (method == "Input.dispatchKeyEvent") {
    suitecut::LayerWindow::Key key;
    key.down = params->GetString("type") != "keyUp";
    key.key = params->GetString("key").ToString();
    key.code = params->GetString("code").ToString();
    key.text = params->GetString("text").ToString();
    key.unmodified_text = params->GetString("unmodifiedText").ToString();
    key.modifiers = params->GetInt("modifiers");
    key.repeat = params->GetBool("autoRepeat");
    return layer_->SendKey(key);
  }
  if (method == "Input.insertText") return layer_->InsertText(params->GetString("text").ToString());
  if (method == "Input.dispatchMouseEvent" && params->GetString("type") == "mouseWheel") {
    suitecut::LayerWindow::Wheel wheel;
    wheel.x = Number(params, "x");
    wheel.y = Number(params, "y");
    wheel.delta_x = Number(params, "deltaX");
    wheel.delta_y = Number(params, "deltaY");
    wheel.precise = params->GetType("precise") == VTYPE_BOOL && params->GetBool("precise");
    wheel.phase = work->message->GetString("phase").ToString();
    wheel.momentum = work->message->GetString("momentum").ToString();
    wheel.modifiers = params->GetInt("modifiers");
    return layer_->SendWheel(wheel);
  }
  return false;
}

auto Source::LayerIme(int id, Dict message) -> bool {
  if (!layer_) return false;
  const auto op = message->GetString("op").ToString();
  auto range = [&](const char* key, int& start, int& end) {
    start = end = -1;
    const auto list = message->GetList(key);
    if (!list || list->GetSize() != 2) return;
    start = list->GetInt(0);
    end = list->GetInt(1);
  };
  int replacement_start, replacement_end, selection_start, selection_end;
  range("replacement", replacement_start, replacement_end);
  range("selection", selection_start, selection_end);
  bool sent = false;
  if (op == "set") {
    if (message->GetType("text") != VTYPE_STRING) {
      Complete(id, false, "An IME composition has text");
      return true;
    }
    sent = layer_->SetComposition(message->GetString("text").ToString(), selection_start,
                                  selection_end, replacement_start, replacement_end);
  } else if (op == "commit") {
    if (message->GetType("text") != VTYPE_STRING) {
      Complete(id, false, "An IME commit has text");
      return true;
    }
    sent = layer_->CommitComposition(message->GetString("text").ToString(), replacement_start,
                                     replacement_end);
  } else if (op == "cancel") {
    sent = layer_->CancelComposition();
  } else {
    // finish: CEF's own call works for a windowed browser too.
    return false;
  }
  Complete(id, sent, sent ? "" : "The page has no view for IME yet");
  return true;
}

auto Source::LayerRetarget() -> void {
  if (layer_) layer_->Retarget();
}

auto Source::LayerPersonOpensMenu() const -> bool {
  const double since = Now() - layer_person_input_ms_;
  return layer_shown_ && since >= 0 && since < 1500;
}

auto Source::LayerCloseMenus() -> void {
  // AppKit tracks one native menu at a time; close it only if it is this
  // page's, not another tab's the person is using.
  if (layer_ && suitecut::NativeMenuOver(layer_->ContentView()))
    if (auto& cancel = ContextMenus::Get().cancel) cancel([] {});
}

auto Source::LayerClosed() -> void {
  LayerPages().erase(this);
  layer_attached_ = layer_shown_ = false;
  layer_.reset();
}
#else
auto Source::LayerPage() const -> bool { return false; }
auto Source::UseLayerWindow(CefWindowInfo&) -> bool { return false; }
auto Source::LayerCommand(int id, Dict) -> void {
  writer_.Reply(id, false, "Native layer views exist only on macOS");
}
auto Source::LayerInput(std::shared_ptr<InputWork>, const std::string&, Dict) -> bool {
  return false;
}
auto Source::LayerIme(int, Dict) -> bool { return false; }
auto Source::LayerPersonOpensMenu() const -> bool { return false; }
auto Source::LayerRetarget() -> void {}
auto Source::LayerCloseMenus() -> void {}
auto Source::LayerClosed() -> void {}
#endif

}  // namespace suitecut::browser
