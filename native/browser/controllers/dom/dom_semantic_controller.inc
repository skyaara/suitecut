// SPDX-License-Identifier: MIT
std::string DOMSemanticQuote(const std::string& json) {
  auto value = CefValue::Create();
  value->SetString(json);
  return CefWriteJSON(value, JSON_WRITER_DEFAULT).ToString();
}
// Most pages have no file input, and running the whole semantic snapshot
// just to learn that doubled the cost of a snapshot. So the snapshot call
// first runs a plain shadow-including walk; only when it finds one does the
// call return false, and the exact walk that picks the visible ones runs, as
// before. Checking inside the same call saves a round trip, which waits on the
// page's main thread.
static constexpr char kDOMSemanticFileProbe[] =
    "if(probe&&this.length){const stack=[this[0]];"
    "while(stack.length){const node=stack.pop();if(node instanceof "
    "HTMLInputElement&&node.type==='file')return false;"
    "const root=node.shadowRoot||globalThis.__suitecutClosedRoots?.roots.get(node);"
    "if(root)stack.push(root);const "
    "children=node.children;if(children)for(let "
    "i=children.length-1;i>=0;--i)stack.push(children[i]);}}";
// A closed shadow root cannot be reached from script, in any world, so the
// snapshot would leave out what a person sees and uses inside one. DevTools
// can reach it: DOM.describeNode names an element's shadow roots, and
// DOM.resolveNode hands one to this world. Describing every element would cost
// more than the snapshot, so the snapshot call first picks the elements that
// may hold one and have not been looked at:
//  - an element that may host a shadow root, has a box, and shows nothing of
//    its own children (a widget's container, a custom element without
//    children), looked at again when its size changes;
//  - one element of each defined custom element name, and every element of a
//    name once one of them had a closed root.
// When it picks any, the call returns their count instead of the snapshot;
// the roots found are kept in this world for as long as its document lives,
// and the snapshot runs again. A host whose own children all show, on a
// built-in element or an undefined custom one, is not looked at.
// A page of empty boxes (icons, spacers) picks many elements and has no closed
// root. When more are picked than one description of the whole tree costs, the
// count comes back negative and that one description is read first: without a
// closed root anywhere in it, every pick is settled at once.
static constexpr char kDOMSemanticClosedProbe[] = R"JS(
if(closed&&this.length){
  const store=globalThis.__suitecutClosedRoots||(globalThis.__suitecutClosedRoots={roots:new WeakMap(),seen:new WeakMap(),tags:new Map(),pending:null});
  const hosts=new Set(['article','aside','blockquote','body','div','footer','h1','h2','h3','h4','h5','h6','header','main','nav','p','section','span']);
  const found=[],names=[],marks=[],asked=new Set(),stack=[this[0]];let walked=0;
  while(stack.length){const e=stack.pop();++walked;
    if(e.nodeType===1){const root=e.shadowRoot||store.roots.get(e);
      if(root)stack.push(root);
      else{const name=e.localName,custom=name.includes('-');
        if(custom||hosts.has(name)){let tag=null,mark=null;
          if(custom&&e.matches(':defined')){const known=store.tags.get(name);
            if(known===true){if(!store.seen.has(e))mark='';}
            else if(known===undefined&&!asked.has(name)){asked.add(name);tag=name;mark='';}}
          if(mark===null){let shown=false;
            for(let c=e.firstChild;c&&!shown;c=c.nextSibling)shown=c.nodeType===1?!!(c.offsetWidth||c.offsetHeight||(c.offsetWidth===undefined&&c.getClientRects().length)):c.nodeType===3&&/\S/.test(c.data);
            if(!shown){const size=e.offsetWidth+'x'+e.offsetHeight;if(e.offsetWidth&&e.offsetHeight&&store.seen.get(e)!==size)mark=size;}}
          if(mark!==null){found.push(e);names.push(tag);marks.push(mark);}}}}
    for(let c=e.lastElementChild;c;c=c.previousElementSibling)stack.push(c);}
  if(found.length){store.pending={hosts:found,tags:names,marks};return found.length>16&&found.length*30>walked?-found.length:found.length;}
}
)JS";
// Takes the indexes of the hosts that have a closed root, then those roots,
// and returns how many it kept.
static constexpr char kDOMSemanticClosedRegister[] = R"JS(function(found,...roots){
  const store=globalThis.__suitecutClosedRoots,pending=store&&store.pending;if(!pending)return 0;store.pending=null;
  const at=JSON.parse(found);let next=0,kept=0;
  for(let i=0;i<pending.hosts.length;i++){const e=pending.hosts[i],root=at[next]===i?roots[next++]:null,tag=pending.tags[i];
    const real=root instanceof ShadowRoot&&root.host===e;
    if(real){store.roots.set(e,root);++kept;if(e.localName.includes('-'))store.tags.set(e.localName,true);}
    else{store.seen.set(e,pending.marks[i]);if(tag!==null&&!store.tags.has(tag))store.tags.set(tag,false);}}
  return kept;})JS";
