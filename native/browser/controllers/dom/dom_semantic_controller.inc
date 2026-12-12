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
std::string DOMSemanticFileProbe() {
  return "if(probe&&this.length){const closedRoots=" + suitecut::ClosedShadowRootsExpression() +
         ",stack=[this[0]];"
         "while(stack.length){const node=stack.pop();if(node instanceof "
         "HTMLInputElement&&node.type==='file')return false;"
         "const root=node.shadowRoot||closedRoots?.get(node);"
         "if(root)stack.push(root);const "
         "children=node.children;if(children)for(let "
         "i=children.length-1;i>=0;--i)stack.push(children[i]);}}";
}
// Closed shadow roots; see dom/closed_shadow_roots.h. `closed` is how many the
// scope's markup holds. The roots this world holds are counted where the
// markup would show them: under the scope, through shadow roots. A different
// count returns the number instead of the snapshot.
std::string DOMSemanticClosedCheck() {
  return "if(closed>=0&&this.length){const store=globalThis." + suitecut::ClosedShadowRootsName() +
         R"JS(;let held=0;
  if(store){const scope=this[0],live=[];
    for(const ref of store.hosts){const host=ref.deref();if(!host)continue;live.push(ref);
      for(let n=host;n;n=n.parentNode||n.host)if(n===scope){++held;break;}}
    store.hosts=live;}
  if(held!==closed)return closed;}
)JS";
}
// Takes the backend ids of the closed roots a description found and returns
// those this world does not hold.
std::string DOMSemanticClosedUnheld() {
  return "function(ids){const store=globalThis." + suitecut::ClosedShadowRootsName() +
         ",found=JSON.parse(ids);return JSON.stringify(store?found.filter(id=>!store.ids.has(id)):"
         "found);}";
}
// Takes those ids and their roots and keeps them.
std::string DOMSemanticClosedKeep() {
  return "function(ids,...roots){const name='" + suitecut::ClosedShadowRootsName() +
         R"JS(',store=globalThis[name]||(globalThis[name]={roots:new WeakMap(),hosts:[],ids:new Set()}),found=JSON.parse(ids);
  for(let i=0;i<roots.length;i++){const root=roots[i];
    if(!(root instanceof ShadowRoot)||!root.host||store.ids.has(found[i]))continue;
    store.roots.set(root.host,root);store.hosts.push(new WeakRef(root.host));store.ids.add(found[i]);}
  return roots.length;})JS";
}
struct DOMSemanticClosedRoots {
  std::vector<int> ids;
  std::vector<std::string> objects;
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
  // The scope element, and how many closed shadow roots its markup holds: the
  // next Finish first compares that with the roots its world holds. -1 skips it.
  std::string scope;
  int closed = -1;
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
      "function(files,probe,closed){" + DOMSemanticClosedCheck() + DOMSemanticFileProbe() +
          "const nativeControls=new WeakMap(),forests=JSON.parse(" + DOMSemanticQuote(native) +
          ");for(let i=0;i<files.length;i++)nativeControls.set(files[i],forests[i]);return "
          "JSON.stringify(this.length?(" +
          std::string(kSuiteCutDOMSemanticSnapshot) + ")(this[0],(" +
          std::string(kSuiteCutDomQuery) +
          "),{boxes:" + (state->message->GetBool("accessibilityBoxes") ? "true" : "false") +
          ",nativeControls,closedRoots:" + suitecut::ClosedShadowRootsExpression() + "}):[]);}");
  if (state->reference_done) {
    params->SetBool("returnByValue", false);
    params->SetString(
        "functionDeclaration",
        "function(files,probe,closed){" + DOMSemanticClosedCheck() + DOMSemanticFileProbe() +
            "const nativeControls=new WeakMap(),forests=JSON.parse(" + DOMSemanticQuote(native) +
            ");for(let i=0;i<files.length;i++)nativeControls.set(files[i],forests[i]);const "
            "capture=this.length?(" +
            std::string(kSuiteCutDOMSemanticSnapshot) + ")(this[0],(" +
            std::string(kSuiteCutDomQuery) + "),{captureReferences:true,ai:" +
            (state->message->GetString("referenceFormat") == "json" ? "true" : "false") +
            ",boxes:" + (state->message->GetBool("accessibilityBoxes") ? "true" : "false") +
            ",nativeControls,closedRoots:" + suitecut::ClosedShadowRootsExpression() +
            "}):{forest:[],elements:[],entries:[]};capture.scopeCount=this.length;"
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
  const int closed = std::exchange(state->closed, -1);
  auto look = CefDictionaryValue::Create();
  look->SetInt("value", closed);
  args->SetDictionary(2, look);
  params->SetList("arguments", args);
  AXRequest(
      work, "Runtime.callFunctionOn", params, [this, state, work, probed, closed](Dict result) {
        if (const auto value = result->GetDictionary("result");
            closed >= 0 && value && value->GetString("type") == "number") {
          // The file check has not run yet.
          state->probe = probed;
          DOMSemanticReadClosedRoots(state);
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
  DOMSemanticCountClosedRoots(state);
}
// Counts the closed shadow roots in the scope's markup, then runs the snapshot.
void DOMSemanticCountClosedRoots(const std::shared_ptr<DOMSemanticControls>& state) {
  const auto work = state->capture;
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", work->array);
  params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
  params->SetString("functionDeclaration", "function(){return this[0];}");
  AXRequest(work, "Runtime.callFunctionOn", params, [this, state, work](Dict result) {
    const auto scope = result->GetDictionary("result");
    if (!scope || scope->GetString("subtype") != "node" ||
        scope->GetType("objectId") != VTYPE_STRING) {
      // Nothing to snapshot.
      DOMSemanticFinish(state);
      return;
    }
    state->scope = scope->GetString("objectId").ToString();
    auto params = CefDictionaryValue::Create();
    params->SetString("objectId", state->scope);
    params->SetBool("includeShadowDOM", true);
    // The markup is as large as the page; it is counted as text and not parsed.
    AXRequest(
        work, "DOM.getOuterHTML", params, [this, state](Dict) { DOMSemanticFinish(state); },
        [this, state](const std::string& json) {
          state->closed = static_cast<int>(std::min<std::size_t>(
              suitecut::ClosedShadowRootMarkupCount(json), std::numeric_limits<int>::max()));
          DOMSemanticFinish(state);
          return true;
        });
  });
}
// The scope holds closed roots its world does not: reads the scope's whole
// description, shadow roots included, for the roots' ids, and resolves the ones
// not held. One description names every closed root in the scope, nested ones
// too, so the snapshot that follows does not compare again; a page whose markup
// spells the tag without a root behind it would otherwise never settle.
void DOMSemanticReadClosedRoots(const std::shared_ptr<DOMSemanticControls>& state) {
  const auto work = state->capture;
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", state->scope);
  params->SetInt("depth", -1);
  params->SetBool("pierce", true);
  AXRequest(
      work, "DOM.describeNode", params, [this, state](Dict) { DOMSemanticFinish(state); },
      [this, state, work](const std::string& json) {
        const auto ids = suitecut::ClosedShadowRootIds(json);
        if (ids.empty()) {
          DOMSemanticFinish(state);
          return true;
        }
        std::string list = "[";
        for (const int id : ids) (list += list.size() > 1 ? "," : "") += std::to_string(id);
        auto found = CefDictionaryValue::Create();
        found->SetString("value", list + "]");
        auto args = CefListValue::Create();
        args->SetDictionary(0, found);
        auto params = CefDictionaryValue::Create();
        params->SetString("objectId", work->array);
        params->SetBool("returnByValue", true);
        params->SetString("functionDeclaration", DOMSemanticClosedUnheld());
        params->SetList("arguments", args);
        AXRequest(work, "Runtime.callFunctionOn", params, [this, state, work](Dict result) {
          const auto value = result->GetDictionary("result");
          const auto parsed = value && value->GetType("value") == VTYPE_STRING
                                  ? CefParseJSON(value->GetString("value"), JSON_PARSER_RFC)
                                  : nullptr;
          const auto unheld = parsed ? parsed->GetList() : nullptr;
          auto roots = std::make_shared<DOMSemanticClosedRoots>();
          for (size_t i = 0; unheld && i < unheld->GetSize(); ++i)
            if (unheld->GetType(i) == VTYPE_INT && unheld->GetInt(i) > 0)
              roots->ids.push_back(unheld->GetInt(i));
          if (roots->ids.empty()) {
            DOMSemanticFinish(state);
            return;
          }
          roots->objects.assign(roots->ids.size(), "");
          roots->waiting = roots->ids.size();
          // Asked together: each answer waits on the page's main thread.
          for (size_t i = 0; i < roots->ids.size(); ++i) {
            auto params = CefDictionaryValue::Create();
            params->SetInt("backendNodeId", roots->ids[i]);
            params->SetInt("executionContextId", work->utility);
            params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
            AXRequest(work, "DOM.resolveNode", params, [this, state, work, roots, i](Dict result) {
              const auto object = result->GetDictionary("object");
              if (!object || object->GetType("objectId") != VTYPE_STRING) {
                AXError(work, "Native closed shadow root unavailable");
                return;
              }
              roots->objects[i] = object->GetString("objectId").ToString();
              if (!--roots->waiting) DOMSemanticKeepClosedRoots(state, roots);
            });
          }
        });
        return true;
      });
}
void DOMSemanticKeepClosedRoots(const std::shared_ptr<DOMSemanticControls>& state,
                                const std::shared_ptr<DOMSemanticClosedRoots>& roots) {
  const auto work = state->capture;
  std::string list = "[";
  auto args = CefListValue::Create();
  for (size_t i = 0; i < roots->ids.size(); ++i) {
    (list += i ? "," : "") += std::to_string(roots->ids[i]);
    auto root = CefDictionaryValue::Create();
    root->SetString("objectId", roots->objects[i]);
    args->SetDictionary(i + 1, root);
  }
  auto ids = CefDictionaryValue::Create();
  ids->SetString("value", list + "]");
  args->SetDictionary(0, ids);
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", work->array);
  params->SetBool("returnByValue", true);
  params->SetString("functionDeclaration", DOMSemanticClosedKeep());
  params->SetList("arguments", args);
  AXRequest(work, "Runtime.callFunctionOn", params,
            [this, state](Dict) { DOMSemanticFinish(state); });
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
                                               "),{collectNativeControls:true,closedRoots:" +
                                               suitecut::ClosedShadowRootsExpression() + "}):[];}");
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
