// SPDX-License-Identifier: MIT
// Find in page, and the page's menus for a window that shows them natively.
//
// A host that takes menus (host command "menus") gets the page's context menu
// and its <select> popups as "menu" host events with their items, instead of
// nothing (context menus) or a popup drawn into the frame (selects), and
// answers with host command "menu". Find results come as "find" host events.
// All of it is host events only: --suitecut-host-events=1.
#include <algorithm>
#include <cmath>
#include <utility>

#include "page/source.h"

#if defined(__APPLE__)
#include "app/native_menu.h"
#endif

namespace suitecut::browser {
namespace {
// CEF's labels mark their mnemonic with '&' and write a literal one as "&&".
std::string Label(const CefString& text) {
  const auto in = text.ToString();
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '&') {
      if (i + 1 < in.size() && in[i + 1] == '&') out += '&', ++i;
      continue;
    }
    out += in[i];
  }
  return out;
}

CefRefPtr<CefListValue> Items(CefRefPtr<CefMenuModel> model, int depth = 0) {
  auto items = CefListValue::Create();
  size_t at = 0;
  for (size_t i = 0; i < model->GetCount(); ++i) {
    if (!model->IsVisibleAt(i)) continue;
    auto item = CefDictionaryValue::Create();
    switch (model->GetTypeAt(i)) {
      case MENUITEMTYPE_SEPARATOR:
        item->SetString("type", "separator");
        break;
      case MENUITEMTYPE_CHECK:
        item->SetString("type", "check");
        break;
      case MENUITEMTYPE_RADIO:
        item->SetString("type", "radio");
        item->SetInt("group", model->GetGroupIdAt(i));
        break;
      case MENUITEMTYPE_SUBMENU:
        item->SetString("type", "submenu");
        break;
      default:
        item->SetString("type", "command");
    }
    if (model->GetTypeAt(i) != MENUITEMTYPE_SEPARATOR) {
      item->SetInt("id", model->GetCommandIdAt(i));
      item->SetString("label", Label(model->GetLabelAt(i)));
      item->SetBool("enabled", model->IsEnabledAt(i));
      if (model->GetTypeAt(i) == MENUITEMTYPE_CHECK || model->GetTypeAt(i) == MENUITEMTYPE_RADIO)
        item->SetBool("checked", model->IsCheckedAt(i));
      if (model->GetTypeAt(i) == MENUITEMTYPE_SUBMENU && depth < 8)
        if (auto sub = model->GetSubMenuAt(i)) item->SetList("items", Items(sub, depth + 1));
    }
    items->SetDictionary(at++, item);
  }
  return items;
}

const char* MediaName(CefContextMenuParams::MediaType type) {
  switch (type) {
    case CM_MEDIATYPE_IMAGE:
      return "image";
    case CM_MEDIATYPE_VIDEO:
      return "video";
    case CM_MEDIATYPE_AUDIO:
      return "audio";
    case CM_MEDIATYPE_CANVAS:
      return "canvas";
    case CM_MEDIATYPE_FILE:
      return "file";
    case CM_MEDIATYPE_PLUGIN:
      return "plugin";
    default:
      return "";
  }
}

// The focused <select> of the page or a same-origin frame in it, as the
// popup Chromium just opened for it shows it. Cross-origin frames are not
// read ({crossOrigin: true}): their popup is drawn into the frame.
constexpr char kReadSelect[] = R"JS((() => {
  let d = document, e = d.activeElement, x = 0, y = 0;
  while (e && (e.localName === 'iframe' || e.localName === 'frame')) {
    let inner = null;
    try { inner = e.contentDocument; } catch (_) {}
    if (!inner) return {crossOrigin: true};
    const r = e.getBoundingClientRect();
    x += r.left + e.clientLeft; y += r.top + e.clientTop;
    d = inner; e = d.activeElement;
  }
  if (!e || e.localName !== 'select' || e.multiple || e.size > 1) return null;
  const items = [];
  let group = null;
  for (const o of e.options) {
    const g = o.parentElement && o.parentElement.localName === 'optgroup' ? o.parentElement : null;
    if (g !== group) { group = g; if (g) items.push({type: 'header', label: g.label}); }
    if (o.hidden) continue;
    items.push({type: 'command', id: o.index, label: o.label || o.text,
                enabled: !(o.disabled || (g && g.disabled)), checked: o.selected});
  }
  const r = e.getBoundingClientRect();
  return {items, count: e.options.length, x: x + r.left, y: y + r.top,
          width: r.width, height: r.height};
})())JS";

