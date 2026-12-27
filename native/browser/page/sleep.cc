// SPDX-License-Identifier: MIT
// Sleeping: a hidden page's renderer ends to give its memory back, and the
// page keeps its number, history and place in the session until a recovery
// loads it again. Host events only.
//
// The rule is that a sleep never loses what a person typed or was doing, so
// everything here that can't tell refuses. The page's own answers only ever
// add reasons to refuse: a page that lies about itself loses its own state.
#include "app/sleep_message.h"
#include "include/cef_navigation_entry.h"
#include "page/source.h"

namespace suitecut::browser {
namespace {
// How long after it was asked a renderer may still end. A page too busy to
// read the message by then goes on, since nobody waits for the answer.
constexpr double kEndWithinMs = 2000;
// How much later than that its end may be reported.
constexpr double kReportedWithinMs = 5000;

// What a document says of itself: controls that differ from what its markup
// set, and what plays. Shadow roots a script can reach are looked into.
constexpr char kLook[] = R"JS((()=>{
const out={edited:false,audible:false,media:false,window:false,pdf:false,notifies:false,
  x:0,y:0,title:'',history:''};
const written=e=>{
  const t=e.type;
  if(t==='file')return !!(e.files&&e.files.length);
  if(t==='checkbox'||t==='radio')return e.checked!==e.defaultChecked;
  if(t==='hidden'||t==='submit'||t==='button'||t==='reset'||t==='image')return false;
  if(e.value===e.defaultValue)return false;
  // The browser corrects some values (a range, a color): compare with one it corrected too.
  const same=document.createElement('input');
  for(const n of ['type','min','max','step','value','multiple'])
    if(e.hasAttribute(n))same.setAttribute(n,e.getAttribute(n));
  return same.value!==e.value;
};
const chosen=e=>{
  const options=[...e.options];
  if(e.multiple)return options.some(o=>o.selected!==o.defaultSelected);
  const own=options.filter(o=>o.defaultSelected);
  const first=own.length?own[own.length-1]
    :e.size>1?null:options.find(o=>!o.disabled&&!(o.parentElement&&o.parentElement.disabled))||null;
  const now=e.selectedIndex<0?null:options[e.selectedIndex];
  return now!==first;
};
const roots=[document];
for(let i=0;i<roots.length;i++)for(const e of roots[i].querySelectorAll('*')){
  if(e.shadowRoot)roots.push(e.shadowRoot);
  switch(e.localName){
    case 'input':if(written(e))out.edited=true;break;
    case 'textarea':if(e.value!==e.defaultValue)out.edited=true;break;
    case 'select':if(chosen(e))out.edited=true;break;
    case 'video':case 'audio':
      if(e.ended||e.muted||!(e.volume>0))break;
      if(!e.paused)out.audible=true;else if(e.currentTime>0)out.media=true;
  }
}
if(window.speechSynthesis&&speechSynthesis.speaking)out.audible=true;
if(document.pictureInPictureElement||
   (window.documentPictureInPicture&&documentPictureInPicture.window))out.window=true;
if(document.contentType==='application/pdf')out.pdf=true;
if(window.Notification&&Notification.permission==='granted')out.notifies=true;
// Only state that JSON carries whole. Anything else is better missing than changed.
const plain=v=>v===null||typeof v==='string'||typeof v==='boolean'||Number.isFinite(v)||
  (Array.isArray(v)?v.every(plain):typeof v==='object'&&
    Object.getPrototypeOf(v)===Object.prototype&&Object.values(v).every(plain));
try{if(self===top&&history.state!==null&&plain(history.state))
  out.history=JSON.stringify(history.state)}catch{}
if(history.scrollRestoration!=='manual'){out.x=scrollX;out.y=scrollY}
out.title=String(document.title);
return out;
})())JS";

// A page may have a dispatchEvent of its own, which this is not for.
#define SUITECUT_DISPATCH "EventTarget.prototype.dispatchEvent.call(window,"
// What a page is told when it is left, first as a question and then for good.
// Chromium shows no dialog that a page opens in either.
#define SUITECUT_NO_DIALOGS(body)                                                \
  "(()=>{const own=['alert','confirm','prompt'].map(name=>[name,window[name]]);" \
  "for(const [name] of own)window[name]=()=>undefined;"                          \
  "try{" body "}finally{for(const [name,dialog] of own)window[name]=dialog}})()"
// True if the page would have a person asked whether to leave it.
constexpr char kAsk[] = SUITECUT_NO_DIALOGS(
    "const "
    "e=document.createEvent('BeforeUnloadEvent');e.initEvent('beforeunload',false,true)"
    ";" SUITECUT_DISPATCH "e);return e.defaultPrevented||!!e.returnValue");
