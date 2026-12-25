// SPDX-License-Identifier: MIT
// Include inside Source. See the integration notes sent to the parent agent.
// Expired identities preserve a controlled timeout after native staging cleanup.
std::map<std::string, double> expired_upload_tokens_;
void FormStart(int id, uint64_t generation, Dict message) {
  const auto action = message->GetString("action").ToString();
  if (action != "uploadAbort" && message->HasKey("uploadToken") &&
      message->GetType("uploadToken") == VTYPE_STRING &&
      expired_upload_tokens_.contains(message->GetString("uploadToken"))) {
    Complete(id, false,
             "Timeout exceeded: native upload exceeded its original action or idle deadline");
    return;
  }
  if (action == "uploadBegin" || action == "uploadAppend" || action == "uploadAbort") {
    FormStageCommand(id, message);
    return;
  }
  std::string selector;
  if (!suitecut::InboundString(message, "selector", selector) || selector.empty() ||
      (action != "setChecked" && action != "selectOption" && action != "setInputFiles")) {
    Complete(id, false, "Invalid native form action");
    return;
  }
  if (action != "setInputFiles") action_outcomes_.Began(id);
  if (message->HasKey("force") && message->GetType("force") != VTYPE_BOOL) {
    Complete(id, false, "Invalid native form force option");
    return;
  }
  if (action == "setChecked" && message->GetType("checked") != VTYPE_BOOL) {
    Complete(id, false, "Native checked state must be a boolean");
    return;
  }
  if (action == "selectOption") {
    const auto choices = message->GetList("options");
    if (!choices) {
      Complete(id, false, "Invalid native select options");
      return;
    }
    for (size_t i = 0; i < choices->GetSize(); ++i) {
      const auto choice = choices->GetDictionary(i);
      if (!choice ||
          (!choice->HasKey("value") && !choice->HasKey("label") && !choice->HasKey("index") &&
           !choice->HasKey("handle") && !choice->HasKey("valueOrLabel")) ||
          (choice->HasKey("value") && choice->GetType("value") != VTYPE_STRING) ||
          (choice->HasKey("valueOrLabel") && choice->GetType("valueOrLabel") != VTYPE_STRING) ||
          (choice->HasKey("label") && choice->GetType("label") != VTYPE_STRING) ||
          (choice->HasKey("index") &&
           (choice->GetType("index") != VTYPE_INT || choice->GetInt("index") < 0)) ||
          (choice->HasKey("handle") &&
           (choice->GetType("handle") != VTYPE_INT ||
            !handles_.contains(choice->GetInt("handle")) || choice->GetSize() != 1))) {
        Complete(id, false, "Invalid native select option descriptor");
        return;
      }
      CefDictionaryValue::KeyList keys;
      choice->GetKeys(keys);
      for (const auto& key : keys)
        if (key != "value" && key != "label" && key != "index" && key != "handle" &&
            key != "valueOrLabel") {
          Complete(id, false, "Unknown native select option descriptor field");
          return;
        }
    }
  }
  if (action == "setInputFiles") {
    if (message->HasKey("uploadToken")) {
      if (message->GetType("uploadToken") != VTYPE_STRING ||
          !pending_uploads_.contains(message->GetString("uploadToken"))) {
        Complete(id, false, "Native upload token is missing or expired");
        return;
      }
      auto& upload = pending_uploads_.at(message->GetString("uploadToken"));
      upload.active_owner = id;
      upload.active_generation = generation;
    } else {
      const auto files = message->GetList("files");
      if (!files) {
        Complete(id, false, "Invalid native upload files");
        return;
      }
      for (size_t i = 0; i < files->GetSize(); ++i) {
        const auto file = files->GetDictionary(i);
        if (!file || file->GetType("path") != VTYPE_STRING) {
          Complete(id, false, "Invalid native upload file descriptor");
          return;
        }
      }
    }
  }
  auto config = message->Copy(false);
  if (config->HasKey("nativeHandle")) {
    if (config->GetType("nativeHandle") != VTYPE_INT) {
      Complete(id, false, "Invalid native element handle");
      return;
    }
    const auto handle = handles_.find(config->GetInt("nativeHandle"));
    if (handle == handles_.end()) {
      Complete(id, false, MissingHandle(config->GetInt("nativeHandle")));
      return;
    }
    if (handle->second.node_id.empty()) {
      Complete(id, false, "Native handle is not a DOM node");
      return;
    }
    config->SetString("frame", handle->second.frame_id);
  }
  locator_logs_[id] = action + " action\n - resolving " +
                      suitecut::InboundDisplay(suitecut::InboundString(config, "selector"));
  context_retries_[id] = [this, id, generation, config] { FormAction(id, generation, config); };
  FormAction(id, generation, config);
}
void FormNodeEvaluate(int id, Dict config, const std::string& expression,
                      DevToolsCallback callback) {
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", config->GetString("formNode"));
  params->SetString("functionDeclaration", "async function(){return await(" + expression + ");}");
  params->SetBool("awaitPromise", true);
  params->SetBool("returnByValue", true);
  params->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
  const auto frame = frame_states_.find(FrameId(config));
  if (frame == frame_states_.end()) {
    Complete(id, false, "Native frame detached");
    return;
  }
  operation_frames_[id] = frame->first;
  operation_sessions_[id] = frame->second.session;
  DevTools(id, "Runtime.callFunctionOn", params, std::move(callback));
}