// Picks option |i| of the focused select read above, as choosing it in the
// popup does: input and change, only when the choice changes.
std::string ChooseSelect(int index, int count) {
  return R"JS(((i, n) => {
  let d = document, e = d.activeElement;
  while (e && (e.localName === 'iframe' || e.localName === 'frame')) {
    let inner = null;
    try { inner = e.contentDocument; } catch (_) {}
    if (!inner) return false;
    d = inner; e = d.activeElement;
  }
  if (!e || e.localName !== 'select' || e.options.length !== n || i < 0 || i >= n) return false;
  if (e.selectedIndex !== i) {
    e.selectedIndex = i;
    e.dispatchEvent(new Event('input', {bubbles: true, composed: true}));
    e.dispatchEvent(new Event('change', {bubbles: true}));
  }
  return true;
}))JS" + std::string("(") +
         std::to_string(index) + "," + std::to_string(count) + ")";
}

CefRefPtr<CefDictionaryValue> Evaluated(bool ok, const std::string& json) {
  if (!ok) return nullptr;
  const auto value = CefParseJSON(json, JSON_PARSER_RFC);
  const auto reply = value ? value->GetDictionary() : nullptr;
  if (!reply || reply->HasKey("exceptionDetails") || reply->GetType("result") != VTYPE_DICTIONARY)
    return nullptr;
  // An owned copy: the parsed value's dictionaries go with it.
  return reply->GetDictionary("result")->Copy(false);
}
}  // namespace

auto Source::HostMenus() const -> bool {
  return host_menus_ && HostEventsEnabled() && !ChromeWindowMode();
}

// {"command":"host","action":"find","op":"start"|"next"|"previous"|"stop",...}
auto Source::FindCommand(int id, Dict message) -> void {
  auto host = browser_->GetHost();
  const auto op = message->GetString("op").ToString();
  if (op == "start") {
    if (message->GetType("text") != VTYPE_STRING || message->GetString("text").empty()) {
      Complete(id, false, "Find has text");
      return;
    }
    // A new search replaces the last; Chromium highlights every match and,
    // as Chrome's find bar, selects the first one in the direction asked.
    // CEF's findNext is Chromium's find_match (select a match); a new text or
    // case starts a new search either way.
    if (!find_text_.empty()) host->StopFinding(false);
    find_floor_ = find_last_ + 1;
    find_text_ = message->GetString("text").ToString();
    find_case_ = message->GetType("matchCase") == VTYPE_BOOL && message->GetBool("matchCase");
    const bool forward = message->GetType("forward") != VTYPE_BOOL || message->GetBool("forward");
    host->Find(find_text_, forward, find_case_, true);
  } else if (op == "next" || op == "previous") {
    if (find_text_.empty()) {
      Complete(id, false, "Nothing is being found: start first");
      return;
    }
    host->Find(find_text_, op == "next", find_case_, true);
  } else if (op == "stop") {
    // As Chrome's find bar closes: the active match stays selected unless
    // the host clears it.
    host->StopFinding(message->GetType("clear") == VTYPE_BOOL && message->GetBool("clear"));
    find_text_.clear();
  } else {
    Complete(id, false, "A find op is start, next, previous or stop");
    return;
  }
  Complete(id, true);
}

auto Source::OnFindResult(CefRefPtr<CefBrowser> browser, int identifier, int count,
                          const CefRect& selection, int active, bool final_update) -> void {
  if (auto tab = AdoptedTab(browser))
    return tab->OnFindResult(browser, identifier, count, selection, active, final_update);
  find_last_ = std::max(find_last_, identifier);
  if (find_text_.empty() || identifier < find_floor_) return;  // stopped or replaced since
  auto fields = CefDictionaryValue::Create();
  fields->SetString("text", find_text_);
  fields->SetInt("matches", count);
  fields->SetInt("active", active);
  fields->SetBool("final", final_update);
  auto rect = CefListValue::Create();
  rect->SetInt(0, selection.x);
  rect->SetInt(1, selection.y);
  rect->SetInt(2, selection.width);
  rect->SetInt(3, selection.height);
  fields->SetList("rect", rect);
  HostEvent("find", fields);
}

auto Source::CloseMenu(const char* reason) -> void {
  if (!open_menu_) return;
  if (menu_callback_) menu_callback_->Cancel();
  menu_callback_ = nullptr;
  auto fields = CefDictionaryValue::Create();
  fields->SetInt("menu", open_menu_);
  fields->SetString("state", "closed");
  fields->SetString("reason", reason);
  open_menu_ = 0;
  select_options_ = 0;
  HostEvent("menu", fields);
}