constexpr char kLeave[] =
    SUITECUT_NO_DIALOGS(SUITECUT_DISPATCH "new PageTransitionEvent('pagehide',{persisted:false}))");
#undef SUITECUT_NO_DIALOGS
// And that it stays after all, as one that comes back is.
constexpr char kReturn[] =
    SUITECUT_DISPATCH "new PageTransitionEvent('pageshow',{persisted:true}));undefined";
#undef SUITECUT_DISPATCH

// The same for what no document holds, over every object of kKinds in a
// frame's world: a player never put in the page, a call, a recording, a wake
// lock, a device.
constexpr const char* kKinds[] = {
    "EventTarget.prototype",
    // Absent where the page may use no such device.
    "typeof USBDevice==='function'?USBDevice.prototype:undefined",
};
constexpr char kObjects[] = R"JS(function(){
const out={audible:false,player:false,capturing:false,media:false,call:false,awake:false,
  worker:false,device:false};
const is=(o,name)=>typeof globalThis[name]==='function'&&o instanceof globalThis[name];
const reads={
  HTMLMediaElement:o=>{
    if(o.ended||o.muted||!(o.volume>0))return;
    if(!o.paused)out.audible=out.player=true;else if(o.currentTime>0)out.media=true;
  },
  AudioContext:o=>{if(o.state==='running')out.audible=true;},
  MediaStreamTrack:o=>{if(o.readyState==='live')out.capturing=true;},
  MediaRecorder:o=>{if(o.state!=='inactive')out.capturing=true;},
  RTCPeerConnection:o=>{if(o.signalingState!=='closed')out.call=true;},
  WakeLockSentinel:o=>{if(!o.released)out.awake=true;},
  SharedWorker:()=>{out.worker=true;},
  BluetoothDevice:o=>{if(o.gatt&&o.gatt.connected)out.device=true;},
  HIDDevice:o=>{if(o.opened)out.device=true;},
  SerialPort:o=>{if(o.readable||o.writable)out.device=true;},
  USBDevice:o=>{if(o.opened)out.device=true;},
};
const names=Object.keys(reads);
for(const o of this){
  const name=is(o,'Node')?(is(o,'HTMLMediaElement')?names[0]:null):names.find(n=>is(o,n));
  // A class's prototype is in the list too, and throws when read as an object of it.
  if(name&&!Object.prototype.hasOwnProperty.call(o,'constructor'))reads[name](o);
}
return out;
})JS";

Dict Parsed(const std::string& json) {
  const auto value = CefParseJSON(json, JSON_PARSER_RFC);
  const auto dict = value ? value->GetDictionary() : nullptr;
  // An owned copy: the parsed value's dictionaries go with it.
  return dict ? dict->Copy(false) : nullptr;
}
// A Runtime reply's result, or null for a script that threw.
Dict ResultOf(const std::string& json) {
  const auto reply = Parsed(json);
  if (!reply || reply->HasKey("exceptionDetails") || reply->GetType("result") != VTYPE_DICTIONARY)
    return nullptr;
  return reply->GetDictionary("result")->Copy(false);
}
Dict ValueOf(const std::string& json) {
  const auto result = ResultOf(json);
  return result && result->GetType("value") == VTYPE_DICTIONARY
             ? result->GetDictionary("value")->Copy(false)
             : nullptr;
}
std::string ObjectOf(const Dict& remote) {
  return remote && remote->GetType("objectId") == VTYPE_STRING
             ? remote->GetString("objectId").ToString()
             : "";
}
double NumberOf(const Dict& dict, const char* key) {
  return dict->GetType(key) == VTYPE_INT      ? dict->GetInt(key)
         : dict->GetType(key) == VTYPE_DOUBLE ? dict->GetDouble(key)
                                              : 0;
}
}  // namespace

// One look at a page, frame by frame. |deep| is a sleep's: it asks more and
// refuses what does not answer, where a listing leaves a frame out.
struct Source::Look {
  bool deep = false;
  bool players = false;             // a listing's search for a player that only a script holds
  std::vector<std::string> frames;  // one before those in it
  std::size_t next = 0;
  std::set<std::string> pdfs;  // those that show a PDF which keeps nothing awake
  suitecut::PageActivity::State state;
  std::string busy;  // a reason besides |state|
  double x = 0, y = 0;
  std::string title, history;
};

auto Source::OnMediaAccessChange(CefRefPtr<CefBrowser> browser, bool video, bool audio) -> void {
  if (auto tab = AdoptedTab(browser)) return tab->OnMediaAccessChange(browser, video, audio);
  activity_.Captures(video || audio);
  TellActivity();
}