struct FormSelectWork {
  int owner = 0, context = 0;
  uint64_t generation = 0;
  Dict config, params;
  CefRefPtr<CefListValue> arguments;
  std::vector<int> handles;
  std::vector<std::string> temporary_nodes;
  size_t index = 0;
  DevToolsCallback callback;
};
void FormSelectChoices(int id, uint64_t generation, Dict config, DevToolsCallback callback) {
  WithFrame(
      id, FrameId(config),
      [this, id, generation, config, callback = std::move(callback)](int context) mutable {
        auto work = std::make_shared<FormSelectWork>();
        work->owner = id;
        work->generation = generation;
        work->context = context;
        work->config = config;
        work->callback = std::move(callback);
        auto choices = config->GetList("options")->Copy();
        for (size_t i = 0; i < choices->GetSize(); ++i) {
          auto choice = choices->GetDictionary(i);
          if (choice->HasKey("handle")) {
            work->handles.push_back(choice->GetInt("handle"));
            choice->SetInt("handle", static_cast<int>(work->handles.size() - 1));
          }
        }
        work->arguments = CefListValue::Create();
        work->params = CefDictionaryValue::Create();
        work->params->SetString("objectId", config->GetString("formNode"));
        work->params->SetString(
            "functionDeclaration",
            "function(...nodes){const choices=" +
                CefWriteJSON(
                    [&] {
                      auto value = CefValue::Create();
                      value->SetList(choices);
                      return value;
                    }(),
                    JSON_WRITER_DEFAULT)
                    .ToString() +
                ".map(value=>value.handle!==undefined?nodes[value.handle]:value);return (" +
                SuiteCutSelectScript() + ")([this],choices," +
                (config->GetBool("force") ? "true" : "false") + ");}");
        work->params->SetBool("returnByValue", true);
        work->params->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
        FormSelectArgument(work);
      },
      true);
}
void FormSelectArgument(std::shared_ptr<FormSelectWork> work) {
  const int id = work->owner;
  if (!operations_.IsCurrent(id, work->generation)) return;
  if (work->index == work->handles.size()) {
    work->params->SetList("arguments", work->arguments);
    // Only this script can change the page; what came before it found the nodes.
    action_outcomes_.InPage(id, true);
    DevTools(id, "Runtime.callFunctionOn", work->params,
             [this, work](bool ok, const std::string& json) {
               for (const auto& object : work->temporary_nodes) {
                 auto params = CefDictionaryValue::Create();
                 params->SetString("objectId", object);
                 SendDevTools("Runtime.releaseObject", params, operation_sessions_[work->owner]);
               }
               work->callback(ok, json);
             });
    return;
  }
  const auto handle = handles_.find(work->handles[work->index]);
  if (handle == handles_.end()) {
    Complete(id, false, MissingHandle(work->handles[work->index]));
    return;
  }
  if (handle->second.node_id.empty() || handle->second.session != operation_sessions_[id]) {
    Complete(id, false, "Unable to adopt option handle from a different document");
    return;
  }
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", handle->second.node_id);
  DevTools(id, "DOM.describeNode", params, [this, work](bool, const std::string& json) {
    auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
    auto result = parsed ? parsed->GetDictionary() : nullptr;
    auto node = result ? result->GetDictionary("node") : nullptr;
    if (!node) {
      Complete(work->owner, false, "Native option node unavailable");
      return;
    }
    auto params = CefDictionaryValue::Create();
    params->SetInt("backendNodeId", node->GetInt("backendNodeId"));
    params->SetInt("executionContextId", work->context);
    params->SetString("objectGroup", "suitecut-automation-" + std::to_string(work->owner));
    DevTools(work->owner, "DOM.resolveNode", params, [this, work](bool, const std::string& json) {
      auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
      auto result = parsed ? parsed->GetDictionary() : nullptr;
      auto node = result ? result->GetDictionary("object") : nullptr;
      if (!node || node->GetType("objectId") != VTYPE_STRING) {
        Complete(work->owner, false, "Native option node unavailable");
        return;
      }
      const auto object = node->GetString("objectId").ToString();
      work->temporary_nodes.push_back(object);
      auto argument = CefDictionaryValue::Create();
      argument->SetString("objectId", object);
      work->arguments->SetDictionary(work->index++, argument);
      FormSelectArgument(work);
    });
  });
}

