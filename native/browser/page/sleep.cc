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
const out={edited:false,audible:false,media:false,window:false,x:0,y:0,title:''};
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
out.x=scrollX;out.y=scrollY;out.title=String(document.title);
return out;
})())JS";

// The same for what no document holds, over every EventTarget of a frame's
// world: a player never put in the page, a call, a recording, a wake lock.
constexpr char kObjects[] = R"JS(function(){
const out={audible:false,capturing:false,media:false,call:false,awake:false,worker:false};
const is=(o,name)=>typeof globalThis[name]==='function'&&o instanceof globalThis[name];
const reads={
  HTMLMediaElement:o=>{
    if(o.ended||o.muted||!(o.volume>0))return;
    if(!o.paused)out.audible=true;else if(o.currentTime>0)out.media=true;
  },
  AudioContext:o=>{if(o.state==='running')out.audible=true;},
  MediaStreamTrack:o=>{if(o.readyState==='live')out.capturing=true;},
  MediaRecorder:o=>{if(o.state!=='inactive')out.capturing=true;},
  RTCPeerConnection:o=>{if(o.signalingState!=='closed')out.call=true;},
  WakeLockSentinel:o=>{if(!o.released)out.awake=true;},
  SharedWorker:()=>{out.worker=true;},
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
  std::vector<std::string> frames;
  std::size_t next = 0;
  suitecut::PageActivity::State state;
  std::string busy;  // a reason besides |state|
  double x = 0, y = 0;
  std::string title;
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
  if (!HostEventsEnabled() || !method.starts_with("Network.")) return;
  const auto id = session + " " + data->GetString("requestId").ToString();
  if (method == "Network.requestWillBeSent") {
    // A beacon is sent on by the browser whatever becomes of its page.
    if (data->GetString("type") == "Ping") return;
    const auto request = data->GetDictionary("request");
    if (request) activity_.Began(id, request->GetString("method"));
  } else if (method == "Network.loadingFinished" || method == "Network.loadingFailed") {
    activity_.Ended(id);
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

// {"command":"host","action":"sleep"}: ends the page's renderer if nothing in
// it would be lost: {"sleeping":true,"title"}, or {"sleeping":false,"reason"}.
auto Source::SleepCommand(int id) -> void {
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
  for (const auto& [frame, state] : frame_states_) look->frames.push_back(frame);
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
  if (activity_.Tracing()) return "it is being traced";
  if (state.capturing) return "it has a camera, a microphone or a recording";
  if (state.edited) return "something was typed or changed in it, or it asks before closing";
  if (activity_.Sending()) return "it is sending something";
  return "";
}

// Looks at |look|'s next frame, and after the last says what was seen.
auto Source::LookAtFrame(int id, std::shared_ptr<Look> look) -> void {
  const auto refuse = [this, id, look](const char* reason) {
    if (look->deep) return StayAwake(id, reason);
    ++look->next;
    LookAtFrame(id, look);
  };
  if (look->next >= look->frames.size()) {
    activity_.Looked(look->state);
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
  const int context = frame->second.context;
  if (!context || frame->second.crashed) return refuse("a frame in it can't be read");
  const auto session = frame->second.session;
  const bool main = frame->first == main_frame_id_;
  // Complete releases what the look held in the page.
  evaluation_groups_[id].insert(session);
  auto params = CefDictionaryValue::Create();
  params->SetString("expression", kLook);
  params->SetInt("contextId", context);
  params->SetBool("returnByValue", true);
  DevTools(
      id, "Runtime.evaluate", params,
      [this, id, look, context, session, main, refuse](bool, const std::string& json) {
        const auto seen = ValueOf(json);
        if (!seen) return refuse("a frame in it can't be read");
        look->state.edited |= seen->GetBool("edited");
        look->state.audible |= seen->GetBool("audible");
        if (seen->GetBool("media")) look->busy = "something in it was paused part way";
        if (seen->GetBool("window")) look->busy = "a window of it floats over the others";
        if (main) {
          look->x = NumberOf(seen, "x");
          look->y = NumberOf(seen, "y");
          look->title = seen->GetString("title");
        }
        LookForGuards(id, look, context, session);
      },
      session);
}

// A beforeunload handler is the page's own word that leaving would lose
// something. Chromium lists a window's listeners itself, so this asks no
// script of the page's.
auto Source::LookForGuards(int id, std::shared_ptr<Look> look, int context,
                           const std::string& session) -> void {
  const auto next = [this, id, look, context, session] {
    if (look->deep) return LookAtObjects(id, look, context, session);
    ++look->next;
    LookAtFrame(id, look);
  };
  const auto refuse = [this, id, look, next] {
    look->deep ? StayAwake(id, "a frame in it can't be read") : next();
  };
  auto params = CefDictionaryValue::Create();
  params->SetString("expression", "window");
  params->SetInt("contextId", context);
  params->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
  DevTools(
      id, "Runtime.evaluate", params,
      [this, id, look, session, next, refuse](bool, const std::string& json) {
        const auto window = ObjectOf(ResultOf(json));
        if (window.empty()) return refuse();
        auto params = CefDictionaryValue::Create();
        params->SetString("objectId", window);
        DevTools(
            id, "DOMDebugger.getEventListeners", params,
            [look, next, refuse](bool, const std::string& json) {
              const auto reply = Parsed(json);
              const auto listeners = reply ? reply->GetList("listeners") : nullptr;
              if (!listeners) return refuse();
              for (std::size_t i = 0; i < listeners->GetSize(); ++i) {
                const auto listener = listeners->GetDictionary(i);
                if (listener && listener->GetString("type") == "beforeunload")
                  look->state.edited = true;
              }
              next();
            },
            session);
      },
      session);
}

auto Source::LookAtObjects(int id, std::shared_ptr<Look> look, int context,
                           const std::string& session) -> void {
  const auto refuse = [this, id] { StayAwake(id, "a frame in it can't be read"); };
  const auto group = "suitecut-automation-" + std::to_string(id);
  auto params = CefDictionaryValue::Create();
  params->SetString("expression", "EventTarget.prototype");
  params->SetInt("contextId", context);
  params->SetString("objectGroup", group);
  DevTools(
      id, "Runtime.evaluate", params,
      [this, id, look, session, group, refuse](bool, const std::string& json) {
        const auto prototype = ObjectOf(ResultOf(json));
        if (prototype.empty()) return refuse();
        auto params = CefDictionaryValue::Create();
        params->SetString("prototypeObjectId", prototype);
        params->SetString("objectGroup", group);
        DevTools(
            id, "Runtime.queryObjects", params,
            [this, id, look, session, refuse](bool, const std::string& json) {
              const auto reply = Parsed(json);
              const auto objects = reply ? ObjectOf(reply->GetDictionary("objects")) : "";
              if (objects.empty()) return refuse();
              auto params = CefDictionaryValue::Create();
              params->SetString("objectId", objects);
              params->SetString("functionDeclaration", kObjects);
              params->SetBool("returnByValue", true);
              DevTools(
                  id, "Runtime.callFunctionOn", params,
                  [this, id, look, refuse](bool, const std::string& json) {
                    const auto seen = ValueOf(json);
                    if (!seen) return refuse();
                    // Not |state|, which a listing's lighter look would then take back.
                    if (seen->GetBool("audible")) look->busy = "it is playing sound";
                    if (seen->GetBool("capturing"))
                      look->busy = "it has a camera, a microphone or a recording";
                    if (seen->GetBool("media")) look->busy = "something in it was paused part way";
                    if (seen->GetBool("call")) look->busy = "a call is open in it";
                    if (seen->GetBool("awake")) look->busy = "it keeps the screen awake";
                    if (seen->GetBool("worker")) look->busy = "it uses a shared worker";
                    ++look->next;
                    LookAtFrame(id, look);
                  },
                  session);
            },
            session);
      },
      session);
}

// Other pages that would notice: one that opened this one or was opened by
// it, and workers of its origin that another page may be using.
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
              std::set<std::string> origins, pages, others;
              for (const auto& [frame, state] : frame_states_)
                if (const auto origin = OriginOf(state.url); !origin.empty())
                  origins.insert(origin);
              for (std::size_t i = 0; i < infos->GetSize(); ++i) {
                const auto target = infos->GetDictionary(i);
                if (!target || target->GetString("type") != "page") continue;
                const auto target_id = target->GetString("targetId").ToString();
                pages.insert(target_id);
                if (target_id != own && target->GetString("browserContextId") == context)
                  others.insert(OriginOf(target->GetString("url")));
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
                    (type == "service_worker" && others.contains(origin)))
                  return StayAwake(id, "it shares a worker with other pages");
              }
              EndRenderer(id, look);
            },
            "");
      },
      "");
}