// Sees every input that reaches the page, a person's and an agent's.
auto Source::NoteInput(const std::string& method, const Dict& params) -> void {
  activity_.Traced(method);
  if (method == "Input.insertText" || method == "Input.imeSetComposition" ||
      method == "DOM.setFileInputFiles") {
    NoteWritten();
  } else if (method == "Input.dispatchDragEvent") {
    if (params && params->GetString("type") == "drop") NoteWritten();
  } else if (method == "Input.dispatchKeyEvent") {
    if (params && suitecut::PageActivity::KeyWrites(
                      params->GetString("type"), params->GetString("key"),
                      params->GetString("text"), static_cast<int>(NumberOf(params, "modifiers"))))
      NoteWritten();
  }
}

auto Source::NoteWritten() -> void {
  activity_.Written();
  TellActivity();
}

auto Source::NoteRequest(const std::string& method, const Dict& data, const std::string& session)
    -> void {
  if (!HostEventsEnabled()) return;
  if (method == "Network.dataReceived" || method == "Network.responseReceived")
    return activity_.Answered(session, data->GetString("requestId"), Now());
  const auto id = data->GetString("requestId").ToString();
  if (method == "Network.requestWillBeSent") {
    // A beacon is sent on by the browser whatever becomes of its page.
    if (data->GetString("type") == "Ping") return;
    const auto request = data->GetDictionary("request");
    if (request)
      activity_.Began(session, id, request->GetString("method"), data->GetString("frameId"),
                      data->GetString("loaderId"));
  } else if (method == "Network.loadingFinished" || method == "Network.loadingFailed") {
    activity_.Ended(session, id);
  } else if (method == "Target.detachedFromTarget") {
    activity_.SessionEnded(data->GetString("sessionId"));
  }
}

auto Source::TellActivity() -> void {
  if (!HostEventsEnabled() || !activity_.Changed()) return;
  const auto now = activity_.Now();
  auto fields = CefDictionaryValue::Create();
  fields->SetBool("audible", now.audible);
  fields->SetBool("capturing", now.capturing);
  fields->SetBool("edited", now.edited);
  HostEvent("activity", fields);
}

// {"command":"host","action":"activity"}: what the page says now, for a
// listing: {audible, capturing, edited}.
auto Source::ActivityCommand(int id) -> void {
  auto look = std::make_shared<Look>();
  if (dialogs_ && dialogs_->Size()) {
    Complete(id, false, "The page is stopped in a dialog");
    return;
  }
  for (const auto& [frame, state] : frame_states_) look->frames.push_back(frame);
  LookAtFrame(id, look);
}

// The rules a sleep command brings; one it leaves out is as SleepRules has it.
auto Source::SleepRulesFrom(const Dict& message) -> bool {
  sleep_rules_ = {};
  for (const auto& [key, ms] : {std::pair{"soundMs", &sleep_rules_.sound_ms},
                                std::pair{"answerMs", &sleep_rules_.answer_ms},
                                std::pair{"settleMs", &sleep_rules_.settle_ms},
                                std::pair{"leaveMs", &sleep_rules_.leave_ms}}) {
    if (!message->HasKey(key)) continue;
    *ms = NumberOf(message, key);
    if (!(*ms >= 0) ||
        (message->GetType(key) != VTYPE_INT && message->GetType(key) != VTYPE_DOUBLE))
      return false;
  }
  if (!message->HasKey("ignore")) return true;
  const auto ignore = message->GetList("ignore");
  for (std::size_t i = 0; ignore && i < ignore->GetSize(); ++i) {
    const auto name = ignore->GetString(i).ToString();
    bool* const rule = name == "changes"         ? &sleep_rules_.changes
                       : name == "notifications" ? &sleep_rules_.notifications
                       : name == "pdf"           ? &sleep_rules_.pdf
                       : name == "paused"        ? &sleep_rules_.paused
                                                 : nullptr;
    if (!rule) return false;
    *rule = false;
  }
  return ignore != nullptr;
}