void FormAction(int id, uint64_t generation, Dict config, bool verify = false) {
  if (!operations_.IsCurrent(id, generation)) return;
  auto path = config->GetList("framePath");
  if (path && path->GetSize()) {
    ResolveFramePath(id, generation, config, 0, FrameId(config),
                     [this, id, generation, verify](Dict resolved) {
                       FormAction(id, generation, resolved, verify);
                     });
    return;
  }
  if (!locator_handlers_.empty() && !verify && !config->HasKey("formNode") &&
      (config->GetString("action") == "setChecked" ||
       config->GetString("action") == "selectOption") &&
      LocatorHandlerBefore(id, generation, config,
                           [this, id, generation, config] { FormAction(id, generation, config); }))
    return;
  const auto action = config->GetString("action").ToString();
  if (!config->HasKey("formNode")) {
    FormResolveNode(id, generation, config, [this, id, generation, verify](Dict pinned) {
      FormAction(id, generation, pinned, verify);
    });
    return;
  }
  const auto expression = "(" + std::string(kSuiteCutFormInspect) + ")([this]," + Literal(action) +
                          "," + std::string(config->GetBool("checked") ? "true" : "false") + "," +
                          (config->GetBool("force") ? "true" : "false") + ")";
  auto receiver = config;
  if (action == "setChecked" && config->HasKey("formControl")) {
    receiver = config->Copy(false);
    receiver->SetString("formNode", config->GetString("formControl"));
  }
  FormNodeEvaluate(
      id, receiver, expression,
      [this, id, generation, config, action, verify](bool, const std::string& json) {
        auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
        auto result = parsed ? parsed->GetDictionary() : nullptr;
        auto details = result ? result->GetDictionary("exceptionDetails") : nullptr;
        auto remote = result ? result->GetDictionary("result") : nullptr;
        auto state = remote ? remote->GetDictionary("value") : nullptr;
        if (details || !state) {
          FormError(id, action, result);
          return;
        }
        if (!state->GetBool("ready")) {
          locator_waits_[id] = state->GetString("reason").ToString();
          if (locator_waits_[id] == "element to be attached")
            locator_waits_[id] = DetachedWait(config);
          if (verify) {
            Complete(id, false, "Click did not change the checked state");
            return;
          }
          if (SnapshotReferenceGone(id)) return;
          FormReleaseNode(id, config);
          auto retry = config->Copy(false);
          retry->Remove("formNode");
          CefPostDelayedTask(TID_UI,
                             new Task([self = CefRefPtr<Source>(this), id, generation, retry] {
                               self->FormAction(id, generation, retry);
                             }),
                             20);
          return;
        }
        if (action == "setChecked") {
          if (state->GetBool("done")) {
            Complete(id, true);
            return;
          }
          if (verify) {
            Complete(id, false, "Click did not change the checked state");
            return;
          }
          form_clicks_[id] = [this, id, generation, config] {
            if (config->GetBool("trial"))
              Complete(id, true);
            else
              FormAction(id, generation, config, true);
          };
          config->SetBool("formCheck", true);
          context_retries_.erase(id);
          LocatorAction(id, generation,
                        suitecut::InboundDisplay(suitecut::InboundString(config, "selector")),
                        "click", "", config);
          return;
        }
        if (action == "selectOption") {
          FormSelectChoices(
              id, generation, config,
              [this, id, generation, config, action](bool, const std::string& json) {
                auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                auto result = parsed ? parsed->GetDictionary() : nullptr;
                auto remote = result ? result->GetDictionary("result") : nullptr;
                auto state = remote ? remote->GetDictionary("value") : nullptr;
                if (!state || result->HasKey("exceptionDetails")) {
                  FormError(id, action, result);
                  return;
                }
                if (!state->GetBool("ready")) {
                  action_outcomes_.InPage(id, false);
                  locator_waits_[id] = state->GetString("reason").ToString();
                  FormReleaseNode(id, config);
                  auto retry = config->Copy(false);
                  retry->Remove("formNode");
                  CefPostDelayedTask(TID_UI,
                                     new Task([self = CefRefPtr<Source>(this), id, generation,
                                               retry] { self->FormAction(id, generation, retry); }),
                                     20);
                  return;
                }
                Complete(id, true, "",
                         CefWriteJSON(state->GetValue("values"), JSON_WRITER_DEFAULT).ToString());
              });
          return;
        }
        size_t count = 0;
        if (config->HasKey("uploadToken")) {
          const auto upload = pending_uploads_.find(config->GetString("uploadToken"));
          if (upload == pending_uploads_.end()) {
            Complete(id, false, "Native upload token is missing or expired");
            return;
          }
          count = upload->second.paths.size();
        } else
          count = config->GetList("files")->GetSize();
        if (config->HasKey("uploadToken") && state->GetBool("directory")) {
          Complete(id, false, "[webkitdirectory] input requires passing a path to a directory");
          return;
        }
        const auto files = config->GetList("files");
        const bool folder =
            files && files->GetSize() == 1 && files->GetDictionary(0)->GetBool("directory");
        if (folder && !state->GetBool("directory")) {
          Complete(id, false,
                   "File input does not support directories, pass individual files instead");
          return;
        }
        if (!folder && count && state->GetBool("directory")) {
          Complete(id, false, "[webkitdirectory] input requires passing a path to a directory");
          return;
        }
        if (count > 1 && !state->GetBool("multiple")) {
          Complete(id, false, "Non-multiple file input can only accept single file");
          return;
        }
        FormUpload(id, generation, config);
      });
}