auto Source::RunContextMenu(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                            CefRefPtr<CefContextMenuParams> params, CefRefPtr<CefMenuModel> model,
                            CefRefPtr<CefRunContextMenuCallback> callback) -> bool {
  if (auto tab = AdoptedTab(browser))
    return tab->RunContextMenu(browser, frame, params, model, callback);
#if defined(__APPLE__)
  // A layer page without host menus: the engine's own native menu, at the
  // press over the app's view (CEF's runner would open it at the system's
  // pointer, which an app forwarding input needn't have moved there).
  if (layer_ && !HostMenus()) {
    // Not for an agent's right click: the menu would take the person's
    // pointer and keyboard from whatever they are doing.
    if (closing_page_ || !LayerPersonOpensMenu()) {
      callback->Cancel();
      return true;
    }
    auto value = CefValue::Create();
    value->SetList(Items(model));
    suitecut::PopUpNativeMenu(layer_->ContentView(), CefWriteJSON(value, JSON_WRITER_DEFAULT),
                              params->GetXCoord(), params->GetYCoord(), [callback](int chosen) {
                                if (chosen >= 0)
                                  callback->Continue(chosen, EVENTFLAG_NONE);
                                else
                                  callback->Cancel();
                              });
    return true;
  }
#endif
  if (!HostMenus() || closing_page_) return false;
  CloseMenu("replaced");
  open_menu_ = ++menu_sequence_;
  menu_callback_ = callback;
  auto fields = CefDictionaryValue::Create();
  fields->SetInt("menu", open_menu_);
  fields->SetString("state", "opened");
  fields->SetString("kind", "context");
  fields->SetInt("x", params->GetXCoord());
  fields->SetInt("y", params->GetYCoord());
  fields->SetList("items", Items(model));
  // What was under the pointer, for items the host adds itself (open a
  // link in a new tab, copy an image, look up the selection).
  auto context = CefDictionaryValue::Create();
  const auto put = [&](const char* key, const CefString& value) {
    if (!value.empty()) context->SetString(key, value);
  };
  put("link", params->GetLinkUrl());
  put("source", params->GetSourceUrl());
  put("title", params->GetTitleText());
  put("page", params->GetPageUrl());
  put("frame", params->GetFrameUrl());
  put("selection", params->GetSelectionText());
  put("misspelled", params->GetMisspelledWord());
  if (const auto media = MediaName(params->GetMediaType()); *media)
    context->SetString("media", media);
  context->SetBool("editable", params->IsEditable());
  fields->SetDictionary("context", context);
  HostEvent("menu", fields);
  return true;
}

// The popup Chromium opened for a <select>: read its options, close the
// popup, and send them as a menu. A popup that is not a readable select is
// drawn into the frame.
auto Source::SelectPopupOpened() -> void {
  popup_held_ = true;
  const int menu = ++menu_sequence_;
  auto params = CefDictionaryValue::Create();
  params->SetString("expression", kReadSelect);
  params->SetBool("returnByValue", true);
  NativeNetworkSend(
      "", "Runtime.evaluate", params,
      [self = CefRefPtr<Source>(this), menu](bool ok, const std::string& json) {
        if (!self->browser_ || self->closing_page_ || self->menu_sequence_ != menu) return;
        const auto result = Evaluated(ok, json);
        const auto value = result && result->GetType("value") == VTYPE_DICTIONARY
                               ? result->GetDictionary("value")
                               : nullptr;
        if (!value || value->HasKey("crossOrigin") || !self->show_popup_ || !self->HostMenus()) {
          self->popup_held_ = false;
          if (self->show_popup_) self->browser_->GetHost()->Invalidate(PET_POPUP);
          return;
        }
        self->CloseMenu("replaced");
        // Escape closes Chromium's popup and leaves the select focused and
        // unchanged, as closing a native popup does.
        CefKeyEvent key;
        key.windows_key_code = 0x1B;
        key.native_key_code = 0x35;
        key.character = key.unmodified_character = 0x1B;
        key.type = KEYEVENT_RAWKEYDOWN;
        self->browser_->GetHost()->SendKeyEvent(key);
        key.type = KEYEVENT_KEYUP;
        self->browser_->GetHost()->SendKeyEvent(key);
        self->open_menu_ = menu;
        self->select_options_ = value->GetInt("count");
        auto fields = CefDictionaryValue::Create();
        fields->SetInt("menu", menu);
        fields->SetString("state", "opened");
        fields->SetString("kind", "select");
        // The page's CSS pixels are the view's times the page zoom.
        const double zoom = std::pow(1.2, self->browser_->GetHost()->GetZoomLevel());
        for (const char* key : {"x", "y", "width", "height"})
          fields->SetDouble(key, zoom * (value->GetType(key) == VTYPE_INT ? value->GetInt(key)
                                                                          : value->GetDouble(key)));
        fields->SetList("items", value->GetList("items")->Copy());
        self->HostEvent("menu", fields);
      },
      Now() + 2000);
}