// {"command":"host","action":"sleep", ...rules}: ends the page's renderer if
// nothing in it would be lost: {"sleeping":true,"title"}, or
// {"sleeping":false,"reason"}.
auto Source::SleepCommand(int id, const Dict& message) -> void {
  if (sleeping_.operation && operations_.Contains(sleeping_.operation))
    return StayAwake(id, "a command is running on it");
  if (!SleepRulesFrom(message))
    return Complete(id, false,
                    "A sleep's rules are soundMs, answerMs, settleMs, leaveMs and ignore");
  if (auto reason = SleepRefusal(id, activity_.Known()); !reason.empty())
    return StayAwake(id, reason);
  const auto url = browser_->GetMainFrame()->GetURL().ToString();
  if (!url.starts_with("http://") && !url.starts_with("https://") && !url.starts_with("file://"))
    return StayAwake(id, "its document can't be loaded again");
  // Unknown until CEF names the entry, which it does within the call.
  auto posted = std::make_shared<std::optional<bool>>();
  VisitCurrentEntry([posted](CefRefPtr<CefNavigationEntry> entry) {
    if (entry && entry->IsValid()) *posted = entry->HasPostData();
  });
  if (posted->value_or(true)) return StayAwake(id, "loading it again would send a form again");
  auto look = std::make_shared<Look>();
  look->deep = true;
  // The page's own document first: it has the better reasons.
  if (frame_states_.contains(main_frame_id_)) look->frames.push_back(main_frame_id_);
  for (std::size_t next = 0; next < look->frames.size(); ++next)
    for (const auto& [frame, state] : frame_states_)
      if (state.parent == look->frames[next]) look->frames.push_back(frame);
  // One whose parent is not known counts too.
  for (const auto& [frame, state] : frame_states_)
    if (std::ranges::find(look->frames, frame) == look->frames.end()) look->frames.push_back(frame);
  if (look->frames.empty()) return StayAwake(id, "its frames are unknown");
  LookAtFrame(id, look);
}

auto Source::StayAwake(int id, const std::string& reason) -> void {
  auto reply = CefDictionaryValue::Create();
  reply->SetBool("sleeping", false);
  reply->SetString("reason", reason);
  Complete(id, true, "", Json(reply));
}

// What the engine knows by itself that keeps the page awake, or "".
auto Source::SleepRefusal(int id, const suitecut::PageActivity::State& state) const -> std::string {
  if (!ready_ || !browser_ || renderer_failed_) return "it shows no live page";
  if (browser_->IsLoading()) return "it is loading";
  if (load_failed_) return "its last load failed";
  if ((dialogs_ && dialogs_->Size()) || (person_prompts_ && person_prompts_->Size()))
    return "a question is open in it";
  for (const int other : operations_.Ids())
    if (other != id && !bookkeeping_operations_.contains(other))
      return "a command is running on it";
  if (engine_.downloads()->Active(page_id_)) return "a download from it is under way";
  const auto recordings = engine_.recordings();
  if (recordings->HasRecording(page_id_) || recordings->NeedsFrame(page_id_) ||
      recordings->NeedsFrame(page_id_, true) || recordings->NeedsAudio(page_id_))
    return "it is being recorded";
#if defined(OS_LINUX) || defined(__APPLE__)
  if (engine_.streaming()->NeedsFrame(page_id_) || engine_.streaming()->NeedsAudio(page_id_))
    return "it is being streamed";
#endif
  if (frame_transport_enabled_ || layer_attached_) return "a view shows it";
#if defined(__APPLE__)
  if (surface_output_) return "a view shows it";
#endif
  if (activity_.Tracing() || browser_->GetHost()->HasDevTools()) return "it is being traced";
  if (state.capturing) return "it has a camera, a microphone or a recording";
  if (state.edited) return "something was typed or changed in it";
  if (activity_.Sending(sleep_rules_.answer_ms, Now())) return "it is sending something";
  if (sleep_rules_.changes && activity_.ChangedUnseen(sleep_rules_.settle_ms))
    return "it changed its title or icon in the background";
  return "";
}

// Looks at |look|'s next frame, and after the last says what was seen.
// Whether |frame| is somewhere in one of |outer|. What is in a PDF is Chromium's
// viewer of it, which no script can look into.
auto Source::InFrames(std::string frame, const std::set<std::string>& outer) const -> bool {
  for (auto depth = frame_states_.size(); depth && !outer.empty(); --depth) {
    const auto found = frame_states_.find(frame);
    if (found == frame_states_.end()) return false;
    frame = found->second.parent;
    if (outer.contains(frame)) return true;
  }
  return false;
}