void FormResolveNode(int id, uint64_t generation, Dict config, std::function<void(Dict)> done) {
  WithFrame(
      id, FrameId(config),
      [this, id, generation, config, done = std::move(done)](int context) mutable {
        const auto finish = [this, id, generation, config, done = std::move(done)](
                                bool, const std::string& json) mutable {
          auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
          auto result = parsed ? parsed->GetDictionary() : nullptr;
          auto remote = result ? result->GetDictionary("result") : nullptr;
          if (!remote || result->HasKey("exceptionDetails")) {
            FormError(id, config->GetString("action"), result);
            return;
          }
          if (remote->GetType("objectId") != VTYPE_STRING) {
            locator_waits_[id] = DetachedWait(config);
            if (SnapshotReferenceGone(id)) return;
            CefPostDelayedTask(TID_UI,
                               new Task([self = CefRefPtr<Source>(this), id, generation, config] {
                                 self->FormAction(id, generation, config);
                               }),
                               20);
            return;
          }
          auto pinned = config->Copy(false);
          pinned->SetString("formNode", remote->GetString("objectId"));
          pinned->SetString("frame", operation_frames_[id]);
          if (config->GetString("action") != "setChecked") {
            done(pinned);
            return;
          }
          auto params = CefDictionaryValue::Create();
          params->SetString("objectId", remote->GetString("objectId"));
          params->SetBool("returnByValue", false);
          params->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
          params->SetString("functionDeclaration",
                            "function(){return this instanceof "
                            "HTMLLabelElement&&this.control?this.control:this;}");
          DevTools(
              id, "Runtime.callFunctionOn", params,
              [this, id, pinned, done = std::move(done)](bool, const std::string& json) mutable {
                auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                auto result = parsed ? parsed->GetDictionary() : nullptr;
                auto control = result ? result->GetDictionary("result") : nullptr;
                if (!control || control->GetType("objectId") != VTYPE_STRING) {
                  Complete(id, false, "Native checkbox node unavailable");
                  return;
                }
                pinned->SetString("formControl", control->GetString("objectId"));
                done(pinned);
              },
              std::nullopt, false, true);
        };
        evaluation_groups_[id].insert(operation_sessions_[id]);
        auto params = CefDictionaryValue::Create();
        params->SetBool("returnByValue", false);
        params->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
        if (config->HasKey("nativeHandle")) {
          const auto handle = handles_.find(config->GetInt("nativeHandle"));
          if (handle == handles_.end()) {
            Complete(id, false, MissingHandle(config->GetInt("nativeHandle")));
            return;
          }
          auto describe = CefDictionaryValue::Create();
          describe->SetString("objectId", handle->second.node_id);
          DevTools(id, "DOM.describeNode", describe,
                   [this, id, context, params, config, finish = std::move(finish)](
                       bool, const std::string& json) mutable {
                     auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                     auto result = parsed ? parsed->GetDictionary() : nullptr;
                     auto node = result ? result->GetDictionary("node") : nullptr;
                     if (!node) {
                       Complete(id, false, "Native DOM node unavailable");
                       return;
                     }
                     auto resolve = CefDictionaryValue::Create();
                     resolve->SetInt("backendNodeId", node->GetInt("backendNodeId"));
                     resolve->SetInt("executionContextId", context);
                     resolve->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
                     DevTools(
                         id, "DOM.resolveNode", resolve,
                         [this, id, params, config, finish = std::move(finish)](
                             bool, const std::string& json) mutable {
                           auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                           auto result = parsed ? parsed->GetDictionary() : nullptr;
                           auto node = result ? result->GetDictionary("object") : nullptr;
                           if (!node || node->GetType("objectId") != VTYPE_STRING) {
                             Complete(id, false, "Native DOM node unavailable");
                             return;
                           }
                           params->SetString("objectId", node->GetString("objectId"));
                           params->SetString(
                               "functionDeclaration",
                               "function(){return " +
                                   std::string(
                                       config->GetString("action") == "setChecked"
                                           ? "this"
                                           : "this instanceof "
                                             "HTMLLabelElement&&this.control?this.control:this") +
                                   ";}");
                           DevTools(id, "Runtime.callFunctionOn", params, std::move(finish),
                                    std::nullopt, false, true);
                         });
                   });
        } else {
          const auto frame = frame_states_.find(FrameId(config));
          if (frame == frame_states_.end()) {
            Complete(id, false, "Native form frame detached");
            return;
          }
          const bool main = QueryNeedsMainWorld(config) && !QueryUsesMultipleWorlds(config);
          const int selected = main ? frame->second.context : context;
          const auto loader = frame->second.loader, session = frame->second.session;
          params->SetInt("contextId", selected);
          params->SetString(
              "expression",
              "(()=>{const nodes=" + QueryExpression(config) + ";if(nodes.length>1&&" +
                  std::string(config->GetType("strict") == VTYPE_BOOL && !config->GetBool("strict")
                                  ? "false"
                                  : "true") +
                  ")throw new Error('Strict locator matched multiple elements');let "
                  "e=nodes[0];return " +
                  std::string(config->GetString("action") == "setChecked"
                                  ? "e"
                                  : "e instanceof HTMLLabelElement&&e.control?e.control:e") +
                  ";})()");
          if (QueryUsesMultipleWorlds(config)) {
            QueryInspect(
                id, config,
                "if(nodes.length>1&&" +
                    std::string(config->GetType("strict") == VTYPE_BOOL &&
                                        !config->GetBool("strict")
                                    ? "false"
                                    : "true") +
                    ")throw new Error('Strict locator matched multiple elements');let "
                    "e=nodes[0];return " +
                    std::string(config->GetString("action") == "setChecked"
                                    ? "e"
                                    : "e instanceof HTMLLabelElement&&e.control?e.control:e") +
                    ";",
                true, false, std::move(finish));
            return;
          }
          if (!main) {
            DevTools(id, "Runtime.evaluate", params, std::move(finish), std::nullopt, false, true);
            return;
          }
          DevTools(
              id, "Runtime.evaluate", params,
              [this, id, generation, config, context, selected, loader, session,
               finish = std::move(finish)](bool ok, const std::string& json) mutable {
                auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                auto result = parsed ? parsed->GetDictionary() : nullptr;
                auto remote = result ? result->GetDictionary("result") : nullptr;
                if (!ok || !result || result->HasKey("exceptionDetails") || !remote ||
                    remote->GetType("objectId") != VTYPE_STRING) {
                  finish(ok, json);
                  return;
                }
                SuiteCutQueryNodeTransfer::AdoptNode(
                    [this, id](const std::string& method, Dict params,
                               SuiteCutQueryNodeTransfer::Result result) {
                      DevTools(id, method, params, std::move(result));
                    },
                    [this, id, generation, config, context, selected, loader, session] {
                      const auto frame = frame_states_.find(FrameId(config));
                      return operations_.IsCurrent(id, generation) &&
                             frame != frame_states_.end() && frame->second.context == selected &&
                             frame->second.utility_context == context &&
                             frame->second.loader == loader && frame->second.session == session;
                    },
                    [this, id, generation](const std::string& error) {
                      if (operations_.IsCurrent(id, generation)) Complete(id, false, error);
                    },
                    remote->GetString("objectId").ToString(), context,
                    "suitecut-automation-" + std::to_string(id),
                    [finish = std::move(finish)](Dict node) mutable {
                      auto result = CefDictionaryValue::Create();
                      result->SetDictionary("result", node);
                      finish(true, Json(result));
                    });
              },
              std::nullopt, false, true);
        }
      },
      true);
}