// A layer page's <select> is about to run Chromium's native menu, which
// waits for |show|: read the select as for a drawn popup and send it as a
// menu instead. A select in a cross-origin frame can't be read: its native
// menu runs.
auto Source::LayerSelectMenu(std::function<void(bool show)> show) -> void {
  const int menu = ++menu_sequence_;
  auto params = CefDictionaryValue::Create();
  params->SetString("expression", kReadSelect);
  params->SetBool("returnByValue", true);
  NativeNetworkSend(
      "", "Runtime.evaluate", params,
      [self = CefRefPtr<Source>(this), menu, show](bool ok, const std::string& json) {
        if (!self->browser_ || self->closing_page_ || self->menu_sequence_ != menu ||
            !self->HostMenus())
          return show(false);
        const auto result = Evaluated(ok, json);
        const auto value = result && result->GetType("value") == VTYPE_DICTIONARY
                               ? result->GetDictionary("value")
                               : nullptr;
        // Its native menu, but only for the person's own press: never
        // over the app for an agent's click.
        if (!value || value->HasKey("crossOrigin")) return show(self->LayerPersonOpensMenu());
        show(false);
        self->CloseMenu("replaced");
        self->open_menu_ = menu;
        self->select_options_ = value->GetInt("count");
        auto fields = CefDictionaryValue::Create();
        fields->SetInt("menu", menu);
        fields->SetString("state", "opened");
        fields->SetString("kind", "select");
        // The page's CSS pixels are the view's times the page zoom.
        const double zoom = std::pow(1.2, self->browser_->GetHost()->GetZoomLevel());
        for (const char* key : {"x", "y", "width", "height"})
          fields->SetDouble(key, zoom * (value->GetType(key) == VTYPE_INT ? value->GetInt(key)
                                                                          : value->GetDouble(key)));
        fields->SetList("items", value->GetList("items")->Copy());
        self->HostEvent("menu", fields);
      },
      Now() + 1000);
}

// {"command":"host","action":"menus","enabled":bool} or
// {"command":"host","action":"menu","menu":N[,"item":ID]}
auto Source::MenuCommand(int id, Dict message) -> void {
  const auto action = message->GetString("action").ToString();
  if (action == "menus") {
    host_menus_ = message->GetType("enabled") == VTYPE_BOOL && message->GetBool("enabled");
    if (!host_menus_) CloseMenu("host");
    Complete(id, true);
    return;
  }
  if (message->GetType("menu") != VTYPE_INT || !open_menu_ ||
      message->GetInt("menu") != open_menu_) {
    Complete(id, false, "That menu is no longer open");
    return;
  }
  const bool chosen = message->HasKey("item");
  if (chosen && message->GetType("item") != VTYPE_INT) {
    Complete(id, false, "A menu item is its id");
    return;
  }
  const int item = chosen ? message->GetInt("item") : 0;
  // A context menu's item may paste, cut or correct; a select's is a choice.
  if (chosen) NoteWritten();
  if (menu_callback_) {
    auto callback = std::exchange(menu_callback_, nullptr);
    open_menu_ = 0;
    if (chosen)
      callback->Continue(item, EVENTFLAG_NONE);
    else
      callback->Cancel();
    Complete(id, true);
    return;
  }
  const int count = select_options_;
  open_menu_ = 0;
  select_options_ = 0;
  if (!chosen) {
    Complete(id, true);
    return;
  }
  auto params = CefDictionaryValue::Create();
  params->SetString("expression", ChooseSelect(item, count));
  params->SetBool("returnByValue", true);
  params->SetBool("userGesture", true);
  NativeNetworkSend(
      "", "Runtime.evaluate", params,
      [self = CefRefPtr<Source>(this), id](bool ok, const std::string& json) {
        const auto result = Evaluated(ok, json);
        if (!result || result->GetType("value") != VTYPE_BOOL || !result->GetBool("value")) {
          self->Complete(id, false, "The select changed or lost focus before the answer");
          return;
        }
        self->Complete(id, true);
      },
      Now() + 2000);
}

}  // namespace suitecut::browser