auto Source::LookAtFrame(int id, std::shared_ptr<Look> look) -> void {
  const auto refuse = [this, id, look](const char* reason) {
    if (look->deep) return StayAwake(id, reason);
    ++look->next;
    LookAtFrame(id, look);
  };
  if (look->next >= look->frames.size()) {
    if (!look->deep && !look->players && !look->state.audible && activity_.Sounding()) {
      if (activity_.SearchDue(Now())) {
        look->players = true;
        look->next = 0;
        activity_.Searched(Now());
        LookAtFrame(id, look);
        return;
      }
      look->state.audible = true;
    }
    activity_.Looked(look->state, Now());
    TellActivity();
    const auto now = activity_.Now();
    if (!look->deep) {
      auto reply = CefDictionaryValue::Create();
      reply->SetBool("audible", now.audible);
      reply->SetBool("capturing", now.capturing);
      reply->SetBool("edited", now.edited);
      Complete(id, true, "", Json(reply));
      return;
    }
    if (now.audible) return StayAwake(id, "it is playing sound");
    if (!look->busy.empty()) return StayAwake(id, look->busy);
    if (activity_.SoundedWithin(sleep_rules_.sound_ms, Now()))
      return StayAwake(id, "it played sound a moment ago");
    LookAtTargets(id, look);
    return;
  }
  const auto frame = frame_states_.find(look->frames[look->next]);
  if (frame == frame_states_.end()) {
    // It went since. What was in it went with it.
    ++look->next;
    LookAtFrame(id, look);
    return;
  }
  if (InFrames(frame->first, look->pdfs)) {
    ++look->next;
    LookAtFrame(id, look);
    return;
  }
  const int context = frame->second.context;
  if (!context || frame->second.crashed) return refuse("a frame in it can't be read");
  const auto session = frame->second.session;
  const bool main = frame->first == main_frame_id_;
  // Complete releases what the look held in the page.
  evaluation_groups_[id].insert(session);
  if (look->players) return LookAtObjects(id, look, context, session);
  auto params = CefDictionaryValue::Create();
  params->SetString("expression", kLook);
  params->SetInt("contextId", context);
  params->SetBool("returnByValue", true);
  DevTools(
      id, "Runtime.evaluate", params,
      [this, id, look, name = frame->first, context, session, main, refuse](
          bool, const std::string& json) {
        const auto seen = ValueOf(json);
        if (!seen) return refuse("a frame in it can't be read");
        look->state.edited |= seen->GetBool("edited");
        look->state.audible |= seen->GetBool("audible");
        if (seen->GetBool("media") && sleep_rules_.paused)
          look->busy = "something in it was paused part way";
        if (seen->GetBool("window")) look->busy = "a window of it floats over the others";
        if (look->deep && seen->GetBool("pdf")) {
          // As in Chrome: what was filled in or scrolled to in a PDF is not kept.
          if (sleep_rules_.pdf) return StayAwake(id, "it shows a PDF");
          look->pdfs.insert(name);
        }
        if (main) {
          if (seen->GetBool("notifies") && sleep_rules_.notifications)
            look->busy = "it may show notifications";
          look->x = NumberOf(seen, "x");
          look->y = NumberOf(seen, "y");
          look->title = seen->GetString("title");
          look->history = seen->GetString("history");
        }
        if (look->deep) return LookAtObjects(id, look, context, session);
        ++look->next;
        LookAtFrame(id, look);
      },
      session);
}

auto Source::LookAtObjects(int id, std::shared_ptr<Look> look, int context,
                           const std::string& session, std::size_t kind) -> void {
  const auto next = [this, id, look, context, session, kind] {
    if (look->deep && kind + 1 < std::size(kKinds))
      return LookAtObjects(id, look, context, session, kind + 1);
    look->next = look->players && look->state.audible ? look->frames.size() : look->next + 1;
    LookAtFrame(id, look);
  };
  const auto refuse = [this, id, look, next] {
    if (!look->deep) return next();
    StayAwake(id, "a frame in it can't be read");
  };
  const auto group = "suitecut-automation-" + std::to_string(id);
  auto params = CefDictionaryValue::Create();
  params->SetString("expression", kKinds[kind]);
  params->SetInt("contextId", context);
  params->SetString("objectGroup", group);
  DevTools(
      id, "Runtime.evaluate", params,
      [this, id, look, session, group, kind, refuse, next](bool, const std::string& json) {
        const auto result = ResultOf(json);
        const auto prototype = ObjectOf(result);
        if (kind && result && result->GetString("type") == "undefined") return next();
        if (prototype.empty()) return refuse();
        auto params = CefDictionaryValue::Create();
        params->SetString("prototypeObjectId", prototype);
        params->SetString("objectGroup", group);
        DevTools(
            id, "Runtime.queryObjects", params,
            [this, id, look, session, refuse, next](bool, const std::string& json) {
              const auto reply = Parsed(json);
              const auto objects = reply ? ObjectOf(reply->GetDictionary("objects")) : "";
              if (objects.empty()) return refuse();
              auto params = CefDictionaryValue::Create();
              params->SetString("objectId", objects);
              params->SetString("functionDeclaration", kObjects);
              params->SetBool("returnByValue", true);
              DevTools(
                  id, "Runtime.callFunctionOn", params,
                  [this, look, refuse, next](bool, const std::string& json) {
                    const auto seen = ValueOf(json);
                    if (!seen) return refuse();
                    if (look->players) {
                      // Not a script's own mixer, which many a page leaves running in silence.
                      look->state.audible |= seen->GetBool("player");
                      return next();
                    }
                    // Not |state|, which a listing's lighter look would then take back.
                    if (seen->GetBool("audible")) look->busy = "it is playing sound";
                    if (seen->GetBool("capturing"))
                      look->busy = "it has a camera, a microphone or a recording";
                    if (seen->GetBool("media") && sleep_rules_.paused)
                      look->busy = "something in it was paused part way";
                    if (seen->GetBool("call")) look->busy = "a call is open in it";
                    if (seen->GetBool("awake")) look->busy = "it keeps the screen awake";
                    if (seen->GetBool("worker")) look->busy = "it uses a shared worker";
                    if (seen->GetBool("device")) look->busy = "it is connected to a device";
                    next();
                  },
                  session);
            },
            session);
      },
      session);
}