void FormError(int id, const std::string& action, Dict result) {
  auto details = result ? result->GetDictionary("exceptionDetails") : nullptr;
  auto exception = details ? details->GetDictionary("exception") : nullptr;
  // No page exception: the evaluation lost its document, usually to a
  // navigation. Like Playwright, resolve the element again in the new one.
  if (!details && context_retries_.contains(id) && lost_context_retries_[id] < 20) {
    const auto attempt = ++lost_context_retries_[id];
    const auto entry = operations_.Get(id);
    if (entry) {
      locator_waits_[id] =
          "element in the new document after navigation; retrying " + action + " action";
      CefPostDelayedTask(
          TID_UI, new Task([self = CefRefPtr<Source>(this), id, generation = entry->generation] {
            if (self->operations_.IsCurrent(id, generation)) self->RetryContext(id);
          }),
          std::min(25 * attempt, 250));
      return;
    }
  }
  auto message = exception
                     ? exception->GetString("description").ToString()
                     : "Native form evaluation failed: the element's document changed or closed";
  message = message.substr(0, message.find('\n'));
  if (exception) {
    action_outcomes_.InPage(id, false);
    action_outcomes_.Code(
        id, message.find("Strict locator matched multiple elements") != std::string::npos
                ? "ambiguous"
                : "notApplicable");
  }
  Complete(id, false, action + ": " + message);
}

void FormReleaseNode(int id, Dict config) {
  if (!config->HasKey("formNode")) return;
  std::set<std::string> objects{config->GetString("formNode").ToString()};
  if (config->HasKey("formControl")) objects.insert(config->GetString("formControl").ToString());
  for (const auto& object : objects) {
    auto params = CefDictionaryValue::Create();
    params->SetString("objectId", object);
    SendDevTools("Runtime.releaseObject", params, operation_sessions_[id]);
  }
}

struct FormNativeSelectionWork {
  int owner = 0;
  uint64_t generation = 0;
  std::string session;
};
std::shared_ptr<FormNativeSelectionWork> native_file_selection_;
bool FormFileCurrent(int id, uint64_t generation) {
  if (!operations_.IsCurrent(id, generation)) return false;
  if (operations_.IsExpired(id, generation, Now())) {
    Complete(id, false,
             "Timeout exceeded: native file selection exceeded its original action deadline");
    return false;
  }
  return true;
}
// Chromium takes an empty DOM.setFileInputFiles for a cancelled chooser and
// leaves the input as it was, so an empty list goes through the input's value.
void FormClearFiles(int id, uint64_t generation, Dict config, const std::string& key) {
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", config->GetString("formNode"));
  params->SetString("functionDeclaration", kSuiteCutClearFiles);
  params->SetBool("returnByValue", true);
  context_retries_.erase(id);
  FormFileMutation(id, generation, "Runtime.callFunctionOn", params,
                   [this, id, config, key](bool ok, const std::string& json) {
                     auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                     auto result = parsed ? parsed->GetDictionary() : nullptr;
                     if (!ok || !result || result->HasKey("exceptionDetails")) {
                       FormError(id, "setInputFiles", result);
                       return;
                     }
                     upload_store_.Replace(key, FrameId(config), 0, nullptr);
                     Complete(id, true);
                   });
}
void FormUpload(int id, uint64_t generation, Dict config) {
  if (!operations_.IsCurrent(id, generation)) return;
  if (config->HasKey("uploadToken")) {
    FormPayloadStart(id, generation, config);
    return;
  }
  if (config->GetList("files")->GetSize() == 1 &&
      config->GetList("files")->GetDictionary(0)->GetBool("directory")) {
    FormUploadFolder(id, generation, config);
    return;
  }
  auto describe = CefDictionaryValue::Create();
  describe->SetString("objectId", config->GetString("formNode"));
  DevTools(id, "DOM.describeNode", describe,
           [this, id, generation, config](bool, const std::string& json) {
             auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
             auto result = parsed ? parsed->GetDictionary() : nullptr;
             auto node = result ? result->GetDictionary("node") : nullptr;
             if (!node) {
               Complete(id, false, "Native file input unavailable");
               return;
             }
             const auto key =
                 operation_sessions_[id] + ":" + std::to_string(node->GetInt("backendNodeId"));
             auto staged = std::make_shared<SuiteCutUploadFiles>();
             auto paths = CefListValue::Create();
             size_t bytes = 0;
             bool memory = false;
             std::string token;
             try {
               if (config->HasKey("uploadToken")) {
                 token = config->GetString("uploadToken");
                 const auto found = pending_uploads_.find(token);
                 if (found == pending_uploads_.end())
                   throw std::invalid_argument("Native upload token is missing or expired");
                 for (size_t i = 0; i < found->second.paths.size(); ++i) {
                   if (found->second.received[i] != found->second.expected[i])
                     throw std::invalid_argument("Native upload has incomplete file bytes");
                   paths->SetString(i, found->second.paths[i]);
                 }
                 staged = found->second.files;
                 bytes = found->second.bytes;
                 memory = true;
               } else {
                 const auto files = config->GetList("files");
                 for (size_t i = 0; i < files->GetSize(); ++i) {
                   const auto file = files->GetDictionary(i);
                   const auto path = file->GetString("path").ToString();
                   if (path.find('\0') != std::string::npos ||
                       !std::filesystem::path(path).is_absolute() ||
                       !std::filesystem::is_regular_file(path))
                     throw std::invalid_argument("Upload path must be an absolute regular file");
                   paths->SetString(i, path);
                 }
               }
             } catch (const std::exception& error) {
               Complete(id, false, error.what());
               return;
             }
             if (paths->GetSize() == 0) {
               FormClearFiles(id, generation, config, key);
               return;
             }
             form_uploads_[id] = staged;
             auto params = CefDictionaryValue::Create();
             params->SetList("files", paths);
             params->SetInt("backendNodeId", node->GetInt("backendNodeId"));
             context_retries_.erase(id);
             FormFileMutation(id, generation, "DOM.setFileInputFiles", params,
                              [this, id, generation, config, key, bytes, memory, staged, token](
                                  bool ok, const std::string& json) {
                                if (!ok) {
                                  Complete(id, false, "Native file upload command failed: " + json);
                                  return;
                                }
                                if (!operations_.IsCurrent(id, generation)) return;
                                upload_store_.Replace(key, FrameId(config), bytes,
                                                      memory ? staged : nullptr);
                                if (!token.empty()) DropPendingUpload(token);
                                Complete(id, true);
                              });
           });
}