auto Source::EndRenderer(int id, const std::shared_ptr<Look>& look) -> void {
  // The look took a while, and the page went on meanwhile.
  if (auto reason = SleepRefusal(id, activity_.Now()); !reason.empty())
    return StayAwake(id, reason);
  const auto operation = operations_.Get(id);
  const auto frame = browser_->GetMainFrame();
  if (!operation || !frame) return;
  // The renderer may end only while this command waits for it.
  const double left =
      operation->deadline_ms > 0 ? operation->deadline_ms - Now() - 250 : kEndWithinMs;
  const double within = std::min(kEndWithinMs, left);
  if (within < 100) return StayAwake(id, "the time to look at it ran out");
  sleeping_ = {id, Now() + within + kReportedWithinMs, look->x, look->y, look->title};
  auto message = CefProcessMessage::Create(suitecut::kSleepMessage);
  message->GetArgumentList()->SetDouble(0, suitecut::SleepClock() + within);
  frame->SendProcessMessage(PID_RENDERER, message);
}

auto Source::SleepMessage(CefProcessId sender, const CefRefPtr<CefProcessMessage>& message)
    -> bool {
  if (sender != PID_RENDERER || message->GetName() != suitecut::kSleepRefusedMessage) return false;
  const bool late = message->GetArgumentList()->GetBool(0);
  const int id = std::exchange(sleeping_, {}).operation;
  if (id && operations_.Contains(id))
    StayAwake(id, late ? "it was too busy to answer" : "its process holds another page");
  return true;
}