// Other pages that would notice: one that opened this one or was opened by
// it, one that shares a worker with it, and one that loads by its origin's
// service worker, which may run in this page's process. A page that has loaded
// gets that worker started again when it next needs it, as in Chrome.
auto Source::LookAtTargets(int id, std::shared_ptr<Look> look) -> void {
  DevTools(
      id, "Target.getTargetInfo", CefDictionaryValue::Create(),
      [this, id, look](bool, const std::string& json) {
        const auto reply = Parsed(json);
        const auto info = reply ? reply->GetDictionary("targetInfo") : nullptr;
        const auto own = info ? info->GetString("targetId").ToString() : "";
        const auto context = info ? info->GetString("browserContextId").ToString() : "";
        if (own.empty() || context.empty()) return StayAwake(id, "other pages can't be listed");
        DevTools(
            id, "Target.getTargets", CefDictionaryValue::Create(),
            [this, id, look, own, context](bool, const std::string& json) {
              const auto reply = Parsed(json);
              const auto infos = reply ? reply->GetList("targetInfos") : nullptr;
              if (!infos) return StayAwake(id, "other pages can't be listed");
              std::set<std::string> origins, pages;
              for (const auto& [frame, state] : frame_states_)
                if (const auto origin = OriginOf(state.url); !origin.empty())
                  origins.insert(origin);
              for (std::size_t i = 0; i < infos->GetSize(); ++i) {
                const auto target = infos->GetDictionary(i);
                if (!target || target->GetString("type") != "page") continue;
                pages.insert(target->GetString("targetId"));
              }
              for (std::size_t i = 0; i < infos->GetSize(); ++i) {
                const auto target = infos->GetDictionary(i);
                if (!target) continue;
                const auto type = target->GetString("type").ToString();
                const auto opener = target->GetString("openerId").ToString();
                const auto origin = OriginOf(target->GetString("url"));
                if (type == "page" && !opener.empty() &&
                    (target->GetType("canAccessOpener") != VTYPE_BOOL ||
                     target->GetBool("canAccessOpener")) &&
                    (opener == own ||
                     (target->GetString("targetId") == own && pages.contains(opener))))
                  return StayAwake(id, "it and another open page can reach each other");
                if (target->GetString("browserContextId") != context || !origins.contains(origin))
                  continue;
                if (type == "shared_worker" ||
                    (type == "service_worker" && engine_.LoadsFrom(page_id_, origin)))
                  return StayAwake(id, "it shares a worker with other pages");
              }
              AskRenderer(id, look);
            },
            "");
      },
      "");
}

auto Source::AskRenderer(int id, const std::shared_ptr<Look>& look) -> void {
  const auto frame = frame_states_.find(main_frame_id_);
  if (frame == frame_states_.end()) return StayAwake(id, "its frames are unknown");
  sleeping_ = {
      id, 0, 0, look->title, {look->x, look->y, frame->second.url, look->history, ""}, look->pdfs};
  if (!SendSleep(false)) CallSleepOff("the time to look at it ran out");
}

// Whether the sleep command still waits long enough for an answer.
auto Source::SendSleep(bool now) -> bool {
  const auto operation = operations_.Get(sleeping_.operation);
  const auto frame = browser_ ? browser_->GetMainFrame() : nullptr;
  if (!operation || !frame) return false;
  const double left =
      operation->deadline_ms > 0 ? operation->deadline_ms - Now() - 250 : kEndWithinMs;
  const double within = std::min(kEndWithinMs, left);
  if (within < 100) return false;
  // From here the renderer may end only because it was asked to.
  if (now) sleeping_.until = Now() + within + kReportedWithinMs;
  auto message = CefProcessMessage::Create(suitecut::kSleepMessage);
  const auto asked = message->GetArgumentList();
  asked->SetDouble(0, suitecut::SleepClock() + within);
  asked->SetInt(1, sleeping_.operation);
  asked->SetBool(2, now);
  frame->SendProcessMessage(PID_RENDERER, message);
  return true;
}