void DropPendingUpload(const std::string& token) {
  const auto found = pending_uploads_.find(token);
  if (found == pending_uploads_.end()) return;
  pending_upload_bytes_ -= found->second.bytes;
  pending_uploads_.erase(found);
}
void PumpFormUploads() {
  const auto now = Now();
  for (auto it = expired_upload_tokens_.begin(); it != expired_upload_tokens_.end();)
    if (now >= it->second)
      it = expired_upload_tokens_.erase(it);
    else
      ++it;
  std::vector<std::string> expired;
  for (const auto& [token, upload] : pending_uploads_)
    if (now >= upload.expires || (upload.deadline && now >= upload.deadline))
      expired.push_back(token);
  for (const auto& token : expired) {
    const auto found = pending_uploads_.find(token);
    if (found == pending_uploads_.end()) continue;
    const auto owner = found->second.active_owner;
    const auto generation = found->second.active_generation;
    expired_upload_tokens_[token] = now + 60000;
    if (operations_.IsCurrent(owner, generation))
      Complete(owner, false,
               "Timeout exceeded: native upload exceeded its original action or idle deadline");
    DropPendingUpload(token);
  }
}
void FormStageCommand(int id, Dict message) {
  PumpFormUploads();
  const auto action = message->GetString("action").ToString();
  if (action != "uploadAbort" && message->GetType("uploadToken") == VTYPE_STRING &&
      expired_upload_tokens_.contains(message->GetString("uploadToken"))) {
    Complete(id, false,
             "Timeout exceeded: native upload exceeded its original action or idle deadline");
    return;
  }
  if (action == "uploadBegin") {
    const auto metadata = message->GetList("files");
    if (!metadata || metadata->GetSize() == 0) {
      Complete(id, false, "Invalid native upload metadata");
      return;
    }
    SuiteCutPendingUpload upload;
    upload.files = std::make_shared<SuiteCutUploadFiles>();
    if (const auto entry = operations_.Get(id)) upload.deadline = entry->deadline_ms;
    try {
      for (size_t i = 0; i < metadata->GetSize(); ++i) {
        const auto file = metadata->GetDictionary(i);
        // JSON carries sizes past INT32 (2 GiB) as doubles: accept any non-negative
        // integer up to 2^53, the largest exactly representable JSON size.
        const auto kind = file ? file->GetType("size") : VTYPE_INVALID;
        const double declared = kind == VTYPE_INT      ? file->GetInt("size")
                                : kind == VTYPE_DOUBLE ? file->GetDouble("size")
                                                       : -1;
        if (!file || file->GetType("name") != VTYPE_STRING ||
            file->GetType("mimeType") != VTYPE_STRING || !std::isfinite(declared) || declared < 0 ||
            declared > 9007199254740992.0 ||
            declared > static_cast<double>(std::numeric_limits<size_t>::max()) ||
            std::floor(declared) != declared)
          throw std::invalid_argument("Invalid native upload metadata");
        const auto size = static_cast<size_t>(declared);
        if (size > std::numeric_limits<size_t>::max() - upload.bytes)
          throw std::invalid_argument("Native upload total size overflows");
        upload.bytes += size;
        upload.expected.push_back(size);
        upload.received.push_back(0);
        upload.names.push_back(file->GetString("name"));
        upload.mime_types.push_back(file->GetString("mimeType"));
        upload.paths.push_back(upload.files->Stage(file->GetString("name"), ""));
      }
      if (upload.deadline && Now() >= upload.deadline)
        throw std::invalid_argument(
            "Timeout exceeded: native upload exceeded its original action deadline");
    } catch (const std::exception& error) {
      Complete(id, false, error.what());
      return;
    }
    upload.expires = Now() + 60000;
    const auto token = HandleNamespace();
    pending_upload_bytes_ += upload.bytes;
    pending_uploads_.emplace(token, std::move(upload));
    Complete(id, true, "", Literal(token));
    return;
  }
  if (message->GetType("uploadToken") != VTYPE_STRING) {
    Complete(id, false, "Invalid native upload token");
    return;
  }
  const auto token = message->GetString("uploadToken").ToString();
  if (action == "uploadAbort") {
    DropPendingUpload(token);
    Complete(id, true);
    return;
  }
  const auto found = pending_uploads_.find(token);
  if (found == pending_uploads_.end()) {
    Complete(id, false, "Native upload token is missing or expired");
    return;
  }
  if (message->GetType("fileIndex") != VTYPE_INT || message->GetInt("fileIndex") < 0 ||
      static_cast<size_t>(message->GetInt("fileIndex")) >= found->second.paths.size() ||
      message->GetType("base64") != VTYPE_STRING) {
    Complete(id, false, "Invalid native upload chunk");
    return;
  }
  const auto data = CefBase64Decode(message->GetString("base64"));
  const auto index = static_cast<size_t>(message->GetInt("fileIndex"));
  if (!data || data->GetSize() > found->second.expected[index] - found->second.received[index]) {
    Complete(id, false, "Native upload chunk exceeds declared file size");
    return;
  }
  std::string contents(data->GetSize(), '\0');
  if (!contents.empty()) data->GetData(contents.data(), contents.size(), 0);
  try {
    found->second.files->Append(found->second.paths[index], contents);
  } catch (const std::exception& error) {
    DropPendingUpload(token);
    Complete(id, false, error.what());
    return;
  }
  found->second.received[index] += contents.size();
  found->second.expires = Now() + 60000;
  Complete(id, true);
}