auto Source::EndedForSleep() const -> bool { return Now() < sleeping_.until; }

// In place of a crash's packets (ChildRendererCrash): nothing went wrong, so
// nobody waiting for a crash hears of one.
auto Source::RendererSlept(const char* reason) -> void {
  const auto sleeping = std::exchange(sleeping_, {});
  for (const int id : operations_.Ids())
    if (id != sleeping.operation) Complete(id, false, reason);
  ReleaseHeldInput();
  restore_scroll_.reset();
  if (sleeping.x || sleeping.y) restore_scroll_.emplace(sleeping.x, sleeping.y);
  activity_.Document();
  activity_.Captures(false);
  TellActivity();
  HostEvent("sleeping", CefDictionaryValue::Create());
  if (!operations_.Contains(sleeping.operation)) return;
  auto reply = CefDictionaryValue::Create();
  reply->SetBool("sleeping", true);
  reply->SetString("title", sleeping.title);
  Complete(sleeping.operation, true, "", Json(reply));
}

// Once a page that slept has loaded again: back to where it was scrolled,
// unless the page or a person has scrolled it by then. A page that builds
// itself after its load gets two seconds to grow tall enough.
auto Source::RestoreScroll() -> void {
  if (!restore_scroll_ || renderer_failed_ || load_failed_ || !browser_ || browser_->IsLoading())
    return;
  const auto [x, y] = *std::exchange(restore_scroll_, std::nullopt);
  auto at = CefListValue::Create();
  at->SetDouble(0, x);
  at->SetDouble(1, y);
  auto value = CefValue::Create();
  value->SetList(at);
  auto params = CefDictionaryValue::Create();
  params->SetString("expression",
                    "(([x,y])=>{const end=Date.now()+2000;const go=()=>{if(scrollX||scrollY)return;"
                    "scrollTo({left:x,top:y,behavior:'instant'});"
                    "if(!scrollX&&!scrollY&&Date.now()<end)setTimeout(go,100)};go()})(" +
                        CefWriteJSON(value, JSON_WRITER_DEFAULT).ToString() + ")");
  SendDevTools("Runtime.evaluate", params);
}
}  // namespace suitecut::browser