auto Source::SleepMessage(CefProcessId sender, const CefRefPtr<CefProcessMessage>& message)
    -> bool {
  if (sender != PID_RENDERER || message->GetName() != suitecut::kSleepAnswer) return false;
  const auto told = message->GetArgumentList();
  const int id = told->GetInt(0);
  const bool left = told->GetBool(1), late = told->GetBool(2), alone = told->GetBool(3);
  // However late this is, the page was told that it goes and is still there.
  if (left) ReturnToPage();
  if (id != sleeping_.operation) return true;
  std::string reason;
  if (late)
    reason = "it was too busy to answer";
  else if (!alone)
    reason = "its process holds another page";
  else  // The look took a while, and the page went on meanwhile.
    reason = SleepRefusal(id, activity_.Now());
  if (reason.empty() && !left && operations_.Contains(id))
    AskPage();
  else
    CallSleepOff(reason);
  return true;
}

auto Source::CallSleepOff(const std::string& reason) -> void {
  const int id = std::exchange(sleeping_, {}).operation;
  ForgetNote();
  if (operations_.Contains(id)) StayAwake(id, reason);
}

// Runs |script| in the page's frames, those of its own process or all, and
// calls |done| with each one's answer, null if it has none.
auto Source::TellFrames(const char* script, bool all, std::function<void(Dict)> done) -> int {
  std::vector<std::pair<int, std::string>> frames;
  for (const auto& [frame, state] : frame_states_)
    if (state.context && !state.crashed && (all || state.session.empty()) &&
        !InFrames(frame, sleeping_.pdfs))
      frames.emplace_back(state.context, state.session);
  const int id = sleeping_.operation;
  for (const auto& [context, session] : frames) {
    auto params = CefDictionaryValue::Create();
    params->SetString("expression", script);
    params->SetInt("contextId", context);
    params->SetBool("silent", true);
    DevTools(
        id, "Runtime.evaluate", params,
        [this, id, done](bool, const std::string& json) {
          if (sleeping_.operation == id) done(ResultOf(json));
        },
        session);
  }
  return static_cast<int>(frames.size());
}

// A page may object to being left, and then a person would be asked. Most
// pages that listen for it only do so in case, so it takes the question to
// tell. It comes last: a page may take it for the end.
auto Source::AskPage() -> void {
  // A page still in the grace after its last command counts as seen: hiding it
  // is a visibilitychange, which a page may save by.
  if (hide_unneeded_) SetPageHidden(true);
  auto left = std::make_shared<int>(0);
  *left = TellFrames(kAsk, true, [this, left](const Dict& answer) {
    if (!answer || answer->GetType("value") != VTYPE_BOOL)
      return CallSleepOff("a frame in it can't be read");
    if (answer->GetBool("value")) return CallSleepOff("it asks before it is left");
    if (--*left) return;
    // Either event may have made the page save what it holds.
    const auto refusal = SleepRefusal(sleeping_.operation, activity_.Now());
    refusal.empty() ? LeaveNote() : CallSleepOff(refusal);
  });
  if (!*left) CallSleepOff("its frames are unknown");
}

// Chromium keeps a history entry's state in the renderer that shows it. So the
// document that wakes the page is given it before any script of its own runs,
// and is told that it was discarded, as in Chrome. The script for that is put
// there while a renderer can still tell its name, and stays through the sleep.
auto Source::LeaveNote() -> void {
  ForgetNote();
  const auto quoted = [](const std::string& text) {
    auto value = CefValue::Create();
    value->SetString(text);
    return CefWriteJSON(value, JSON_WRITER_DEFAULT).ToString();
  };
  const auto& left = sleeping_.left;
  auto params = CefDictionaryValue::Create();
  params->SetString(
      "source",
      "if(self===top&&location.href===" + quoted(left.url) +
          "){Object.defineProperty(document,'wasDiscarded',{value:true,"
          "configurable:true,enumerable:true});" +
          (left.state.empty() ? ""
                              : "if(history.state===null)history.replaceState(JSON.parse(" +
                                    quoted(left.state) + "),'')") +
          "}");
  SettingsReadCommand("Page.addScriptToEvaluateOnNewDocument", params, "",
                      [this, id = sleeping_.operation](bool ok, const std::string& json) {
                        const auto reply = ok ? Parsed(json) : nullptr;
                        if (reply) note_ = reply->GetString("identifier");
                        if (sleeping_.operation != id) return ForgetNote();
                        if (note_.empty()) return CallSleepOff("its state can't be kept");
                        LeavePage();
                      });
}