struct FormPayloadWork {
  int owner = 0;
  uint64_t generation = 0;
  Dict config;
  std::string token, object;
  SuiteCutPendingUpload upload;
  size_t index = 0, offset = 0;
  std::ifstream stream;
};
void FormPayloadStart(int id, uint64_t generation, Dict config) {
  const auto token = config->GetString("uploadToken").ToString();
  const auto found = pending_uploads_.find(token);
  if (found == pending_uploads_.end()) {
    Complete(id, false, "Native upload token is missing or expired");
    return;
  }
  for (size_t i = 0; i < found->second.paths.size(); ++i)
    if (found->second.received[i] != found->second.expected[i]) {
      Complete(id, false, "Native upload has incomplete file bytes");
      return;
    }
  auto work = std::make_shared<FormPayloadWork>();
  work->owner = id;
  work->generation = generation;
  work->config = config;
  work->token = token;
  work->upload = found->second;
  form_uploads_[id] = work->upload.files;
  context_retries_.erase(id);
  auto metadata = CefListValue::Create();
  for (size_t i = 0; i < work->upload.paths.size(); ++i) {
    auto file = CefDictionaryValue::Create();
    file->SetString("name", work->upload.names[i]);
    file->SetString("mimeType", work->upload.mime_types[i]);
    metadata->SetDictionary(i, file);
  }
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", config->GetString("formNode"));
  auto arguments = CefListValue::Create();
  auto files = CefDictionaryValue::Create();
  files->SetList("value", metadata);
  arguments->SetDictionary(0, files);
  params->SetList("arguments", arguments);
  params->SetString(
      "functionDeclaration",
      "function(metadata){return {input:this,files:metadata.map(file=>({...file,chunks:[]}))};}");
  params->SetString("objectGroup", "suitecut-automation-" + std::to_string(id));
  params->SetBool("returnByValue", false);
  DevTools(id, "Runtime.callFunctionOn", params, [this, work](bool, const std::string& json) {
    auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
    auto result = parsed ? parsed->GetDictionary() : nullptr;
    auto remote = result ? result->GetDictionary("result") : nullptr;
    if (!remote || remote->GetType("objectId") != VTYPE_STRING ||
        result->HasKey("exceptionDetails")) {
      FormError(work->owner, "setInputFiles", result);
      return;
    }
    work->object = remote->GetString("objectId");
    FormPayloadNext(work);
  });
}
void FormPayloadNext(std::shared_ptr<FormPayloadWork> work) {
  const int id = work->owner;
  if (!operations_.IsCurrent(id, work->generation)) return;
  if (work->upload.deadline && Now() >= work->upload.deadline) {
    DropPendingUpload(work->token);
    Complete(id, false, "Timeout exceeded: native upload exceeded its original action deadline");
    return;
  }
  const auto pending = pending_uploads_.find(work->token);
  if (pending != pending_uploads_.end()) pending->second.expires = Now() + 60000;
  if (work->index == work->upload.paths.size()) {
    auto params = CefDictionaryValue::Create();
    params->SetString("objectId", work->object);
    params->SetBool("returnByValue", true);
    params->SetString("functionDeclaration",
                      "function(){const transfer=new DataTransfer();for(const file of "
                      "this.files)transfer.items.add(new "
                      "File(file.chunks,file.name,{type:file.mimeType}));this.input.files=transfer."
                      "files;this.input.dispatchEvent(new "
                      "Event('input',{bubbles:true,composed:true}));this.input.dispatchEvent(new "
                      "Event('change',{bubbles:true}));return true;}");
    FormFileMutation(id, work->generation, "Runtime.callFunctionOn", params,
                     [this, work](bool ok, const std::string& json) {
                       auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
                       auto result = parsed ? parsed->GetDictionary() : nullptr;
                       if (!ok || !result || result->HasKey("exceptionDetails")) {
                         FormError(work->owner, "setInputFiles", result);
                         return;
                       }
                       DropPendingUpload(work->token);
                       Complete(work->owner, true);
                     });
    return;
  }
  const auto size = work->upload.expected[work->index];
  if (work->offset == size) {
    if (work->stream.is_open()) work->stream.close();
    ++work->index;
    work->offset = 0;
    CefPostTask(TID_UI,
                new Task([self = CefRefPtr<Source>(this), work] { self->FormPayloadNext(work); }));
    return;
  }
  if (!work->stream.is_open()) {
    work->stream.open(work->upload.paths[work->index], std::ios::binary);
    if (!work->stream) {
      Complete(id, false, "Cannot read staged native upload file");
      return;
    }
  }
  const auto count = std::min<size_t>(24576, size - work->offset);
  std::string chunk(count, '\0');
  work->stream.read(chunk.data(), static_cast<std::streamsize>(count));
  if (static_cast<size_t>(work->stream.gcount()) != count) {
    Complete(id, false, "Staged native upload file is incomplete");
    return;
  }
  work->offset += count;
  auto params = CefDictionaryValue::Create();
  params->SetString("objectId", work->object);
  params->SetBool("returnByValue", true);
  params->SetString(
      "functionDeclaration",
      "function(index,base64){const text=atob(base64),bytes=new Uint8Array(text.length);for(let "
      "i=0;i<text.length;++i)bytes[i]=text.charCodeAt(i);this.files[index].chunks.push(bytes);}");
  auto arguments = CefListValue::Create();
  auto index = CefDictionaryValue::Create();
  index->SetInt("value", static_cast<int>(work->index));
  arguments->SetDictionary(0, index);
  auto data = CefDictionaryValue::Create();
  data->SetString("value", CefBase64Encode(chunk.data(), chunk.size()));
  arguments->SetDictionary(1, data);
  params->SetList("arguments", arguments);
  DevTools(id, "Runtime.callFunctionOn", params, [this, work](bool, const std::string& json) {
    auto parsed = CefParseJSON(json, JSON_PARSER_RFC);
    auto result = parsed ? parsed->GetDictionary() : nullptr;
    if (!result || result->HasKey("exceptionDetails")) {
      FormError(work->owner, "setInputFiles", result);
      return;
    }
    FormPayloadNext(work);
  });
}

