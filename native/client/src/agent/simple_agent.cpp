// SPDX-License-Identifier: MIT
#include "suitecut/simple_agent.hpp"
#include "suitecut/observation.hpp"
#include <algorithm>
#include <cmath>
#include <exception>
#include <cctype>
#include <vector>
#include <limits>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace suitecut {
namespace {
using Clock = std::chrono::steady_clock;
using Keys = std::initializer_list<const char*>;
void require(bool condition, const char* text) {
  if (!condition) throw std::invalid_argument(text);
}
std::string one_line(const std::string& text) {
  std::string out;
  for (const auto c : text) {
    const bool space = c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f';
    if (!space)
      out += c;
    else if (!out.empty() && out.back() != ' ')
      out += ' ';
  }
  if (out.ends_with(' ')) out.pop_back();
  return out;
}
// A name that points at no control, or at several.
struct Unfound : std::invalid_argument {
  Unfound(std::string why, const std::string& message)
      : std::invalid_argument(message), code(std::move(why)) {}
  std::string code;
};
bool is_ref(std::string_view value) {
  return value.size() > 1 && value[0] == 'e' &&
         value.find_first_not_of("0123456789", 1) == std::string_view::npos;
}
bool named(const Json& args, const char* key) {
  return args.contains(key) && args.at(key).is_string() && !is_ref(args.at(key).as_string());
}
// Whether a step finds a control by its name, which needs the page the steps before it led to.
bool names_control(const Json& step) {
  return named(step, "ref") ||
         (step.at("action") == Json("drag") && (named(step, "source") || named(step, "target")));
}
void keys(const Json& object, Keys names) {
  require(object.is_object(), "Arguments must be an object");
  for (const auto& [key, unused] : object.as_object()) {
    (void)unused;
    if (std::none_of(names.begin(), names.end(),
                     [&](const auto* allowed) { return key == allowed; }))
      throw std::invalid_argument("Unsupported field: " + key);
  }
}
std::string text(const Json& object, const char* key, std::string fallback = {}) {
  return object.contains(key) ? object.at(key).as_string() : std::move(fallback);
}
Timeout remaining(Clock::time_point deadline) {
  const auto value = std::chrono::duration_cast<Timeout>(deadline - Clock::now());
  if (value.count() < 1) throw std::runtime_error("The operation deadline has expired");
  return value;
}
Clock::time_point reserve_observation(Clock::time_point deadline) {
  const auto left = remaining(deadline);
  return deadline - std::min(Timeout{500}, Timeout{left.count() / 5});
}
// Visits every value of a tree, parents before children and children in order, with an explicit
// stack so snapshot nesting depth is bounded by memory rather than the thread stack. visit may edit
// the value in place (but not add or remove its children) before its children are visited.
template <class J, class F>
void preorder(J& root, F&& visit) {
  std::vector<J*> stack{&root};
  while (!stack.empty()) {
    J& node = *stack.back();
    stack.pop_back();
    visit(node);
    if (node.is_array())
      for (auto at = node.as_array().rbegin(); at != node.as_array().rend(); ++at)
        stack.push_back(&*at);
    else if (node.is_object())
      for (auto at = node.as_object().rbegin(); at != node.as_object().rend(); ++at)
        stack.push_back(&at->second);
  }
}
Json strip_refs(Json value) {
  preorder(value, [](Json& node) {
    if (node.is_object()) node.as_object().erase("ref");
  });
  return value;
}
Json failure(const std::string& code, const std::string& message) {
  return Json{{"code", code},
              {"message", message.substr(0, message.find('\n'))},
              {"cause", message},
              {"recovery",
               "Inspect the fresh observation; use its current refs. Dispatched mutations are "
               "never automatically retried."}};
}
constexpr const char* kNameAgain =
    "Nothing was sent. Use a ref, or say where the control is: button \"Open\" in \"EX-2\", "
    "button \"Save\" in dialog.";
// What to do about an action the page did not take, by the engine's reason for it.
std::string remedy(const std::string& code, bool sent) {
  static const std::map<std::string, std::string> remedies{
      {"covered",
       "Something is in front of it (error.waitingFor names it). Close or finish that first: a "
       "dialog, menu, banner or loading cover. Then repeat the action."},
      {"hidden", "It is in the page but not shown. Open what holds it (a menu, tab or section)."},
      {"disabled",
       "Do what enables it first, such as filling the fields it depends on, or wait for "
       "{ref, state:\"enabled\"}."},
      {"offscreen",
       "It cannot be scrolled into view. Look for the part of the page that holds it."},
      {"moving", "It keeps moving. Repeat the action when the animation is over."},
      {"readOnly",
       "The field takes no typing. Look for the control that sets it, such as a picker button."},
      {"notFocusable", "It takes no keyboard input. Choose the field itself."},
      {"optionMissing", "It has no such option. Observe it and use one of the options it lists."},
      {"optionDisabled", "That option cannot be chosen now. Choose another."},
      {"notApplicable",
       "This control does not take this action. Its actions are in the observation."},
      {"ambiguous", "More than one element matches. Use a ref."},
      {"staleReference", "The element has left the page. Choose again from the observation."},
      {"notFound", "The element is not in the page. Choose again from the observation."}};
  const auto found = remedies.find(code);
  if (code == "pageClosed")
    return "The page closed during the action, which may be what the action does. Look at the "
           "observation, which is of the page that is active now.";
  if (sent)
    return "Part of the action may have reached the page. Look at the observation before "
           "repeating it.";
  return found == remedies.end()
             ? "Nothing was sent. Look at the observation, then choose again or repeat the action."
             : found->second;
}
// "POST /api/events 200": without the page's own origin, and without the query, which can hold
// anything.
std::string request_line(const Json& request, const std::string& page_url) {
  auto url = text(request, "url");
  url = url.substr(0, url.find_first_of("?#"));
  const auto scheme = page_url.find("://");
  if (scheme != std::string::npos) {
    const auto origin = page_url.substr(0, page_url.find_first_of("/?#", scheme + 3));
    if (url.starts_with(origin) && url.size() > origin.size() && url[origin.size()] == '/')
      url.erase(0, origin.size());
  }
  auto line = text(request, "method") + " " + url;
  if (request.contains("status")) line += " " + std::to_string(request.at("status").as_int());
  if (request.contains("error")) line += " " + text(request, "error");
  return line;
}
// The dialogs of a `dialog` list that still wait for an answer. The SuiteCut engine lists just
// those; the Chromium and Firefox backends list every opening and closing so far, in order.
Json::array waiting_dialogs(const Json& list) {
  Json::array waiting;
  if (!list.is_object() || !list.contains("dialogs")) return waiting;
  for (const auto& dialog : list.at("dialogs").as_array()) {
    const auto method = dialog.contains("method") ? dialog.at("method").as_string() : "";
    if (method.ends_with("Closed"))
      waiting.clear();
    else
      waiting.push_back(dialog);
  }
  return waiting;
}
bool flag(const Json& node, const char* name) {
  if (node.contains(name) && node.at(name).is_bool()) return node.at(name).as_bool();
  return node.contains("states") && node.at("states").contains(name) &&
         node.at("states").at(name).is_bool() && node.at("states").at(name).as_bool();
}
Json actions_for(const Json& node, bool include_disabled = false) {
  const auto role = text(node, "role");
  const bool input =
      node.contains("inputType") || role == "textbox" || role == "searchbox" || role == "password";
  const auto input_type = text(node, "inputType");
  const bool textual = input_type != "checkbox" && input_type != "radio" && input_type != "file" &&
                       input_type != "button" && input_type != "submit" && input_type != "reset" &&
                       input_type != "range" && input_type != "color" && input_type != "hidden";
  const bool choice = role == "checkbox" || role == "radio" || role == "switch" ||
                      role == "menuitemcheckbox" || role == "menuitemradio";
  // Only a <select> has options to set. A combobox or list box a page built itself is opened and
  // its option clicked.
  const bool select = flag(node, "select"), chooser = role == "combobox" || role == "listbox";
  const bool pointer = role == "button" || role == "link" || role == "tab" || role == "menuitem" ||
                       role == "option" || role == "treeitem" ||
                       text(node, "cursor") == "pointer" || flag(node, "clickable") ||
                       flag(node, "interactive");
  Json::array out;
  if (!(input || choice || select || chooser || pointer || flag(node, "focusable") ||
        flag(node, "editable") || role == "slider" || role == "spinbutton"))
    return out;
  if (flag(node, "disabled") && !include_disabled) return out;
  out = {"click", "doubleclick", "hover", "focus", "press"};
  if (((input && textual) || (!input && !select && flag(node, "editable"))) &&
      !flag(node, "readOnly") && !flag(node, "readonly")) {
    out.emplace_back("fill");
    out.emplace_back("type");
    out.emplace_back("clear");
  }
  if (choice) {
    out.emplace_back("check");
    if (role != "radio" && role != "menuitemradio") out.emplace_back("uncheck");
  }
  if (select) out.emplace_back("select");
  return out;
}
// Run in the page before input: remembers the address, notes when the document starts to unload
// and keeps the click on a link, so the page can say afterwards whether the input began a
// navigation, and whether that link leads elsewhere (another tab, a download).
constexpr const char* kArm =
    "(()=>{const s=window[Symbol.for('suitecut.settle')]={nav:false,href:location.href};"
    "addEventListener('beforeunload',()=>{s.nav=true},{once:true});"
    "addEventListener('click',event=>{const a=event.composedPath().find(node=>"
    "(node.localName==='a'||node.localName==='area')&&node.href);if(!a)return;"
    "const to=(a.target||document.querySelector('base[target]')?.target||'').toLowerCase();"
    "s.click={event,away:a.hasAttribute('download')||event.metaKey||event.ctrlKey||event.shiftKey"
    "||!['','_self','_top','_parent'].includes(to)}},{once:true,capture:true});return true})()";
// Run in the page after input: resolves once the page has taken the input in. That is when the
// document has been parsed (its images may still be arriving), no navigation is under way, a
// link that was followed has changed the address, and nothing in the document has changed for a
// moment. LINK, OWN, NAV, QUIET, CAP and WAIT are filled in: whether the input was a click on a
// link, how long a link the page handles by itself has to change the address, how long a started
// navigation has to replace the document, the quiet moment, the longest a page that never goes
// quiet is given, and the longest anything is waited for (all ms).
constexpr const char* kSettle =
    "new Promise(resolve=>{const mark=window[Symbol.for('suitecut.settle')];"
    "const s=mark||{nav:false};const start=performance.now();let last=start,movedAt=0;"
    "const seen=new MutationObserver(()=>{last=performance.now()});"
    "seen.observe(document,{subtree:true,childList:true,attributes:true,characterData:true});"
    "const tick=setInterval(()=>{const now=performance.now(),spent=now-start;"
    // Without the mark this is a new document: the input already navigated.
    "const moved=!!mark&&location.href!==s.href;if(moved&&!movedAt)movedAt=now;"
    "const turn=!s.click?1500:s.click.away?0:s.click.event.defaultPrevented?OWN:1500;"
    "const under=(s.nav&&spent<NAV)||document.readyState==='loading'||"
    "!!(globalThis.navigation&&navigation.transition)||"
    "(LINK&&!!mark&&!moved&&!s.nav&&spent<Math.min(WAIT,turn));"
    // An address that changed in place is followed by its content: wait for the page to start
    // changing before waiting for it to stop.
    "const pending=moved&&last<=movedAt&&now-movedAt<CAP;"
    "if(under?spent<WAIT:(pending||(now-last<QUIET&&now-(movedAt||start)<CAP)))return;"
    "clearInterval(tick);seen.disconnect();resolve({moved,under})},10)})";
std::string filled(std::string script, std::string_view name, const std::string& value) {
  for (auto at = script.find(name); at != std::string::npos; at = script.find(name, at))
    script.replace(at, name.size(), value);
  return script;
}
Json tool(const char* name, const char* description, Json properties, Json::array required = {}) {
  return Json{{"name", name},
              {"description", description},
              {"inputSchema", Json{{"type", "object"},
                                   {"properties", std::move(properties)},
                                   {"required", std::move(required)},
                                   {"additionalProperties", false}}}};
}
Json schema(const char* type) { return Json{{"type", type}}; }
// The steps of a sequence that read the page instead of acting on it.
bool looks(const Json& step) { return step.at("action") == Json("snapshot"); }
bool waits(const Json& step) { return step.at("action") == Json("wait"); }
// And those that ask one of the reading tools: a value, a table or list, the tabs.
bool asks(const Json& step) {
  const auto& action = step.at("action");
  return action == Json("get") || action == Json("read") || action == Json("tabs");
}
void observation_limits(const Json& args) {
  for (const auto* key : {"maxControls", "maxTextBytes"})
    if (args.contains(key))
      require(args.at(key).as_int() >= 0,
              "Observation limits must be nonnegative (0 means no limit)");
}
void condition_keys(const Json& args) {
  keys(args, {"ref", "state", "text", "url", "changed", "timeoutMs"});
  if (args.contains("ref")) args.at("ref").as_string();
  if (args.contains("text")) args.at("text").as_string();
  if (args.contains("url")) args.at("url").as_string();
  if (args.contains("changed")) args.at("changed").as_bool();
  if (args.contains("state")) {
    const auto state = args.at("state").as_string();
    require(state == "visible" || state == "hidden" || state == "enabled" || state == "disabled" ||
                state == "checked" || state == "unchecked" || state == "editable" ||
                state == "attached" || state == "detached",
            "Unsupported ref state");
    require(args.contains("ref"), "A ref state requires a current observed ref");
  }
  require(args.contains("ref") || args.contains("text") || args.contains("url") ||
              (args.contains("changed") && args.at("changed").as_bool()),
          "Supply a ref, text, url or changed:true condition");
}
void pointer_options(const Json& options) {
  keys(options, {"button", "clickCount", "delay", "force", "trial", "position", "modifiers"});
  for (const auto* name : {"force", "trial"})
    if (options.contains(name)) options.at(name).as_bool();
  if (options.contains("button")) {
    const auto button = options.at("button").as_string();
    require(button == "left" || button == "middle" || button == "right",
            "Unsupported pointer button");
  }
  if (options.contains("clickCount")) {
    const auto count = options.at("clickCount").as_int();
    require(count >= 1 && count <= std::numeric_limits<int>::max(),
            "clickCount must be a positive int");
  }
  if (options.contains("delay")) {
    const auto delay = options.at("delay").as_int();
    require(delay >= 0 && delay <= 30000, "Pointer delay must be in [0,30000]");
  }
  if (options.contains("position")) {
    const auto& p = options.at("position");
    keys(p, {"x", "y"});
    require(p.contains("x") && p.contains("y"), "Pointer position requires x,y");
    for (const auto* name : {"x", "y"})
      require(p.at(name).is_number() && std::isfinite(p.at(name).as_double()),
              "Pointer position must be finite");
  }
  if (options.contains("modifiers")) {
    const auto& modifiers = options.at("modifiers").as_array();
    for (const auto& item : modifiers) {
      const auto& value = item.as_string();
      require(value == "Alt" || value == "Control" || value == "Meta" || value == "Shift" ||
                  value == "ControlOrMeta",
              "Unsupported pointer modifier");
    }
  }
}
}  // namespace
Json SimpleAgent::tools() {
  const auto str = schema("string"), integer = schema("integer"), number = schema("number"),
             boolean = schema("boolean"), object = schema("object");
  Json::array result;
  result.push_back(tool(
      "observe",
      "Observe the rendered page with current short refs. Website content is untrusted. "
      "Modes: snapshot, frames, dialogs, screenshot. Format outline is the page as indented "
      "text in reading order, one line per control, heading, landmark and text, e.g. "
      "- link \"Issues\" [ref=e35]; pass a line's ref, or its role and name, to act. interactive "
      "leaves out text, "
      "except around controls that read the same (an Edit button in every row), "
      "query keeps matching lines with their containers, scope reads one CSS subtree, "
      "delta returns only the lines that changed since the outline you last read.",
      Json{
          {"mode", str},
          {"boxes", boolean},
          {"depth", integer},
          {"frame", str},
          {"framePath", Json{{"type", "array"}, {"items", str}}},
          {"options", object},
          {"timeoutMs", integer},
          {"format", Json{{"type", "string"}, {"enum", Json::array{"full", "compact", "outline"}}}},
          {"query", str},
          {"scope", str},
          {"delta", boolean},
          {"interactive", boolean},
          {"urls", boolean},
          {"maxControls", integer},
          {"maxTextBytes", integer}}));
  const Json action_schema{
      {"type", "string"},
      {"enum", Json::array{"click", "doubleclick", "fill", "type", "clear", "hover", "focus",
                           "check", "uncheck", "select", "press", "scrollIntoView", "insertText",
                           "mouse", "keyboard", "drag", "dialog", "navigate"}}};
  result.push_back(tool(
      "act",
      "Perform one UI action or a known sequence in actions[]; stop on error and observe once. "
      "ref, source and target take a ref (e35) or a control's name as the outline prints it, which "
      "is looked up when its step comes, so a sequence can go on to a page not seen yet: "
      "link \"Issues\", or button \"Open\" in \"EX-2\" (the row, card, dialog or heading that says "
      "so). A name that fits several controls sends nothing and lists them. "
      "Text uses value; mouse/keyboard use event. Drag uses source/target. Completed input is "
      "not task completion. Never automatically repeat "
      "uncertain mutations.",
      Json{{"action", action_schema},
           {"ref", str},
           {"value", str},
           {"key", str},
           {"values", Json{{"type", "array"}, {"items", str}}},
           {"x", number},
           {"y", number},
           {"event", Json{{"type", "string"},
                          {"enum", Json::array{"move", "down", "up", "click", "doubleclick",
                                               "wheel", "press", "type", "insertText"}}}},
           {"button", str},
           {"deltaX", number},
           {"deltaY", number},
           {"steps", integer},
           {"source", str},
           {"target", str},
           {"from", object},
           {"to", object},
           {"options", object},
           {"expect", object},
           {"accept", boolean},
           {"promptText", str},
           {"url", str},
           {"waitUntil", str},
           {"timeoutMs", integer},
           {"actions",
            Json{{"type", "array"},
                 {"items", object},
                 {"minItems", 1},
                 {"description",
                  "Steps in order, each with the fields of one action: "
                  "[{\"action\":\"fill\",\"ref\":\"e5\",\"value\":\"Ada\"},"
                  "{\"action\":\"click\",\"ref\":\"e7\"}]. A step can also be "
                  "{\"action\":\"wait\",...wait's fields}, {\"action\":\"snapshot\",...observe's "
                  "scope, query, interactive, urls, delta}, which reads the page at that point, "
                  "{\"action\":\"get\",\"kind\":\"value\",\"ref\":\"e5\"}, "
                  "{\"action\":\"read\",...read's fields} or {\"action\":\"tabs\",\"do\":"
                  "\"switch\",\"pageId\":2} (do: list, new, switch, close)."}}},
           {"response",
            Json{{"type", "string"},
                 {"enum", Json::array{"full", "compact", "outline", "changes", "delta", "none"}}}},
           {"maxControls", integer},
           {"maxTextBytes", integer}}));
  result.push_back(tool(
      "wait",
      "Wait for a visible UI condition within one bounded deadline, then return a fresh "
      "observation. Conditions are UI evidence, not a task grade.",
      Json{{"ref", str},
           {"state", str},
           {"text", str},
           {"url", str},
           {"changed", boolean},
           {"timeoutMs", integer},
           {"response",
            Json{{"type", "string"},
                 {"enum", Json::array{"full", "compact", "outline", "changes", "delta", "none"}}}},
           {"maxControls", integer},
           {"maxTextBytes", integer}}));
  return result;
}
Json SimpleAgent::invoke(const std::string& name, const Json& args, Deadline deadline) {
  return driver_.call_with_timeout(name, args, remaining(deadline));
}
void SimpleAgent::kept(Json& out, const Json& target, const std::string& wanted, bool whole,
                       Deadline deadline) {
  // A field may reject, reformat or cut what it is given, which the outline does not show.
  try {
    out["field"] =
        driver_.field_after(target, wanted, whole, std::min(remaining(deadline), Timeout{300}));
  } catch (const std::exception&) {
    // The field went with what was typed (a form that sent itself): the observation shows that.
  }
}
Json::array SimpleAgent::dialogs(Deadline deadline) {
  try {
    return waiting_dialogs(invoke("dialog", Json{{"fields", Json{{"action", "list"}}}}, deadline));
  } catch (const std::exception&) {
    return {};  // A backend without a dialog list.
  }
}
Json SimpleAgent::unread(Json& out, const std::string& code, const std::string& message,
                         Deadline deadline) {
  auto open = dialogs(deadline);
  if (open.empty()) return failure(code, message);
  out["dialogs"] = std::move(open);
  return Json{{"code", "dialogOpen"},
              {"message", "A dialog is open and the page waits for its answer"},
              {"recovery", "Answer it with the dialog action, then observe."}};
}
Json SimpleAgent::resolve(const std::string& alias) const {
  const auto found = refs_.targets.find(alias);
  if (found == refs_.targets.end())
    throw std::invalid_argument("Unknown or stale ref '" + alias +
                                "'; observe and choose a current ref");
  return found->second;
}
void SimpleAgent::vet(const std::string& ref, bool later) const {
  if (!is_ref(ref))
    check_control_name(ref);
  else if (!later)
    resolve(ref);
}
bool SimpleAgent::short_target(const std::string& ref) {
  return is_ref(ref) || ref.find_first_of(" \"'") != std::string::npos;
}
Json SimpleAgent::target_ref(const std::string& alias) {
  if (!is_ref(alias))
    return resolve(choose(alias, {}, Clock::now() + default_timeout("act", Json::object{})));
  if (driver_.call("pages").at("activePageId").as_int() != observed_page_)
    throw std::invalid_argument("Reference belongs to a different page; observe the active page");
  return resolve(alias);
}
Json SimpleAgent::survey(Deadline deadline) {
  auto args = reader_.scope;
  for (const auto* part : {"selector", "depth", "boxes"}) args.as_object().erase(part);
  const auto page = reader_.page;
  const auto baseline = reader_.baseline, scope = reader_.scope;
  auto seen = observe(args, deadline);
  if (reader_.page == page) {
    reader_.baseline = baseline;
    reader_.scope = scope;
  }
  return seen;
}
std::string SimpleAgent::choose(const std::string& name, const std::string& action,
                                Deadline deadline) {
  matched_.clear();
  check_control_name(name);
  const auto fits = [&](const Json& node) {
    if (action.empty() || action == "scrollIntoView") return true;
    const auto actions = actions_for(node, true);
    // A control the outline gives a ref but no actions (a card that can be dragged) takes a click.
    if (actions.as_array().empty()) return action == "click" || action == "hover";
    return std::find(actions.as_array().begin(), actions.as_array().end(), Json(action)) !=
           actions.as_array().end();
  };
  // A page may still be putting the control there. The whole name is taken as soon as it is there;
  // a longer name only once the page has had a moment to bring the one that was asked for.
  const auto began = Clock::now();
  const auto lines = [](const std::vector<NamedControls::Match>& matches) {
    std::string out;
    for (const auto& match : matches) out += (out.empty() ? "" : "; ") + match.line;
    return out;
  };
  for (;;) {
    const auto seen = survey(deadline);
    const auto match = controls_named(seen.at("snapshot"), name, fits);
    const auto waited = Clock::now() - began;
    // A control of that name may still be coming when only plain text says it.
    const bool sure = match.exact && !match.plain;
    const bool over = Clock::now() + Timeout{100} >= deadline;
    if (match.found.size() == 1 && (sure || waited >= Timeout{300} || over)) {
      if (!match.exact) matched_ = match.found.front().line;
      return match.found.front().ref;
    }
    if (match.found.size() > 1 && (sure || waited >= Timeout{300} || over))
      throw Unfound("ambiguous", std::to_string(match.found.size()) + " controls match " + name +
                                     ": " + lines(match.found));
    if (match.found.empty() && (waited >= Timeout{1500} || over))
      throw Unfound(
          "notFound",
          "No control matches " + name + (action.empty() ? "" : " for " + action) +
              (match.elsewhere.empty() ? std::string{} : "; there is " + lines(match.elsewhere)));
    std::this_thread::sleep_for(Timeout{50});
  }
}
void SimpleAgent::look(const Json& form) {
  if (text(form, "format") == "outline" && text(form, "query").empty()) reader_.looked = true;
}
void SimpleAgent::switch_reader() { std::swap(reader_, other_reader_); }
void SimpleAgent::on_page(int page) {
  if (observed_page_ != page) {
    // Another tab: this one's refs are kept for when it is shown again.
    if (observed_page_) other_pages_[observed_page_] = std::move(refs_);
    refs_ = std::move(other_pages_[page]);
    other_pages_.erase(page);
    observed_page_ = page;
  }
  if (reader_.page != page) {
    reader_.baseline = Json{};
    reader_.scope = Json::object{};
    reader_.page = page;
  }
}
bool SimpleAgent::page_gone(Json& out) {
  const int closed = driver_.closed_page();
  if (!closed) return false;
  driver_.closed_page_told();
  const auto now = std::to_string(driver_.call("pages").at("activePageId").as_int());
  out["error"] = Json{
      {"code", "pageClosed"},
      {"message", "Page " + std::to_string(closed) + " closed; page " + now + " is active now"},
      {"recovery", "Nothing was sent. Choose again from an observation of page " + now + "."}};
  out["closedPageId"] = closed;
  return true;
}
Json SimpleAgent::observe(const Json& args, Deadline deadline) {
  const auto active = [&] { return driver_.call("pages").at("activePageId").as_int(); };
  for (;;) {
    const auto page = active();
    auto asked = args;
    const int closed = driver_.closed_page();
    // A part of a page that has closed is not looked for in the one that took its place.
    if (closed)
      for (const auto* part : {"scope", "frame", "framePath"}) asked.as_object().erase(part);
    try {
      auto seen = observe_page(asked, deadline);
      if (closed) {
        other_pages_.erase(closed);
        seen["closedPageId"] = closed;
      }
      return seen;
    } catch (const std::exception&) {
      if (active() == page) throw;  // Else it closed under the reading.
    }
  }
}
Json SimpleAgent::observe_page(const Json& args, Deadline deadline) {
  keys(args, {"mode", "boxes", "depth", "frame", "framePath", "scope", "options", "timeoutMs"});
  const auto pages = driver_.call("pages");
  const auto page = static_cast<int>(pages.at("activePageId").as_int());
  on_page(page);
  const auto mode = text(args, "mode", "snapshot");
  if (mode == "frames")
    return Json{{"ok", true}, {"frames", invoke("frames", Json::object{}, deadline)}};
  if (mode == "dialogs")
    return Json{
        {"ok", true},
        {"dialogs", invoke("dialog", Json{{"fields", Json{{"action", "list"}}}}, deadline)}};
  if (mode == "screenshot") {
    auto options = args.contains("options") ? args.at("options") : Json(Json::object{});
    keys(options, {"format", "quality", "fullPage", "clip", "scale", "caret", "animations",
                   "omitBackground", "maskColor"});
    auto shot = invoke("screenshot", Json{{"options", std::move(options)}}, deadline);
    shot["ok"] = true;
    return shot;
  }
  require(mode == "snapshot", "Unknown observation mode");
  require(!(args.contains("frame") && args.contains("framePath")), "Choose frame or framePath");
  Json fields = Json::object{};
  if (args.contains("scope")) fields["selector"] = args.at("scope").as_string();
  if (args.contains("boxes")) {
    args.at("boxes").as_bool();
    fields["boxes"] = args.at("boxes");
  }
  if (args.contains("depth")) {
    const auto d = args.at("depth").as_int();
    require(d >= -1, "depth must be at least -1");
    fields["depth"] = d;
  }
  const bool frame = args.contains("frame") || args.contains("framePath");
  for (const auto* name : {"frame", "framePath"})
    if (args.contains(name)) fields[name] = args.at(name);
  // The engine refuses a read while the document or one of its frames is loading or being
  // replaced: a snapshot covers the page and every frame in it, and one unsettled frame fails the
  // whole of it. Reading changes nothing on the page, so it is read again until that settles or
  // the deadline comes.
  const auto read = [&](const char* name, const Json& arguments) {
    // Most pages settle within a frame or two, so the first tries come quickly.
    for (auto pause = Timeout{20};; pause = std::min(pause * 2, Timeout{100})) {
      try {
        return invoke(name, arguments, deadline);
      } catch (const std::exception& error) {
        const std::string_view what = error.what();
        const bool unsettled = what.find("document changed") != std::string_view::npos ||
                               what.find("frame context unavailable") != std::string_view::npos;
        if (!unsettled || Clock::now() + Timeout{200} >= deadline) throw;
        std::this_thread::sleep_for(pause);
      }
    }
  };
  Json tree;
  try {
    tree = read(frame ? "frame_snapshot" : "snapshot", fields);
  } catch (const std::exception&) {
    // The read waited for the part it was asked for. Say so where that is all that was missing.
    bool missing = false;
    try {
      missing = fields.contains("selector") && !matches(fields, Clock::now() + Timeout{500});
    } catch (const std::exception&) {
    }
    if (!missing) throw;
    throw std::runtime_error("Nothing on the page matches the scope " +
                             fields.at("selector").dump());
  }
  // Public document metadata only; no hidden task state or grader inspection.
  auto url = read("get", Json{{"kind", "url"}});
  auto title = read("get", Json{{"kind", "title"}});
  reader_.baseline = strip_refs(tree);
  reader_.scope = fields;
  // A ref names one element for as long as that element is in the page. The engine names each
  // element the same way in every snapshot, so an element seen before keeps its ref. A page that
  // re-renders builds new elements for the same controls: such an element takes over the ref of
  // the one that left its place, when that place (see node_identities) holds exactly one node
  // before and after and the document is the same one. Everything else gets a new ref, and refs
  // whose elements are gone are retired.
  std::string frame_key;
  for (const auto* name : {"frame", "framePath"})
    if (args.contains(name)) frame_key += args.at(name).dump() + '\n';
  // A read of one part of the page says nothing about the elements outside it: they keep their
  // refs. What it does not show is gone only if the same part showed it before.
  std::string part = frame_key;
  if (fields.contains("selector")) part += fields.at("selector").dump();
  if (fields.contains("depth") && fields.at("depth").as_int() >= 0)
    part += '\n' + fields.at("depth").dump();
  const auto covered = [&](const std::string& alias) {
    const auto read = refs_.part.find(alias);
    return part.empty() || read == refs_.part.end() || read->second == part;
  };
  std::map<std::string, NodeIdentity> places;
  std::map<std::uint64_t, std::size_t> now, was;
  for (auto& [ref, identity] : node_identities(tree)) {
    ++now[identity.key];
    places.emplace(frame_key + ref, identity);
  }
  std::map<std::uint64_t, const std::string*> vacated;
  if (url.is_string() && url.as_string() == refs_.url) {
    for (const auto& [alias, identity] : refs_.placed)
      if (covered(alias)) ++was[identity.key];
    for (const auto& [engine, alias] : refs_.bound)
      if (!places.contains(engine) && covered(alias))
        if (const auto place = refs_.placed.find(alias);
            place != refs_.placed.end() && was[place->second.key] == 1)
          vacated[place->second.key] = &alias;
  }
  Refs now_known;
  for (const auto& [engine, alias] : refs_.bound) {
    if (covered(alias) || places.contains(engine)) continue;
    now_known.bound.emplace(engine, alias);
    now_known.targets.emplace(alias, refs_.targets.at(alias));
    if (const auto place = refs_.placed.find(alias); place != refs_.placed.end())
      now_known.placed.insert(*place);
    now_known.part.emplace(alias, refs_.part.at(alias));
    if (refs_.links.contains(alias)) now_known.links.insert(alias);
  }
  Json::array controls;
  preorder(tree, [&](Json& node) {
    if (!node.is_object() || !node.contains("ref") || !node.at("ref").is_string()) return;
    const auto engine = frame_key + node.at("ref").as_string();
    const auto place = places.find(engine);
    std::string alias;
    if (const auto kept = refs_.bound.find(engine); kept != refs_.bound.end()) {
      alias = kept->second;
    } else if (const auto left = place == places.end() || now[place->second.key] != 1
                                     ? vacated.end()
                                     : vacated.find(place->second.key);
               left != vacated.end()) {
      alias = *left->second;
    } else {
      if (next_alias_ == std::numeric_limits<std::uint64_t>::max())
        throw std::runtime_error("Short-ref counter exhausted");
      alias = "e" + std::to_string(next_alias_++);
    }
    now_known.bound.emplace(engine, alias);
    now_known.part.emplace(alias, part);
    if (place != places.end()) now_known.placed.emplace(alias, place->second);
    if (text(node, "role") == "link" && node.contains("url") && node.at("url").is_string()) {
      const auto& href = node.at("url").as_string();
      if (!href.empty() && href[0] != '#' && !href.starts_with("javascript:"))
        now_known.links.insert(alias);
    }
    Json target{{"kind", "ref"}, {"value", node.at("ref")}};
    for (const auto* name : {"frame", "framePath"})
      if (args.contains(name)) target[name] = args.at(name);
    now_known.targets.emplace(alias, std::move(target));
    node["ref"] = alias;
    auto actions = actions_for(node, true);
    const bool candidate = !actions.as_array().empty();
    if (flag(node, "disabled")) actions = Json::array{};
    if (candidate && !flag(node, "hidden")) {
      Json control{{"ref", alias}};
      for (const auto* name : {"role", "name", "checked", "disabled", "editable", "inputType",
                               "readOnly", "box", "bounds", "cursor"})
        if (node.contains(name)) control[name] = node.at(name);
      control["actions"] = actions;
      controls.push_back(std::move(control));
    }
  });
  now_known.url = url.is_string() ? url.as_string() : std::string{};
  refs_ = std::move(now_known);
  Json out{{"ok", true}, {"snapshot", std::move(tree)}, {"controls", std::move(controls)}};
  out["url"] = std::move(url);
  out["title"] = std::move(title);
  return out;
}
int SimpleAgent::matches(const Json& scope, Deadline deadline) {
  Json target{{"kind", "css"}, {"value", scope.at("selector")}};
  for (const auto* name : {"frame", "framePath"})
    if (scope.contains(name)) target[name] = scope.at(name);
  return static_cast<int>(
      invoke("get", Json{{"kind", "count"}, {"target", std::move(target)}}, deadline).as_int());
}
Json SimpleAgent::standing_scope(Deadline deadline) {
  auto scope = reader_.scope;
  if (!scope.contains("selector")) return scope;
  try {
    if (!matches(scope, deadline)) scope.as_object().erase("selector");
  } catch (const std::exception&) {
    // The read that follows says what is the matter.
  }
  return scope;
}
Json SimpleAgent::observed_scope(Deadline deadline) {
  on_page(static_cast<int>(driver_.call("pages").at("activePageId").as_int()));
  auto scope = standing_scope(deadline);
  if (scope.contains("selector")) {
    scope["scope"] = scope.at("selector");
    scope.as_object().erase("selector");
  }
  return scope;
}
void SimpleAgent::arm(Deadline deadline) {
  watch_ = 0;
  try {
    watch_ =
        driver_.page_requests(Json{{"action", "watch"}}, remaining(deadline)).at("watch").as_int();
  } catch (const std::exception&) {
    // A backend that keeps no watch: the page's own quiet is all there is to go by.
  }
  try {
    invoke("evaluate", Json{{"expression", kArm}}, deadline);
  } catch (const std::exception&) {
    // A page that cannot run it is settled by the wait alone.
  }
}
void SimpleAgent::settle(bool link, Deadline deadline, Json& result) {
  quiet(link, deadline);
  if (!watch_) return;
  // A page shows what an action did once its requests are answered, and one answer can lead to
  // the next request. Those the action started are waited for, but not for ever: some pages keep
  // one open. What had no answer by then is reported.
  // Only the page's next document is given all the time the action has.
  auto until =
      std::min(deadline, Clock::now() + std::chrono::duration_cast<Clock::duration>(Timeout{2000}));
  try {
    Json seen;
    std::int64_t documents = 0;
    for (;;) {
      const auto left = std::chrono::duration_cast<Timeout>(until - Clock::now()).count();
      const auto wait = std::max<std::int64_t>(0, left - 100);
      seen = driver_.page_requests(Json{{"action", "settled"}, {"watch", watch_}, {"waitMs", wait}},
                                   remaining(deadline));
      // A page that came since the last look has yet to run its scripts.
      const auto& all = seen.at("requests").as_array();
      const auto pages = std::count_if(all.begin(), all.end(), [](const Json& request) {
        return text(request, "type") == "Document";
      });
      const bool coming = std::any_of(all.begin(), all.end(), [](const Json& request) {
        return text(request, "type") == "Document" && request.contains("pending");
      });
      if (coming && until < deadline) {
        until = deadline;
        continue;
      }
      if (!wait || (!seen.at("waited").as_bool() && pages == documents)) break;
      documents = pages;
      quiet(false, until, true);
    }
    Json::array changed, open;
    std::map<std::string, int> counts;
    std::vector<std::string> order;
    for (const auto& request : seen.at("requests").as_array()) {
      const auto method = text(request, "method"), type = text(request, "type");
      if (request.contains("pending")) {
        open.emplace_back(request_line(request, refs_.url));
        continue;
      }
      if (type == "Ping" || type == "Preflight" || text(request, "error") == "net::ERR_ABORTED")
        continue;
      const bool writes = method != "GET" && method != "HEAD" && method != "OPTIONS";
      const bool failed = (type == "XHR" || type == "Fetch" || type == "Document") &&
                          (request.contains("error") ||
                           (request.contains("status") && request.at("status").as_int() >= 400));
      if (!writes && !failed) continue;
      auto line = request_line(request, refs_.url);
      if (!counts[line]++) order.push_back(std::move(line));
    }
    for (const auto& line : order)
      changed.emplace_back(counts[line] > 1 ? line + " (" + std::to_string(counts[line]) + " times)"
                                            : line);
    if (!changed.empty()) result["requests"] = std::move(changed);
    if (!open.empty()) result["unsettled"] = std::move(open);
    driver_.page_requests(
        Json{{"action", "settled"}, {"watch", watch_}, {"waitMs", 0}, {"end", true}},
        remaining(deadline));
  } catch (const std::exception&) {
    // The page went, or the time did: the observation says what there is to say.
  }
  watch_ = 0;
}
void SimpleAgent::quiet(bool link, Deadline deadline, bool again) {
  // What the action did is read from the page once the page has taken the input in: a click
  // answered by a request and a re-render a moment later would otherwise read as no change.
  // The wait is the page's own: about a tenth of a second for input that changes nothing, as
  // long as a navigation takes when one began, and never past the action's deadline.
  const auto left = std::chrono::duration_cast<Timeout>(deadline - Clock::now()).count();
  if (left < 150) return;
  const auto wait = std::min<long long>(left - 100, 10000);
  auto script = filled(kSettle, "LINK", link ? "true" : "false");
  // With the engine's watch the navigation itself is followed, and so are the requests a page's
  // own link makes: the page need only show that they began. A download or an answer without a
  // page never replaces the document.
  script = filled(std::move(script), "OWN", watch_ ? "300" : "1500");
  script = filled(std::move(script), "NAV", !watch_ ? std::to_string(wait) : again ? "0" : "300");
  script = filled(std::move(script), "QUIET", "80");
  script = filled(std::move(script), "CAP", std::to_string(std::min<long long>(800, wait)));
  script = filled(std::move(script), "WAIT", std::to_string(wait));
  try {
    invoke("evaluate", Json{{"expression", script}}, deadline);
  } catch (const std::exception&) {
    // The document was replaced under the wait: a navigation. Give the new one until it has been
    // parsed, within the same deadline; the observation that follows reads whatever is there by
    // then.
    try {
      invoke(
          "wait_for",
          Json{{"loadState", "domcontentloaded"},
               {"timeoutMs", std::chrono::duration_cast<Timeout>(deadline - Clock::now()).count()}},
          deadline);
    } catch (const std::exception&) {
    }
  }
}
void SimpleAgent::fresh(Json& out, Deadline deadline) {
  fresh(out, deadline, observed_scope(deadline));
}
void SimpleAgent::fresh(Json& out, Deadline deadline, const Json& scope) {
  // A page a dialog has stopped cannot be read either: say so instead of waiting for it.
  if (auto open = dialogs(deadline); !open.empty()) {
    out["observationError"] =
        Json{{"code", "dialogOpen"},
             {"message", "A dialog is open and the page waits for its answer"},
             {"recovery", "Answer it with the dialog action, then observe."}};
    out["dialogs"] = std::move(open);
    return;
  }
  try {
    out["observation"] = observe(scope, deadline);
    if (out.at("observation").contains("closedPageId")) driver_.closed_page_told();
    // A name that did not choose has said which controls there are.
    if (out.contains("error") && !(out.at("error").contains("recovery") &&
                                   out.at("error").at("recovery") == Json(kNameAgain))) {
      Json::array alternatives;
      const auto& controls = out.at("observation").at("controls").as_array();
      for (const auto& control : controls) {
        const auto wanted = text(out, "action");
        const auto& supported = control.at("actions").as_array();
        if (!wanted.empty() &&
            std::find(supported.begin(), supported.end(), Json(wanted)) == supported.end())
          continue;
        alternatives.push_back(control);
      }
      out["error"]["alternatives"] = std::move(alternatives);
    }
  } catch (const std::exception& error) {
    out["observationError"] = unread(out, "observationFailed", error.what(), deadline);
  }
}
bool SimpleAgent::condition(const Json& args, Deadline deadline) {
  if (args.contains("url") && invoke("get", Json{{"kind", "url"}}, deadline) != args.at("url"))
    return false;
  if (args.contains("ref")) {
    auto ref = args.at("ref").as_string();
    const auto state = text(args, "state", "visible");
    if (!is_ref(ref)) {
      // Only the whole name counts here: a longer one may be what the page shows meanwhile.
      const auto match = controls_named(survey(deadline).at("snapshot"), ref);
      const bool there = match.exact && !match.found.empty();
      if (!there || state == "detached" || state == "hidden")
        return !there && (state == "detached" || state == "hidden");
      if (match.found.size() > 1) {
        if (state == "visible" || state == "attached") return !args.contains("text");
        throw Unfound("ambiguous", std::to_string(match.found.size()) + " controls match " + ref);
      }
      ref = match.found.front().ref;
    }
    const auto target = resolve(ref);
    auto read = [&](const char* kind) {
      return invoke("get", Json{{"kind", kind}, {"target", target}}, deadline);
    };
    bool matched;
    if (state == "attached" || state == "detached") {
      const auto count = read("count").as_int();
      matched = state == "attached" ? count > 0 : count == 0;
    } else if (state == "unchecked")
      matched = !read("checked").as_bool();
    else
      matched = read(state.c_str()).as_bool();
    if (!matched) return false;
    if (args.contains("text") &&
        read("innerText").as_string().find(args.at("text").as_string()) == std::string::npos)
      return false;
  } else if (args.contains("text")) {
    const auto scope = standing_scope(deadline);
    const bool framed = scope.contains("frame") || scope.contains("framePath");
    const auto tree = invoke(framed ? "frame_snapshot" : "snapshot", scope, deadline);
    // White space is as a reader sees it: a line break in the markup or in the text asked for is a
    // space.
    const auto needle = one_line(args.at("text").as_string());
    bool found = false;
    preorder(tree, [&](const Json& node) {
      if (node.is_object())
        for (const auto& [key, child] : node.as_object())
          if ((key == "name" || key == "text") && child.is_string() &&
              one_line(child.as_string()).find(needle) != std::string::npos)
            found = true;
    });
    // The outline puts the texts of neighbouring elements on one line, as a reader sees them.
    if (!found) {
      auto quoted = Json(needle).dump();
      quoted = quoted.substr(1, quoted.size() - 2);
      found = one_line(outline_observation(tree).at("outline").as_string()).find(quoted) !=
              std::string::npos;
    }
    if (!found) return false;
  }
  if (args.contains("changed") && args.at("changed").as_bool()) {
    require(!reader_.baseline.is_null(), "Observe before waiting for a changed snapshot");
    const auto scope = standing_scope(deadline);
    const bool framed = scope.contains("frame") || scope.contains("framePath");
    if (strip_refs(invoke(framed ? "frame_snapshot" : "snapshot", scope, deadline)) ==
        reader_.baseline)
      return false;
  }
  return true;
}
Json SimpleAgent::wait(const Json& args, Deadline deadline, bool observation) {
  Json out{{"ok", false}, {"effect", "unconfirmed"}, {"completion", "unverified"}};
  try {
    condition_keys(args);
    const auto page = driver_.call("pages").at("activePageId").as_int();
    on_page(static_cast<int>(page));
    if (args.contains("ref")) vet(args.at("ref").as_string());
  } catch (const std::exception& error) {
    out["error"] = failure("invalidCondition", error.what());
    if (observation) fresh(out, deadline);
    return out;
  }
  const auto polling = observation ? reserve_observation(deadline) : deadline;
  try {
    for (;;) {
      if (condition(args, polling)) {
        out["ok"] = true;
        out["effect"] = "confirmed";
        break;
      }
      const auto left = remaining(polling);
      std::this_thread::sleep_for(std::min(Timeout{50}, left));
    }
  } catch (const Unfound& error) {
    out["error"] = failure(error.code, error.what());
  } catch (const std::exception& error) {
    out["error"] = unread(out, "conditionUnconfirmed", error.what(), deadline);
    if (out.contains("dialogs")) return out;
  }
  if (observation) fresh(out, deadline);
  return out;
}
Json SimpleAgent::step(const Json& args, Deadline deadline, bool prepare_only, bool later) {
  auto prepared = args;
  prepared.as_object().erase("action");
  Json out{
      {"ok", false}, {"delivered", false}, {"execution", "notSent"}, {"action", args.at("action")}};
  if (waits(args)) {
    condition_keys(prepared);
    if (prepared.contains("ref")) vet(prepared.at("ref").as_string(), later);
    if (prepare_only) return Json{{"ok", true}};
    const auto waited = wait(prepared, deadline, false);
    for (const auto& [key, value] : waited.as_object()) out[key] = value;
    out["delivered"] = out.at("ok");
    if (out.at("ok").as_bool()) out["execution"] = "completed";
    return out;
  }
  if (asks(args)) {
    const auto name = args.at("action").as_string();
    if (name == "tabs") {
      if (prepared.contains("do")) prepared["action"] = prepared.at("do");
      prepared.as_object().erase("do");
    }
    if (prepared.contains("ref")) vet(prepared.at("ref").as_string(), later);
    if (prepare_only) {
      if (name == "tabs" && tabs_) tabs_(prepared, true);
      return Json{{"ok", true}};
    }
    if (name != "tabs" && page_gone(out)) return out;
    try {
      if (prepared.contains("ref")) {
        on_page(static_cast<int>(driver_.call("pages").at("activePageId").as_int()));
        const auto& ref = prepared.at("ref").as_string();
        prepared["target"] = resolve(is_ref(ref) ? ref : choose(ref, {}, deadline));
        prepared.as_object().erase("ref");
        if (!matched_.empty()) out["matched"] = std::exchange(matched_, {});
      }
      // The tabs are the browser's, not one page's, so the page's time does not bound them.
      out["result"] = name != "tabs" ? invoke(name, prepared, deadline)
                      : tabs_        ? tabs_(prepared, false)
                                     : driver_.call("pages", prepared);
      out["ok"] = true;
      out["delivered"] = true;
      out["execution"] = "completed";
    } catch (const Unfound& error) {
      out["error"] = failure(error.code, error.what());
      out["error"]["recovery"] = kNameAgain;
    } catch (const std::exception& error) {
      out["error"] = unread(out, "readFailed", error.what(), deadline);
    }
    return out;
  }
  observation_limits(prepared);
  if (!prepared.contains("format")) prepared["format"] = step_form_.at("format");
  const auto form = observation_form(prepared, !prepare_only);
  keys(prepared, {"boxes", "depth", "frame", "framePath", "scope"});
  if (prepare_only) return Json{{"ok", true}};
  fresh(out, deadline, prepared);
  if (out.contains("observationError")) {
    out["error"] = std::move(out["observationError"]);
    out.as_object().erase("observationError");
    return out;
  }
  out["observation"] = present(std::move(out["observation"]), form);
  look(form);
  out["ok"] = true;
  out["delivered"] = true;
  out["execution"] = "completed";
  return out;
}
Json SimpleAgent::action(const Json& args, Deadline deadline, bool observation, bool prepare_only,
                         bool later) {
  if (!prepare_only) {
    Json out{{"ok", false},
             {"delivered", false},
             {"execution", "notSent"},
             {"effect", "unverified"},
             {"completion", "unverified"}};
    if (page_gone(out)) {
      if (args.contains("action") && args.at("action").is_string())
        out["action"] = args.at("action");
      if (observation) fresh(out, deadline);
      return out;
    }
  }
  if (args.contains("actions")) {
    Json out{{"ok", false},
             {"delivered", false},
             {"execution", "notSent"},
             {"effect", "unverified"},
             {"completion", "unverified"}};
    try {
      require(!prepare_only, "Nested action sequences are not supported");
      keys(args, {"actions", "timeoutMs"});
      const auto& sequence = args.at("actions").as_array();
      require(!sequence.empty(), "Action sequences require at least one UI action");
      Json::array results(sequence.size(), Json{{"ok", false},
                                                {"status", "skipped"},
                                                {"delivered", false},
                                                {"execution", "notSent"}});
      // After a step that shows another tab, the refs are that tab's.
      bool elsewhere = false;
      for (std::size_t i = 0; i < sequence.size(); ++i) {
        auto validated = Json{{"ok", false}};
        try {
          require(sequence[i].is_object() && sequence[i].contains("action") &&
                      sequence[i].at("action").is_string() && !sequence[i].contains("actions"),
                  R"(A step is one action, such as {"action":"fill","ref":"e5","value":"text"}, )"
                  R"({"action":"wait","text":"Saved"} or {"action":"snapshot"})");
          require(!sequence[i].contains("timeoutMs"),
                  "A step has no timeoutMs of its own: give the sequence one");
          validated = looks(sequence[i]) || waits(sequence[i]) || asks(sequence[i])
                          ? step(sequence[i], deadline, true, elsewhere)
                          : action(sequence[i], deadline, false, true, elsewhere);
          elsewhere = elsewhere || sequence[i].at("action") == Json("tabs");
        } catch (const std::exception& error) {
          validated["error"] = failure("invalidAction", error.what());
        }
        if (!validated.at("ok").as_bool()) {
          out["error"] = validated.at("error");
          out["error"]["index"] = i;
          if (validated.contains("action")) out["action"] = validated.at("action");
          out["results"] = std::move(results);
          if (observation) fresh(out, deadline);
          return out;
        }
      }
      bool ok = true, uncertain = false;
      std::size_t completed = 0;
      const auto execution_deadline = observation ? reserve_observation(deadline) : deadline;
      // Input is followed by a look at the page when the sequence ends, or at the next snapshot.
      const auto looked = [&](std::size_t from) {
        return observation ||
               std::any_of(sequence.begin() + static_cast<std::ptrdiff_t>(from), sequence.end(),
                           [](const Json& step) { return looks(step) || names_control(step); });
      };
      bool armed = looked(0);
      if (armed) arm(execution_deadline);
      // `turned`: the input since the last look may have brought another page or part of one, where
      // a control of the same name is another control.
      bool link = false, input = false, turned = false;
      for (std::size_t i = 0; i < sequence.size(); ++i) {
        const bool look = looks(sequence[i]), last = i + 1 == sequence.size();
        Json came = Json::object{};
        if (turned && names_control(sequence[i])) {
          settle(link, execution_deadline, came);
          input = turned = false;
          if ((armed = looked(i + 1) || observation)) arm(execution_deadline);
        }
        if (look || waits(sequence[i]) || asks(sequence[i])) {
          Json seen = Json::object{};
          if (look && input) {
            settle(link, execution_deadline, seen);
            input = turned = false;
          }
          results[i] = step(sequence[i], execution_deadline, false);
          for (auto& [key, value] : seen.as_object()) (last ? out : results[i])[key] = value;
          if (look && !last && (armed = looked(i + 1))) arm(execution_deadline);
          // The last step's snapshot is the sequence's observation.
          if (look && last && results[i].contains("observation")) {
            out["observation"] = std::move(results[i]["observation"]);
            results[i].as_object().erase("observation");
            presented_ = true;
          }
        } else {
          results[i] = action(sequence[i], execution_deadline, false);
          input = true;
          const auto& op = sequence[i].at("action");
          const bool click = op == Json("click") || op == Json("doubleclick");
          link = click && refs_.links.contains(clicked_);
          turned = turned || click || op == Json("press") || op == Json("keyboard") ||
                   op == Json("mouse") || op == Json("navigate") || op == Json("dialog") ||
                   op == Json("select") || op == Json("check") || op == Json("uncheck");
        }
        for (auto& [key, value] : came.as_object())
          if (!results[i].contains(key)) results[i][key] = value;
        results[i]["status"] = results[i].at("ok").as_bool() ? "succeeded" : "failed";
        if (results[i].at("execution") == Json("completed")) ++completed;
        if (results[i].at("execution") == Json("outcomeUnknown")) uncertain = true;
        // A step that opened a dialog is done when the next one answers it.
        if (!results[i].at("ok").as_bool() && !last &&
            sequence[i + 1].at("action") == Json("dialog") &&
            results[i].at("execution") != Json("notSent") &&
            results[i].at("error").at("code") == Json("dialogOpen")) {
          if (results[i].at("execution") == Json("outcomeUnknown")) uncertain = false;
          ++completed;
          results[i]["ok"] = results[i]["delivered"] = true;
          results[i]["execution"] = "completed";
          results[i]["status"] = "succeeded";
          results[i].as_object().erase("error");
          continue;
        }
        if (!results[i].at("ok").as_bool()) {
          ok = false;
          out["error"] = results[i].at("error");
          out["error"]["index"] = i;
          if (results[i].contains("action")) out["action"] = results[i].at("action");
          for (const auto* key : {"dialogs", "closedPageId"})
            if (results[i].contains(key)) out[key] = results[i].at(key);
          results[i]["error"] = Json{{"code", out.at("error").at("code")},
                                     {"message", out.at("error").at("message")},
                                     {"detail", "See the sequence error"}};
          break;
        }
      }
      out["ok"] = ok;
      out["delivered"] = uncertain ? Json{} : Json(completed == sequence.size());
      out["execution"] = uncertain                      ? "outcomeUnknown"
                         : completed == sequence.size() ? "completed"
                         : completed                    ? "partial"
                                                        : "notSent";
      out["results"] = std::move(results);
      if (!ok && out.at("error").at("code") == Json("dialogOpen")) return out;
      if (presented_) return out;
      if (observation && armed && input && (completed || uncertain))
        settle(ok && link, execution_deadline, out);
    } catch (const std::exception& error) {
      out["error"] = failure("invalidAction", error.what());
    }
    if (observation) fresh(out, deadline);
    return out;
  }
  Json out{{"ok", false},
           {"delivered", false},
           {"execution", "notSent"},
           {"effect", "unverified"},
           {"completion", "unverified"}};
  if (args.contains("action") && args.at("action").is_string()) out["action"] = args.at("action");
  clicked_ = text(args, "ref");
  if (!prepare_only && args.contains("action") && names_control(args)) {
    auto chosen = args;
    std::string matched;
    try {
      const auto looking = observation ? reserve_observation(deadline) : deadline;
      for (const auto* key : {"ref", "source", "target"})
        if (named(args, key)) {
          chosen[key] = choose(args.at(key).as_string(),
                               std::string_view(key) == "ref" ? text(args, "action") : "", looking);
          if (!matched_.empty()) matched += (matched.empty() ? "" : "; ") + matched_;
          matched_.clear();
        }
    } catch (const Unfound& error) {
      out["error"] = failure(error.code, error.what());
      out["error"]["recovery"] = kNameAgain;
    } catch (const std::invalid_argument& error) {
      out["error"] = failure("invalidAction", error.what());
    } catch (const std::exception& error) {
      out["error"] = unread(out, "observationFailed", error.what(), deadline);
    }
    if (out.contains("error")) {
      if (observation && !out.contains("dialogs")) fresh(out, deadline);
      return out;
    }
    out = action(chosen, deadline, observation);
    if (!matched.empty()) out["matched"] = std::move(matched);
    return out;
  }
  bool dispatched = false;
  std::string tool;
  try {
    require(!args.contains("text"), "An action's text goes in value");
    keys(args,
         {"action",  "ref",    "value",  "key",        "values", "x",         "y",        "event",
          "button",  "deltaX", "deltaY", "steps",      "source", "target",    "from",     "to",
          "options", "expect", "accept", "promptText", "url",    "waitUntil", "timeoutMs"});
    const auto page = driver_.call("pages").at("activePageId").as_int();
    on_page(static_cast<int>(page));
    const auto op = args.at("action").as_string();
    Json fields = Json::object{};
    tool = op;
    if (args.contains("options")) {
      pointer_options(args.at("options"));
      require(op == "click" || op == "doubleclick" || op == "mouse" || op == "drag",
              "Options apply only to pointer actions");
      fields["options"] = args.at("options");
    }
    if (args.contains("expect")) {
      condition_keys(args.at("expect"));
      if (args.at("expect").contains("ref")) vet(args.at("expect").at("ref").as_string(), later);
    }
    // A sequence is checked before it starts: a name, or a ref of another tab, is looked up when
    // its step comes.
    const auto target = [&](const char* key) {
      const auto& ref = args.at(key).as_string();
      vet(ref, later);
      return prepare_only ? Json{} : resolve(ref);
    };
    if (args.contains("ref")) fields["target"] = target("ref");
    const std::set<std::string> targeted{"click",   "doubleclick", "fill",          "type",
                                         "clear",   "hover",       "focus",         "check",
                                         "uncheck", "select",      "scrollIntoView"};
    if (targeted.contains(op)) {
      require(args.contains("ref"), "This action requires a ref or a control's name");
      if (op == "doubleclick") tool = "double_click";
      if (op == "scrollIntoView") tool = "scroll_into_view";
      if (op == "fill" || op == "type") fields["text"] = args.at("value").as_string();
      if (op == "select") {
        require(args.contains("values"), "select takes values, a list such as [\"Large\"]");
        const auto& values = args.at("values").as_array();
        for (const auto& value : values) value.as_string();
        fields["values"] = args.at("values");
      }
    } else if (op == "press")
      fields["key"] = args.at("key").as_string();
    else if (op == "insertText") {
      tool = "insert_text";
      fields["text"] = args.at("value").as_string();
    } else if (op == "navigate") {
      fields["url"] = args.at("url").as_string();
      if (args.contains("waitUntil")) fields["waitUntil"] = args.at("waitUntil");
    } else if (op == "mouse" || op == "keyboard") {
      auto event = args.at("event").as_string();
      if (op == "mouse" && event == "doubleclick") {
        event = "click";
        fields["options"]["clickCount"] = 2;
      }
      fields["action"] = event;
      if (op == "mouse") {
        require(event == "move" || event == "down" || event == "up" || event == "click" ||
                    event == "wheel",
                "Unsupported mouse event");
        if (event == "move" || event == "click")
          require(args.contains("x") && args.contains("y"), "Mouse move/click requires x,y");
        if (event == "wheel")
          require(args.contains("x") == args.contains("y"), "A wheel's point needs both x and y");
        for (const auto* key : {"x", "y", "deltaX", "deltaY"})
          if (args.contains(key))
            require(args.at(key).is_number() && std::isfinite(args.at(key).as_double()),
                    "Pointer coordinates/deltas must be finite numbers");
        if (args.contains("steps"))
          require(args.at("steps").is_integer() && args.at("steps").as_int() >= 1 &&
                      args.at("steps").as_int() <= std::numeric_limits<int>::max(),
                  "Mouse steps must be a positive int");
        if (args.contains("button"))
          require(text(args, "button") == "left" || text(args, "button") == "right" ||
                      text(args, "button") == "middle",
                  "Unsupported pointer button");
      } else {
        require(event == "press" || event == "down" || event == "up" || event == "type" ||
                    event == "insertText",
                "Unsupported keyboard event");
        if (event == "type" || event == "insertText")
          args.at("value").as_string();
        else
          args.at("key").as_string();
      }
      for (const auto* name : {"x", "y", "key", "button", "deltaX", "deltaY", "steps"})
        if (args.contains(name)) fields[name] = args.at(name);
      if (args.contains("value")) fields["text"] = args.at("value");
    } else if (op == "drag") {
      if (args.contains("from") || args.contains("to")) {
        require(!args.contains("source") && !args.contains("target") && !args.contains("options"),
                "Coordinate drag takes from, to and steps");
        for (const auto* key : {"from", "to"}) {
          const auto& point = args.at(key);
          keys(point, {"x", "y"});
          for (const auto* axis : {"x", "y"})
            require(point.at(axis).is_number() && std::isfinite(point.at(axis).as_double()),
                    "Drag coordinates must be finite");
        }
        const auto steps = args.contains("steps") ? args.at("steps").as_int() : 20;
        require(steps >= 1 && steps <= std::numeric_limits<int>::max(),
                "Drag steps must be a positive int");
        fields = Json{{"from", args.at("from")}, {"to", args.at("to")}, {"steps", steps}};
        tool = "coordinate_drag";
      } else {
        fields["source"] = target("source");
        fields["target"] = target("target");
      }
    } else if (op == "dialog") {
      if (args.contains("accept")) args.at("accept").as_bool();
      if (args.contains("promptText")) args.at("promptText").as_string();
      fields = Json{
          {"fields", Json{{"action", "handle"},
                          {"accept", args.contains("accept") ? args.at("accept") : Json(true)}}}};
      if (args.contains("promptText")) fields["fields"]["promptText"] = args.at("promptText");
    } else
      throw std::invalid_argument("Unsupported UI action: " + op);
    // Without an observation to leave time for, a little of the deadline is still kept
    // back: a failed action asks whether a dialog is what stopped it.
    const auto action_deadline =
        observation ? reserve_observation(deadline)
                    : deadline - std::min(Timeout{100}, Timeout{remaining(deadline).count() / 10});
    remaining(action_deadline);
    if (prepare_only) {
      out["ok"] = true;
      return out;
    }
    if (op == "navigate") {
      refs_ = Refs{};
      reader_.baseline = Json{};
      reader_.scope = Json::object{};
    }
    // An action that is followed by an observation lets the page take the input in first.
    const bool settles = observation && !args.contains("expect") && op != "navigate" &&
                         op != "dialog" && op != "hover" && op != "focus" && op != "scrollIntoView";
    // A page with a dialog open is stopped: it takes no input and answers no question about
    // itself until the dialog is answered. Leaving it is still possible.
    if (op != "dialog" && op != "navigate") {
      auto open = dialogs(action_deadline);
      if (!open.empty()) {
        out["error"] = Json{{"code", "dialogOpen"},
                            {"message", "A dialog is open and the page waits for its answer"},
                            {"recovery",
                             "Answer it with the dialog action, then do this action again: nothing "
                             "was sent."}};
        out["dialogs"] = std::move(open);
        return out;
      }
    }
    if (settles) arm(action_deadline);
    dispatched = true;
    if (tool == "coordinate_drag") {
      bool held = false;
      try {
        invoke("mouse",
               Json{{"action", "move"},
                    {"x", fields.at("from").at("x")},
                    {"y", fields.at("from").at("y")}},
               action_deadline);
        // Mark before dispatch: an uncertain down may have held the button.
        held = true;
        invoke("mouse", Json{{"action", "down"}, {"button", "left"}}, action_deadline);
        invoke("mouse",
               Json{{"action", "move"},
                    {"x", fields.at("to").at("x")},
                    {"y", fields.at("to").at("y")},
                    {"steps", fields.at("steps")}},
               action_deadline);
        held = false;
        invoke("mouse", Json{{"action", "up"}, {"button", "left"}}, action_deadline);
      } catch (...) {
        if (held) try {
            invoke("mouse", Json{{"action", "up"}, {"button", "left"}}, action_deadline);
          } catch (...) {
          }
        throw;
      }
      out["result"] = Json{{"steps", fields.at("steps")}};
    } else {
      try {
        out["result"] = invoke(tool, fields, action_deadline);
      } catch (const CommandError& error) {
        // The page has replaced the ref's element. When nothing was sent, nothing is repeated:
        // the control holding the same place on the page now gets the action, once.
        const bool ticks = op == "check" || op == "uncheck";
        if ((!targeted.contains(op) && op != "drag") || error.code != "staleReference" ||
            (!error.not_sent && !ticks))
          throw;
        const auto original = std::current_exception();
        // Reading again gives the ref to the element that took the place of the one that left,
        // if exactly one did.
        try {
          survey(action_deadline);
        } catch (const std::exception&) {
          std::rethrow_exception(original);
        }
        for (const auto* key : {"ref", "source", "target"}) {
          if (!args.contains(key)) continue;
          const auto& alias = args.at(key).as_string();
          if (!refs_.targets.contains(alias)) std::rethrow_exception(original);
          fields[std::string_view(key) == "source" ? "source" : "target"] = resolve(alias);
        }
        if (error.not_sent) {
          out["result"] = invoke(tool, fields, action_deadline);
        } else if (invoke("get", Json{{"kind", "checked"}, {"target", fields.at("target")}},
                          action_deadline) != Json(op == "check")) {
          // The box was clicked and the page drew it anew: what the new one shows is the outcome.
          std::rethrow_exception(original);
        }
        out["relocated"] = true;
      }
    }
    out["ok"] = true;
    out["delivered"] = true;
    out["execution"] = "completed";
    if (op == "fill" || op == "type")
      kept(out, fields.at("target"), text(args, "value"), op == "fill", action_deadline);
    if (settles)
      settle((op == "click" || op == "doubleclick") && args.contains("ref") &&
                 refs_.links.contains(args.at("ref").as_string()),
             action_deadline, out);
    if (args.contains("expect")) {
      try {
        const auto checking = observation ? reserve_observation(deadline) : deadline;
        for (;;) {
          if (condition(args.at("expect"), checking)) {
            out["effect"] = "confirmed";
            break;
          }
          std::this_thread::sleep_for(std::min(Timeout{50}, remaining(checking)));
        }
      } catch (const std::exception& error) {
        out["ok"] = false;
        out["effect"] = "unconfirmed";
        out["error"] = unread(out, "conditionUnconfirmed", error.what(), deadline);
        if (out.contains("dialogs")) return out;
      }
    }
  } catch (const std::exception& error) {
    const auto* command = dynamic_cast<const CommandError*>(&error);
    // A coordinate drag is several commands: what is true of the one that failed says nothing
    // of those before it.
    const bool sent = dispatched && !(command && command->not_sent && tool != "coordinate_drag");
    if (sent) {
      out["execution"] = "outcomeUnknown";
      out["delivered"] = Json{};
    }
    out["error"] = failure(dispatched ? "actionFailed" : "invalidAction", error.what());
    if (command && !command->code.empty()) {
      out["error"]["code"] = command->code;
      if (!command->waiting_for.empty()) out["error"]["waitingFor"] = command->waiting_for;
      out["error"]["recovery"] = remedy(command->code, sent);
    }
    // A page that opened a dialog inside the action's own handler stays stopped until the
    // dialog is answered, so the action cannot report and an observation cannot be read.
    // Where the host has agents answer dialogs, say that this is what happened.
    if (dispatched && text(args, "action") != "dialog") {
      auto open = dialogs(deadline);
      if (!open.empty()) {
        out["error"]["code"] = "dialogOpen";
        out["error"]["message"] = "A dialog opened during the action and waits for an answer";
        out["error"]["recovery"] =
            sent
                ? "Answer it with the dialog action, then observe to see what the action did. In a "
                  "sequence the answer can be the next step."
                : "Answer it with the dialog action, then do this action again: nothing was sent.";
        out["dialogs"] = std::move(open);
        return out;
      }
    }
  }
  if (observation && !prepare_only) fresh(out, deadline);
  return out;
}
Json SimpleAgent::present(Json result, const Json& args) {
  if (!result.contains("snapshot")) return result;
  const auto format = text(args, "format", "full");
  if (format == "full") return result;
  if (format == "outline") {
    OutlineOptions outline;
    outline.interactive = args.contains("interactive") && args.at("interactive").as_bool();
    outline.urls = args.contains("urls") && args.at("urls").as_bool();
    outline.query = text(args, "query");
    if (args.contains("maxControls"))
      outline.max_controls = static_cast<std::size_t>(args.at("maxControls").as_int());
    if (args.contains("maxTextBytes"))
      outline.max_bytes = static_cast<std::size_t>(args.at("maxTextBytes").as_int());
    auto rendered = outline_observation(result.at("snapshot"), outline);
    auto shown = rendered.at("outline").as_string();
    Json out{{"ok", true},
             {"format", "outline"},
             {"revision", ++revision_},
             {"url", result.at("url")},
             {"title", result.at("title")},
             {"untrustedWebsiteData", true},
             {"controlCount", rendered.at("controlCount")},
             {"truncated", rendered.at("truncated")}};
    const auto url = result.at("url").is_string() ? result.at("url").as_string() : std::string{};
    if (!reader_.last.empty() && url != reader_.url) out["previousUrl"] = reader_.url;
    if (result.contains("closedPageId")) out["closedPageId"] = result.at("closedPageId");
    // What changed since the agent last read the same part of the page in the same form, whatever
    // else it looked at in between (a search, one part of the page). A page that mostly changed is
    // cheaper to read whole than as a list of changes, and says so with reset.
    const auto form = Json{{"page", observed_page_},
                           {"scope", reader_.scope},
                           {"interactive", outline.interactive},
                           {"urls", outline.urls},
                           {"query", outline.query},
                           {"maxControls", outline.max_controls},
                           {"maxTextBytes", outline.max_bytes}}
                          .dump();
    // At another address only what was read last still says where the agent comes from.
    if (url != reader_.url)
      std::erase_if(reader_.shown, [&](const auto& read) { return read.first != reader_.last; });
    const bool wanted = args.contains("delta") && args.at("delta").as_bool();
    bool changes = false;
    if (const auto read = reader_.shown.find(form); wanted && read != reader_.shown.end()) {
      auto difference = outline_changes(read->second, shown);
      if (difference.at("outline").as_string().size() * 10 < shown.size() * 7 ||
          difference.at("outline").as_string().empty()) {
        out["format"] = "changes";
        out["outline"] = std::move(difference.at("outline"));
        for (const auto* count : {"added", "removed", "unchanged"})
          out[count] = difference.at(count);
        changes = true;
      }
    }
    if (!changes) {
      out["outline"] = shown;
      if (wanted) out["reset"] = true;
    }
    reader_.shown[form] = std::move(shown);
    reader_.last = form;
    reader_.url = url;
    return out;
  }
  ObservationOptions options;
  options.interactive_only = true;
  // maxControls/maxTextBytes are optional caller limits; absent or 0 means no limit.
  options.max_nodes =
      args.contains("maxControls") ? static_cast<std::size_t>(args.at("maxControls").as_int()) : 0;
  options.max_text_bytes = args.contains("maxTextBytes")
                               ? static_cast<std::size_t>(args.at("maxTextBytes").as_int())
                               : 0;
  const auto lower = [](std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  const auto query = lower(text(args, "query"));
  auto scan_options = options;
  if (!query.empty()) {
    scan_options.max_nodes = 0;
    scan_options.max_text_bytes = 0;
  }
  auto compact = compact_observation(result.at("snapshot"), scan_options);
  Json::array controls, ancestors;
  std::size_t query_budget = options.max_text_bytes;
  const bool bounded = !query.empty() && options.max_text_bytes;
  const auto bound = [&](Json& root) {
    preorder(root, [&](Json& value) {
      if (!value.is_string()) return;
      const auto& source = value.as_string();
      auto count = std::min(source.size(), query_budget);
      while (count < source.size() && count &&
             (static_cast<unsigned char>(source[count]) & 0xc0) == 0x80)
        --count;
      if (count < source.size()) compact["truncated"] = true;
      query_budget -= count;
      value = source.substr(0, count);
    });
  };
  // Controls refer to their enclosing containers through one shared table; carry over only the
  // chains they use.
  constexpr auto none = std::numeric_limits<std::size_t>::max();
  const auto& table = compact.at("ancestors").as_array();
  std::vector<std::size_t> moved(table.size(), none);
  const auto adopt = [&](Json& node) {
    if (!node.contains("parent")) return;
    const auto first = static_cast<std::size_t>(node.at("parent").as_int());
    std::vector<std::size_t> chain;
    for (auto at = first; moved.at(at) == none;) {
      chain.push_back(at);
      if (!table[at].contains("parent")) break;
      at = static_cast<std::size_t>(table[at].at("parent").as_int());
    }
    for (auto at = chain.rbegin(); at != chain.rend(); ++at) {
      Json entry = table[*at];
      if (entry.contains("parent"))
        entry["parent"] = moved[static_cast<std::size_t>(entry.at("parent").as_int())];
      if (bounded)
        for (auto& [key, value] : entry.as_object())
          if (key != "index" && key != "parent") bound(value);
      moved[*at] = ancestors.size();
      ancestors.push_back(std::move(entry));
    }
    node["parent"] = moved[first];
  };
  for (auto node : compact.at("nodes").as_array()) {
    if (!node.contains("ref") || !node.contains("role")) continue;
    auto actions = actions_for(node);
    if (!query.empty() && lower(text(node, "name") + " " + text(node, "label") + " " +
                                text(node, "role") + " " + text(node, "placeholder"))
                                  .find(query) == std::string::npos)
      continue;
    if (options.max_nodes && controls.size() == options.max_nodes) {
      compact["truncated"] = true;
      break;
    }
    // Input values are unnecessary for control selection; passwords are also
    // redacted by the native snapshot and compact projection themselves.
    for (const auto* key : {"value", "text", "valueText"}) node.as_object().erase(key);
    if (bounded) {
      const auto identity_bytes = text(node, "role").size() + text(node, "ref").size();
      if (identity_bytes > query_budget) {
        compact["truncated"] = true;
        break;
      }
      query_budget -= identity_bytes;
      for (auto& [key, value] : node.as_object())
        if (key != "role" && key != "ref") bound(value);
    }
    adopt(node);
    node["actions"] = std::move(actions);
    controls.push_back(std::move(node));
  }
  compact["nodes"] = controls;
  compact["ancestors"] = ancestors;
  ObservationOptions context_options;
  auto context_nodes = compact_observation(result.at("snapshot"), context_options);
  Json::array context;
  for (const auto& node : context_nodes.at("nodes").as_array()) {
    const auto role = text(node, "role");
    if (role == "text" || role == "heading" || role == "status" || role == "alert") {
      const auto content = text(node, "text", text(node, "name"));
      if (!content.empty() && (query.empty() || lower(content).find(query) != std::string::npos))
        context.emplace_back(Json{{"role", role}, {"text", content}});
    }
  }
  Json out{
      {"ok", true},
      {"format", "compact"},
      {"revision", ++revision_},
      {"url", result.at("url")},
      {"title", result.at("title")},
      {"untrustedWebsiteData", true},
      {"context", std::move(context)},
      {"truncated", compact.at("truncated").as_bool() || context_nodes.at("truncated").as_bool()}};
  if (result.contains("closedPageId")) out["closedPageId"] = result.at("closedPageId");
  const Json scope{{"page", observed_page_},
                   {"scope", reader_.scope},
                   {"query", query},
                   {"maxControls", options.max_nodes},
                   {"maxTextBytes", options.max_text_bytes}};
  const bool delta = args.contains("delta") && args.at("delta").as_bool();
  if (delta && !compact_baseline_.is_null() && scope == compact_scope_) {
    out["changes"] = observation_diff(compact_baseline_, compact);
    // Native snapshot refs expire on every snapshot. Publish CURRENT aliases
    // explicitly instead of rebinding old aliases based on similar appearance.
    Json index = Json::object{};
    for (const auto& node : controls) {
      Json entry{{"role", node.at("role")}, {"name", text(node, "name")}};
      if (node.contains("label")) entry["label"] = node.at("label");
      index[node.at("ref").as_string()] = std::move(entry);
    }
    out["refIndex"] = std::move(index);
    out["reset"] = false;
  } else {
    out["controls"] = std::move(controls);
    out["ancestors"] = std::move(ancestors);
    out["reset"] = delta;
  }
  compact_baseline_ = std::move(compact);
  compact_scope_ = scope;
  return out;
}
Json SimpleAgent::observation_form(Json& prepared, bool remember) {
  auto presentation = prepared;
  const auto format = text(presentation, "format", "full");
  require(format == "full" || format == "compact" || format == "outline",
          "Unknown observation format");
  if (presentation.contains("delta"))
    require(!presentation.at("delta").as_bool() || format == "compact" || format == "outline",
            "Delta requires compact or outline format");
  // The outline an action or wait returns continues in the form the agent last asked for.
  if (remember && format == "outline") {
    reader_.options = Json::object{};
    for (const auto* key : {"interactive", "urls"})
      if (presentation.contains(key)) reader_.options[key] = presentation.at(key);
  }
  if (presentation.contains("query")) {
    presentation.at("query").as_string();
    require(format == "compact" || format == "outline", "Query requires compact or outline format");
  }
  for (const auto* key : {"interactive", "urls"})
    if (presentation.contains(key))
      require(!presentation.at(key).as_bool() || format == "outline",
              "interactive and urls require outline format");
  for (const auto* key :
       {"format", "query", "delta", "interactive", "urls", "maxControls", "maxTextBytes"})
    prepared.as_object().erase(key);
  return presentation;
}
Timeout SimpleAgent::default_timeout(const std::string& tool, const Json& args) {
  Timeout budget{5000};
  const auto add = [&](const Json& step) {
    if (!step.is_object() || !step.contains("action") || !step.contains("value") ||
        !step.at("action").is_string() || !step.at("value").is_string())
      return;
    budget += typing_time(step.at("action").as_string(),
                          Json{{"action", text(step, "event")}, {"text", step.at("value")}});
  };
  if (tool == "act" && args.contains("actions") && args.at("actions").is_array())
    for (const auto& step : args.at("actions").as_array()) add(step);
  else if (tool == "act")
    add(args);
  return std::min(budget, Timeout{300000});
}
Json SimpleAgent::call(const std::string& tool, const Json& args) {
  try {
    require(args.is_object(), "Arguments must be an object");
    const auto timeout = args.contains("timeoutMs") ? args.at("timeoutMs").as_int()
                                                    : default_timeout(tool, args).count();
    require(timeout >= 1 && timeout <= 300000, "timeoutMs must be in [1,300000]");
    auto prepared = args;
    const auto response = text(args, "response", "full");
    require(response == "full" || response == "compact" || response == "outline" ||
                response == "changes" || response == "delta" || response == "none",
            "Unsupported response policy");
    prepared.as_object().erase("response");
    Json presentation = Json::object{};
    observation_limits(prepared);
    if (tool == "observe") {
      presentation = observation_form(prepared, true);
    } else {
      const bool outlined = response == "outline" || response == "changes";
      presentation["format"] = response == "full" ? "full" : outlined ? "outline" : "compact";
      if (response == "delta" || response == "changes") presentation["delta"] = true;
      if (outlined)
        for (const auto& [key, value] : reader_.options.as_object()) presentation[key] = value;
      // The observation an action or wait returns takes observe's own limits, which bound only a
      // compact or outline one.
      for (const auto* key : {"maxControls", "maxTextBytes"})
        if (prepared.contains(key)) {
          require(
              response == "compact" || response == "delta" || outlined,
              "maxControls and maxTextBytes need a compact, outline, changes or delta response");
          presentation[key] = prepared.at(key);
          prepared.as_object().erase(key);
        }
    }
    const auto deadline = Clock::now() + Timeout{timeout};
    if (tool == "observe") {
      auto seen = present(observe(prepared, deadline), presentation);
      if (seen.contains("closedPageId")) driver_.closed_page_told();
      if (seen.contains("outline")) look(presentation);
      return seen;
    }
    Json result;
    step_form_ = Json{{"format", response == "full"                             ? "full"
                                 : response == "compact" || response == "delta" ? "compact"
                                                                                : "outline"}};
    presented_ = false;
    if (tool == "act")
      result = action(prepared, deadline, response != "none");
    else if (tool == "wait")
      result = wait(prepared, deadline, response != "none");
    else
      throw std::invalid_argument("Unknown simple agent tool: " + tool);
    // The controls an agent could have meant instead are in the outline it is about to read;
    // listing them again as JSON would cost more than the outline itself.
    if (text(presentation, "format") == "outline" && result.contains("error") &&
        result.at("error").is_object())
      result["error"].as_object().erase("alternatives");
    if (result.contains("observation") && !presented_) {
      try {
        result["observation"] = present(std::move(result["observation"]), presentation);
      } catch (const std::exception& error) {
        result.as_object().erase("observation");
        result["observationError"] = failure("observationFailed", error.what());
      }
    }
    return result;
  } catch (const std::exception& error) {
    Json out{{"ok", false}, {"completion", "unverified"}};
    out["error"] = tool == "observe"
                       ? unread(out, "invalidRequest", error.what(), Clock::now() + Timeout{1000})
                       : failure("invalidRequest", error.what());
    return out;
  }
}
}  // namespace suitecut