// That script is for one document: a later visit to the same URL is a new one.
// Not to be called as that document commits, though: Chromium takes commands
// while the engine's own bootstrap holds it, before the scripts it has to run.
// Its name is kept until Chromium has removed it, which a page without a
// renderer may not do.
auto Source::ForgetNote() -> void {
  if (note_.empty()) return;
  auto params = CefDictionaryValue::Create();
  params->SetString("identifier", note_);
  SettingsReadCommand("Page.removeScriptToEvaluateOnNewDocument", params, "",
                      [this, name = note_](bool ok, const std::string&) {
                        if (ok && note_ == name) note_.clear();
                      });
}

// Tells the page that it goes, by the events a page that is left gets: many
// save by them, or say goodbye to their server. Only a page that will sleep is
// told. A frame of another process is told by Chromium when its page goes.
auto Source::LeavePage() -> void {
  const int id = sleeping_.operation;
  if (!sleep_rules_.leave_ms) return LeftPage();
  told_to_leave_ = true;
  sleeping_.leaving = TellFrames(kLeave, false, [this](const Dict&) {
    if (sleeping_.leaving && !--sleeping_.leaving) LeftPage();
  });
  if (!sleeping_.leaving) return LeftPage();
  CefPostDelayedTask(TID_UI, new Task([self = CefRefPtr<Source>(this), id] {
                       if (self->sleeping_.operation == id && self->sleeping_.leaving)
                         self->LeftPage();
                     }),
                     static_cast<int64_t>(sleep_rules_.leave_ms));
}

auto Source::LeftPage() -> void {
  sleeping_.leaving = 0;
  if (SendSleep(true)) return;
  ReturnToPage();
  CallSleepOff("it was too busy to answer");
}

auto Source::ReturnToPage() -> void {
  if (!std::exchange(told_to_leave_, false)) return;
  for (const auto& [frame, state] : frame_states_) {
    if (!state.session.empty() || !state.context || state.crashed) continue;
    auto params = CefDictionaryValue::Create();
    params->SetString("expression", kReturn);
    params->SetInt("contextId", state.context);
    params->SetBool("silent", true);
    SendDevTools("Runtime.evaluate", params);
  }
}

auto Source::EndedForSleep() const -> bool { return Now() < sleeping_.until; }

// In place of a crash's packets (ChildRendererCrash): nothing went wrong, so
// nobody waiting for a crash hears of one.
auto Source::RendererSlept(const char* reason) -> void {
  const auto sleeping = std::exchange(sleeping_, {});
  for (const int id : operations_.Ids())
    if (id != sleeping.operation) Complete(id, false, reason);
  ReleaseHeldInput();
  // A page may try to go elsewhere as it is told to go. It was not left for that.
  if (browser_ && browser_->IsLoading()) browser_->StopLoad();
  told_to_leave_ = false;
  left_ = sleeping.left;
  activity_.RendererGone();
  TellActivity();
  HostEvent("sleeping", CefDictionaryValue::Create());
  if (!operations_.Contains(sleeping.operation)) return;
  auto reply = CefDictionaryValue::Create();
  reply->SetBool("sleeping", true);
  reply->SetString("title", sleeping.title);
  Complete(sleeping.operation, true, "", Json(reply));
}

// The first document of a page that slept is there. The page's old position is
// for the same page only: the server may have sent it elsewhere.
auto Source::WokenDocument(const std::string& url, const std::string& loader) -> void {
  if (!left_) return;
  if (url == left_->url)
    left_->loader = loader;
  else
    left_.reset();
}

// Once that document has loaded: back to where it was scrolled, unless the page
// or a person has scrolled it by then, or left it, or the page sees to that
// itself. A page that builds itself after its load gets two seconds to grow
// tall enough.
auto Source::RestoreScroll() -> void {
  if (!left_ || renderer_failed_ || load_failed_ || !browser_ || browser_->IsLoading()) return;
  const auto left = *std::exchange(left_, std::nullopt);
  const auto frame = frame_states_.find(main_frame_id_);
  if ((!left.x && !left.y) || frame == frame_states_.end() || frame->second.loader != left.loader)
    return;
  auto at = CefListValue::Create();
  at->SetDouble(0, left.x);
  at->SetDouble(1, left.y);
  auto value = CefValue::Create();
  value->SetList(at);
  auto params = CefDictionaryValue::Create();
  params->SetString("expression",
                    "(([x,y])=>{const end=Date.now()+2000;const go=()=>{"
                    "if(scrollX||scrollY||history.scrollRestoration==='manual')return;"
                    "scrollTo({left:x,top:y,behavior:'instant'});"
                    "if(!scrollX&&!scrollY&&Date.now()<end)setTimeout(go,100)};go()})(" +
                        CefWriteJSON(value, JSON_WRITER_DEFAULT).ToString() + ")");
  SendDevTools("Runtime.evaluate", params);
}
}  // namespace suitecut::browser