struct DOMSemanticClosedHosts {
  std::vector<std::string> hosts, objects;
  std::vector<int> roots;
  size_t waiting = 0;
};
struct DOMSemanticControls {
  std::shared_ptr<AXCapture> capture;
  Dict message;
  std::string files;
  std::vector<std::string> nodes;
  size_t next = 0;
  // Whether the next Finish first checks for file inputs (see below).
  bool probe = false;
  // Whether the next Finish first looks for closed shadow hosts (see above).
  bool closed = false;
  CefRefPtr<CefListValue> forests = CefListValue::Create();
  std::function<void(const std::string&, const std::string&)> done;
  std::function<void(const std::string&)> reference_done;
};
void DOMSemanticFinish(const std::shared_ptr<DOMSemanticControls>& state) {
  const auto work = state->capture;
  if (!AXCurrent(work)) return;
  std::string native;
  if (!suitecut::DevToolsLosslessListJSON(state->forests, native)) {
    AXError(work, "Native UA control metadata could not be serialized");
    return;
  }
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", work->array);
  params->SetBool("returnByValue", true);
  params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
  params->SetString(
      "functionDeclaration",
      "function(files,probe,closed){" + std::string(kDOMSemanticClosedProbe) +
          std::string(kDOMSemanticFileProbe) +
          "const nativeControls=new WeakMap(),forests=JSON.parse(" + DOMSemanticQuote(native) +
          ");for(let i=0;i<files.length;i++)nativeControls.set(files[i],forests[i]);return "
          "JSON.stringify(this.length?(" +
          std::string(kSuiteCutDOMSemanticSnapshot) + ")(this[0],(" +
          std::string(kSuiteCutDomQuery) +
          "),{boxes:" + (state->message->GetBool("accessibilityBoxes") ? "true" : "false") +
          ",nativeControls}):[]);}");
  if (state->reference_done) {
    params->SetBool("returnByValue", false);
    params->SetString(
        "functionDeclaration",
        "function(files,probe,closed){" + std::string(kDOMSemanticClosedProbe) +
            std::string(kDOMSemanticFileProbe) +
            "const nativeControls=new WeakMap(),forests=JSON.parse(" + DOMSemanticQuote(native) +
            ");for(let i=0;i<files.length;i++)nativeControls.set(files[i],forests[i]);const "
            "capture=this.length?(" +
            std::string(kSuiteCutDOMSemanticSnapshot) + ")(this[0],(" +
            std::string(kSuiteCutDomQuery) + "),{captureReferences:true,ai:" +
            (state->message->GetString("referenceFormat") == "json" ? "true" : "false") +
            ",boxes:" + (state->message->GetBool("accessibilityBoxes") ? "true" : "false") +
            ",nativeControls}):{forest:[],elements:[],entries:[]};capture.scopeCount=this.length;"
            "return capture;}");
  }
  auto args = CefListValue::Create();
  auto arg = CefDictionaryValue::Create();
  if (state->files.empty())
    arg->SetList("value", CefListValue::Create());
  else
    arg->SetString("objectId", state->files);
  args->SetDictionary(0, arg);
  // Read the flag before SetDictionary: CEF invalidates a dictionary it adopts.
  const bool probed = std::exchange(state->probe, false);
  auto probe = CefDictionaryValue::Create();
  probe->SetBool("value", probed);
  args->SetDictionary(1, probe);
  const bool closed = std::exchange(state->closed, false);
  auto look = CefDictionaryValue::Create();
  look->SetBool("value", closed);
  args->SetDictionary(2, look);
  params->SetList("arguments", args);
  AXRequest(
      work, "Runtime.callFunctionOn", params, [this, state, work, probed, closed](Dict result) {
        if (const auto value = result->GetDictionary("result");
            closed && value && value->GetString("type") == "number") {
          // The file check has not run yet.
          state->probe = probed;
          if (value->GetType("value") == VTYPE_INT && value->GetInt("value") < 0)
            DOMSemanticReadWholeTree(state);
          else
            DOMSemanticReadClosedHosts(state);
          return;
        }
        if (const auto value = result->GetDictionary("result");
            probed && value && value->GetString("type") == "boolean") {
          DOMSemanticCollectFileControls(state);
          return;
        }
        if (state->reference_done) {
          const auto value = result->GetDictionary("result");
          if (!value || value->GetString("type") != "object" ||
              value->GetType("objectId") != VTYPE_STRING || value->GetString("objectId").empty()) {
            AXError(work, "Native semantic reference capture unavailable");
            return;
          }
          const auto capture = value->GetString("objectId").ToString();
          ax_captures_.erase(work->owner);
          state->reference_done(capture);
          return;
        }
        auto value = result->GetDictionary("result");
        if (!value || value->GetType("value") != VTYPE_STRING) {
          AXError(work, "Native semantic snapshot result unavailable");
          return;
        }
        const auto serialized = value->GetString("value").ToString();
        // JSON.stringify escapes isolated UTF16. Validate a separate projection,
        // keeping the exact original string for the actual renderer observation.
        auto valid =
            CefParseJSON(suitecut::StorageJSONValidationProjection(serialized), JSON_PARSER_RFC);
        if (!valid || valid->GetType() != VTYPE_LIST) {
          AXError(work, "Invalid native semantic snapshot forest");
          return;
        }
        ax_captures_.erase(work->owner);
        state->done(work->array, serialized);
      });
}
void DOMSemanticReadControl(const std::shared_ptr<DOMSemanticControls>& state) {
  const auto work = state->capture;
  if (!AXCurrent(work)) return;
  if (state->next == state->nodes.size()) {
    DOMSemanticFinish(state);
    return;
  }
  const size_t index = state->next++;
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", state->nodes[index]);
  AXRequest(work, "DOM.describeNode", params, [this, state, work, index](Dict result) {
    const auto node = result->GetDictionary("node");
    if (!node || node->GetType("backendNodeId") != VTYPE_INT ||
        node->GetInt("backendNodeId") <= 0) {
      AXError(work, "Native UA control backend identity unavailable");
      return;
    }
    const int backend = node->GetInt("backendNodeId");
    auto params = CefDictionaryValue::Create();
    params->SetInt("backendNodeId", backend);
    params->SetBool("fetchRelatives", false);
    AXRequest(work, "Accessibility.getPartialAXTree", params,
              [this, state, work, index, backend](Dict result) {
                // Borrowed CEF child values must never escape their actual reply owner.
                const auto borrowed = result->GetList("nodes");
                const auto nodes = borrowed ? borrowed->Copy() : nullptr;
                SuiteCutAXForest projector;
                CefRefPtr<CefListValue> forest;
                std::vector<SuiteCutAXForest::Link> links;
                std::string error;
                if (!projector.Project(nodes, backend, forest, links, error)) {
                  AXError(work, error);
                  return;
                }
                // The projection is a fresh list: CEF adopts it without a deep copy.
                state->forests->SetList(index, forest);
                DOMSemanticReadControl(state);
              });
  });
}
void DOMSemanticCollectControls(const std::shared_ptr<DOMSemanticControls>& state) {
  state->probe = true;
  state->closed = true;
  DOMSemanticFinish(state);
}
// Hands the closed roots found to the snapshot's world and runs the snapshot
// again. It looks for hosts once more only when a root was found, since what
// is inside one may hold another.
void DOMSemanticRegisterClosedRoots(const std::shared_ptr<DOMSemanticControls>& state,
                                    const std::shared_ptr<DOMSemanticClosedHosts>& found) {
  const auto work = state->capture;
  if (!AXCurrent(work)) return;
  auto args = CefListValue::Create();
  std::string at = "[";
  size_t next = 1;
  for (size_t i = 0; i < found->objects.size(); ++i) {
    if (found->objects[i].empty()) continue;
    if (at.size() > 1) at += ',';
    at += std::to_string(i);
    auto root = CefDictionaryValue::Create();
    root->SetString("objectId", found->objects[i]);
    args->SetDictionary(next++, root);
  }
  auto indexes = CefDictionaryValue::Create();
  indexes->SetString("value", at + "]");
  args->SetDictionary(0, indexes);
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", work->array);
  params->SetBool("returnByValue", true);
  params->SetString("functionDeclaration", kDOMSemanticClosedRegister);
  params->SetList("arguments", args);
  AXRequest(work, "Runtime.callFunctionOn", params, [this, state](Dict result) {
    const auto value = result->GetDictionary("result");
    state->closed = value && value->GetType("value") == VTYPE_INT && value->GetInt("value") > 0;
    DOMSemanticFinish(state);
  });
}
void DOMSemanticResolveClosedRoots(const std::shared_ptr<DOMSemanticControls>& state,
                                   const std::shared_ptr<DOMSemanticClosedHosts>& found) {
  const auto work = state->capture;
  if (!AXCurrent(work)) return;
  found->objects.assign(found->hosts.size(), "");
  for (const int root : found->roots) found->waiting += root > 0;
  if (!found->waiting) {
    DOMSemanticRegisterClosedRoots(state, found);
    return;
  }
  for (size_t i = 0; i < found->roots.size(); ++i) {
    if (found->roots[i] <= 0) continue;
    auto params = CefDictionaryValue::Create();
    params->SetInt("backendNodeId", found->roots[i]);
    params->SetInt("executionContextId", work->utility);
    params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
    AXRequest(work, "DOM.resolveNode", params, [this, state, work, found, i](Dict result) {
      const auto object = result->GetDictionary("object");
      if (!object || object->GetType("objectId") != VTYPE_STRING) {
        AXError(work, "Native closed shadow root unavailable");
        return;
      }
      found->objects[i] = object->GetString("objectId").ToString();
      if (!--found->waiting) DOMSemanticRegisterClosedRoots(state, found);
    });
  }
}
// One description of the document's whole tree, shadow roots included, read as
// text: it is megabytes on a large page and nests as deep as the page does.
void DOMSemanticReadWholeTree(const std::shared_ptr<DOMSemanticControls>& state) {
  const auto work = state->capture;
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", work->array);
  params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
  params->SetString("functionDeclaration",
                    "function(){return this[0].ownerDocument.documentElement;}");
  AXRequest(work, "Runtime.callFunctionOn", params, [this, state, work](Dict result) {
    const auto root = result->GetDictionary("result");
    if (!root || root->GetType("objectId") != VTYPE_STRING) {
      DOMSemanticReadClosedHosts(state);
      return;
    }
    auto params = CefDictionaryValue::Create();
    params->SetString("objectId", root->GetString("objectId"));
    params->SetInt("depth", -1);
    params->SetBool("pierce", true);
    AXRequest(
        work, "DOM.describeNode", params,
        [this, state](Dict) { DOMSemanticReadClosedHosts(state); },
        [this, state](const std::string& json) {
          if (json.find("\"shadowRootType\":\"closed\"") != std::string::npos ||
              json.find("\"shadowRootType\": \"closed\"") != std::string::npos)
            DOMSemanticReadClosedHosts(state);
          else
            DOMSemanticRegisterClosedRoots(state, std::make_shared<DOMSemanticClosedHosts>());
          return true;
        });
  });
}
void DOMSemanticReadClosedHosts(const std::shared_ptr<DOMSemanticControls>& state) {
  const auto work = state->capture;
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", work->array);
  params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
  params->SetString("functionDeclaration",
                    "function(){return globalThis.__suitecutClosedRoots.pending.hosts;}");
  AXRequest(work, "Runtime.callFunctionOn", params, [this, state, work](Dict result) {
    const auto hosts = result->GetDictionary("result");
    if (!hosts || hosts->GetString("subtype") != "array" ||
        hosts->GetType("objectId") != VTYPE_STRING) {
      AXError(work, "Native closed shadow host array unavailable");
      return;
    }
    auto params = CefDictionaryValue::Create();
    params->SetString("objectId", hosts->GetString("objectId"));
    params->SetBool("ownProperties", true);
    AXRequest(work, "Runtime.getProperties", params, [this, state, work](Dict result) {
      const auto descriptors = result->GetList("result");
      std::map<size_t, std::string> members;
      for (size_t i = 0; descriptors && i < descriptors->GetSize(); ++i) {
        const auto descriptor = descriptors->GetDictionary(i);
        const auto value = descriptor ? descriptor->GetDictionary("value") : nullptr;
        const auto key = descriptor ? descriptor->GetString("name").ToString() : "";
        if (!value || value->GetString("subtype") != "node" ||
            value->GetType("objectId") != VTYPE_STRING || key.empty() || key.size() > 9 ||
            key.find_first_not_of("0123456789") != std::string::npos)
          continue;
        members[static_cast<size_t>(std::stoul(key))] = value->GetString("objectId").ToString();
      }
      auto found = std::make_shared<DOMSemanticClosedHosts>();
      for (const auto& [index, object] : members) {
        if (index != found->hosts.size()) {
          AXError(work, "Invalid native closed shadow host array");
          return;
        }
        found->hosts.push_back(object);
      }
      found->roots.assign(found->hosts.size(), 0);
      found->waiting = found->hosts.size();
      if (!found->waiting) {
        DOMSemanticResolveClosedRoots(state, found);
        return;
      }
      // Asked together: each answer waits on the page's main thread.
      for (size_t i = 0; i < found->hosts.size(); ++i) {
        auto params = CefDictionaryValue::Create();
        params->SetString("objectId", found->hosts[i]);
        AXRequest(work, "DOM.describeNode", params, [this, state, found, i](Dict result) {
          const auto node = result->GetDictionary("node");
          const auto roots = node ? node->GetList("shadowRoots") : nullptr;
          for (size_t at = 0; roots && at < roots->GetSize(); ++at) {
            const auto root = roots->GetDictionary(at);
            if (root && root->GetString("shadowRootType") == "closed" &&
                root->GetType("backendNodeId") == VTYPE_INT)
              found->roots[i] = root->GetInt("backendNodeId");
          }
          if (!--found->waiting) DOMSemanticResolveClosedRoots(state, found);
        });
      }
    });
  });
}
void DOMSemanticCollectFileControls(const std::shared_ptr<DOMSemanticControls>& state) {
  const auto work = state->capture;
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", work->array);
  params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
  // The retained array contains actual scoped composed-DOM file controls, not
  // IDs/names synthesized from author HTML or platform language assumptions.
  params->SetString("functionDeclaration", "function(){return this.length?(" +
                                               std::string(kSuiteCutDOMSemanticSnapshot) +
                                               ")(this[0],(" + std::string(kSuiteCutDomQuery) +
                                               "),{collectNativeControls:true}):[];}");
  AXRequest(work, "Runtime.callFunctionOn", params, [this, state, work](Dict result) {
    const auto files = result->GetDictionary("result");
    if (!files || files->GetString("subtype") != "array" ||
        files->GetType("objectId") != VTYPE_STRING) {
      AXError(work, "Native UA control array unavailable");
      return;
    }
    state->files = files->GetString("objectId").ToString();
    auto params = CefDictionaryValue::Create();
    params->SetString("objectId", state->files);
    params->SetBool("ownProperties", true);
    AXRequest(work, "Runtime.getProperties", params, [this, state, work](Dict result) {
      auto descriptors = result->GetList("result");
      if (!descriptors) {
        AXError(work, "Invalid native UA control array properties");
        return;
      }
      int length = -1;
      std::map<size_t, std::string> members;
      for (size_t i = 0; i < descriptors->GetSize(); ++i) {
        auto descriptor = descriptors->GetDictionary(i);
        auto value = descriptor ? descriptor->GetDictionary("value") : nullptr;
        if (!descriptor || !value) {
          AXError(work, "Invalid native UA control array descriptor");
          return;
        }
        const auto key = descriptor->GetString("name").ToString();
        if (key == "length") {
          if (value->GetType("value") != VTYPE_INT) {
            AXError(work, "Invalid native UA control array length");
            return;
          }
          length = value->GetInt("value");
          continue;
        }
        if (key.empty()) {
          AXError(work, "Invalid native UA control array index");
          return;
        }
        size_t index = 0;
        for (const char digit : key) {
          if (digit < '0' || digit > '9' || index > (std::numeric_limits<size_t>::max() - 9) / 10) {
            AXError(work, "Invalid native UA control array index");
            return;
          }
          index = index * 10 + static_cast<size_t>(digit - '0');
        }
        if (value->GetType("objectId") != VTYPE_STRING || value->GetString("subtype") != "node" ||
            members.contains(index)) {
          AXError(work, "Invalid native UA control node identity");
          return;
        }
        members[index] = value->GetString("objectId").ToString();
      }
      if (length < 0 || members.size() != static_cast<size_t>(length)) {
        AXError(work, "Invalid native UA control array cardinality");
        return;
      }
      for (int i = 0; i < length; ++i) {
        const auto member = members.find(static_cast<size_t>(i));
        if (member == members.end()) {
          AXError(work, "Native UA control array has missing node");
          return;
        }
        state->nodes.push_back(member->second);
      }
      if (state->nodes.empty()) {
        DOMSemanticFinish(state);
        return;
      }
      AXRequest(work, "Accessibility.enable", CefDictionaryValue::Create(),
                [this, state](Dict) { DOMSemanticReadControl(state); });
    });
  });
}
// Native operation/frame/deadline and physical admission are shared with raw AX
// capture; the authored DOM forest enriches only genuine opaque UA controls.
void CaptureDOMSemantic(int id, Dict message,
                        std::function<void(const std::string&, const std::string&)> done,
                        std::function<void(const std::string&)> reference_done = {}) {
  const auto operation = operations_.Get(id);
  if (!operation) return;
  if (ax_capture_sequence_ == std::numeric_limits<uint64_t>::max()) {
    Complete(id, false, "Native accessibility capture sequence exhausted");
    return;
  }
  auto work = std::make_shared<AXCapture>();
  work->owner = id;
  work->generation = operation->generation;
  work->token = ++ax_capture_sequence_;
  work->frame = FrameId(message);
  work->release = [this](size_t bytes) { ax_capture_bytes_ -= bytes; };
  ax_captures_[id] = work->token;
  auto state = std::make_shared<DOMSemanticControls>();
  state->capture = work;
  state->message = message;
  state->done = std::move(done);
  state->reference_done = std::move(reference_done);
  QueryNodesInWorld(id, message, true, [this, state, work](const std::string& array) {
    const auto found = ax_captures_.find(work->owner);
    if (!operations_.IsCurrent(work->owner, work->generation) || found == ax_captures_.end() ||
        found->second != work->token)
      return;
    const auto frame = frame_states_.find(work->frame);
    if (frame == frame_states_.end() || !frame->second.context || !frame->second.utility_context) {
      RetryContext(work->owner);
      return;
    }
    work->main = frame->second.context;
    work->utility = frame->second.utility_context;
    work->session = frame->second.session;
    work->loader = frame->second.loader;
    if (state->reference_done) {
      const auto frame_id = work->frame, session = work->session, loader = work->loader,
                 main_unique = frame->second.context_identity,
                 utility_unique = frame->second.utility_identity;
      const int main = work->main, utility = work->utility;
      const auto epoch = frame->second.context_generation;
      work->extra_current = [this, id = work->owner, generation = work->generation, frame_id,
                             session, loader, main_unique, utility_unique, main, utility, epoch] {
        if (!operations_.IsCurrent(id, generation)) return false;
        if (operations_.IsExpired(id, generation, Now())) {
          Complete(id, false, "Native operation timed out");
          return false;
        }
        const auto current = frame_states_.find(frame_id);
        if (current == frame_states_.end() || current->second.session != session ||
            current->second.loader != loader || current->second.context != main ||
            current->second.utility_context != utility ||
            current->second.context_identity != main_unique ||
            current->second.utility_identity != utility_unique ||
            current->second.context_generation != epoch) {
          Complete(id, false, "Native semantic reference snapshot document changed");
          return false;
        }
        return true;
      };
    }
    auto params = CefDictionaryValue::Create();
    params->SetString("objectId", array);
    params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
    params->SetString(
        "functionDeclaration",
        "function(){if(this.length>1)throw new Error('strict mode violation: semantic snapshot "
        "locator resolved to '+this.length+' elements');return [...this];}");
    AXRequest(work, "Runtime.callFunctionOn", params, [this, state, work](Dict result) {
      auto array = result->GetDictionary("result");
      if (!array || array->GetString("subtype") != "array" ||
          array->GetType("objectId") != VTYPE_STRING) {
        AXError(work, "Native semantic snapshot scope pin failed");
        return;
      }
      work->array = array->GetString("objectId").ToString();
      DOMSemanticCollectControls(state);
    });
  });
}