// The reply belongs to the file change, not to the command that asked for it:
// it is still waited for after that command has timed out or was cancelled.
void FormNativeControl(std::shared_ptr<FormNativeSelectionWork> work, const std::string& method,
                       Dict params, DevToolsCallback callback) {
  const int wire = AllocateDevToolsId();
  if (!wire) {
    callback(false, "Native file-selection control id exhausted");
    return;
  }
  devtools_.emplace(
      wire, DevToolsCall{work->owner, suitecut::BindNativeLocatorHandlerAsync(std::move(callback)),
                         work->session, true, true});
  if (!SubmitDevTools(wire, method, params, work->session)) {
    const auto found = devtools_.find(wire);
    if (found != devtools_.end()) {
      auto done = std::exchange(found->second.callback, nullptr);
      devtools_.erase(found);
      done(false, "Native file-selection control dispatch was refused");
    }
  }
}
// A page changes one file input at a time. The next change waits for the reply
// to this one, whatever became of its command.
void FormFileMutation(int id, uint64_t generation, const std::string& method, Dict params,
                      DevToolsCallback callback) {
  if (!FormFileCurrent(id, generation)) return;
  if (native_file_selection_) {
    locator_waits_[id] = "previous native file selection to physically finish";
    CefPostDelayedTask(TID_UI,
                       new Task([self = CefRefPtr<Source>(this), id, generation, method, params,
                                 callback = std::move(callback)]() mutable {
                         self->FormFileMutation(id, generation, method, params,
                                                std::move(callback));
                       }),
                       20);
    return;
  }
  auto work = std::make_shared<FormNativeSelectionWork>();
  work->owner = id;
  work->generation = generation;
  work->session = operation_sessions_[id];
  native_file_selection_ = work;
  FormNativeControl(
      work, method, params,
      [this, work, callback = std::move(callback)](bool ok, const std::string& json) mutable {
        if (FormFileCurrent(work->owner, work->generation)) callback(ok, json);
        if (native_file_selection_ == work) native_file_selection_.reset();
      });
}
void FormUploadFolder(int id, uint64_t generation, Dict config) {
  const auto path = config->GetList("files")->GetDictionary(0)->GetString("path").ToString();
  std::error_code error;
  if (path.find('\0') != std::string::npos || !std::filesystem::path(path).is_absolute() ||
      !std::filesystem::is_directory(path, error)) {
    Complete(id, false, "Upload directory must be an absolute directory path");
    return;
  }
  Complete(id, false,
           "Pinned stock CEF Alloy does not implement native directory enumeration; the isolated "
           "directory adapter requires a verified custom CEF build");
}
