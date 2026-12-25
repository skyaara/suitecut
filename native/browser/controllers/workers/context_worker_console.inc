// SPDX-License-Identifier: MIT
// Included in the context broker; all references are worker Runtime objects.
static double ConsoleWallTime() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}
std::string ConsolePreview(Dict remote, int depth = 0) {
  if (!remote || depth > 3) return "";
  const auto type = remote->GetString("type").ToString(),
             subtype = remote->GetString("subtype").ToString();
  if (type == "string" &&
      (remote->GetType("value") == VTYPE_STRING || remote->GetType("value") == VTYPE_DICTIONARY))
    return suitecut::DevToolsString(remote->GetValue("value"));
  if (remote->HasKey("value"))
    return CefWriteJSON(remote->GetValue("value"), JSON_WRITER_DEFAULT).ToString();
  if (remote->HasKey("unserializableValue")) return remote->GetString("unserializableValue");
  if (subtype == "null") return "null";
  const auto description = suitecut::DevToolsString(remote->GetValue("description"));
  if (remote->GetString("className") == "DedicatedWorkerGlobalScope" ||
      remote->GetString("className") == "SharedWorkerGlobalScope" ||
      remote->GetString("className") == "ServiceWorkerGlobalScope")
    return description;
  if (subtype == "error" || remote->GetString("className") == "Window" ||
      remote->GetString("className") == "Promise")
    return description;
  auto preview = remote->GetDictionary("preview");
  auto properties = preview ? preview->GetList("properties") : nullptr;
  if (properties && (type == "object" || subtype == "array")) {
    const bool array = subtype == "array";
    if (array) {
      std::vector<SuiteCutConsoleArrayProperty> items;
      for (std::size_t i = 0; i < properties->GetSize(); ++i) {
        const auto property = properties->GetDictionary(i);
        if (!property) continue;
        auto child = property->GetDictionary("valuePreview");
        const auto rendered = child ? ConsolePreview(child, depth + 1)
                              : property->GetString("type") == "function"
                                  ? "Function"
                                  : suitecut::DevToolsString(property->GetValue("value"));
        items.push_back({suitecut::DevToolsString(property->GetValue("name")), rendered});
      }
      const auto text =
          SuiteCutFormatConsoleArray(description, items, preview->GetBool("overflow"));
      return suitecut::DevToolsTruncateWTF8(text, text.size());
    }
    std::string text = "{";
    for (std::size_t i = 0; i < properties->GetSize(); ++i) {
      const auto property = properties->GetDictionary(i);
      if (!property) continue;
      if (i) text += ", ";
      if (!array) text += suitecut::DevToolsString(property->GetValue("name")) + ": ";
      auto child = property->GetDictionary("valuePreview");
      if (child)
        text += ConsolePreview(child, depth + 1);
      else if (property->GetString("type") == "function")
        text += "Function";
      else
        text += suitecut::DevToolsString(property->GetValue("value"));
    }
    if (preview->GetBool("overflow")) text += ", …";
    return text + (array ? "]" : "}");
  }
  return description.empty() ? type : description;
}

SuiteCutConsoleJournal console_journal_;
void NativeWorkerInitialRequestSession(const std::string&, const std::string&, const std::string&,
                                       const std::string&) {}  // Broker has no document requests.
void ContextConsoleEvent(Dict data, const std::string& session) {
  if (!worker_sessions_.contains(session)) return;
  if (!WorkerEventAvailable()) return;
  const auto original_sequence = event_sequence_ + 1;
  auto args = data->GetList("args");
  std::string text;
  if (args)
    for (size_t i = 0; i < args->GetSize(); ++i) {
      if (i) text += " ";
      text += ConsolePreview(args->GetDictionary(i));
    }
  const auto type = data->GetString("type").ToString();
  auto info = CefDictionaryValue::Create();
  info->SetString("type", type);
  suitecut::DevToolsSetString(info, "text", text);
  info->SetDouble("sequence", double(event_sequence_ + 1));
  WorkerConsoleMetadata(info, session);
  const auto timestamp = data->GetType("timestamp") == VTYPE_INT ? double(data->GetInt("timestamp"))
                                                                 : data->GetDouble("timestamp");
  info->SetDouble("timestamp",
                  std::isfinite(timestamp) && timestamp >= 0 ? timestamp : ConsoleWallTime());
  auto stack = data->GetDictionary("stackTrace");
  auto calls = stack ? stack->GetList("callFrames") : nullptr;
  auto original = calls && calls->GetSize() ? calls->GetDictionary(0) : nullptr;
  auto location = CefDictionaryValue::Create();
  const auto url = original ? suitecut::DevToolsString(original->GetValue("url")) : "";
  const int line = original ? std::max(0, original->GetInt("lineNumber")) : 0;
  suitecut::DevToolsSetString(location, "url", url);
  location->SetInt("line", line);
  location->SetInt("lineNumber", line);
  location->SetInt("columnNumber", original ? std::max(0, original->GetInt("columnNumber")) : 0);
  info->SetDictionary("location", location);
  auto metadata = CefListValue::Create();
  std::vector<int> retained;
  if (args)
    for (size_t i = 0; i < args->GetSize(); ++i) {
      auto value =
          WorkerConsoleRetain(args->GetDictionary(i), session, data->GetInt("executionContextId"));
      if (!value) {
        info->SetString("argumentsError",
                        "Native context worker console argument retention unavailable");
        break;
      }
      retained.push_back(value->GetInt("handle"));
      metadata->SetDictionary(i, value);
    }
  if (info->HasKey("argumentsError")) {
    for (int id : retained) WorkerConsoleDrop(id);
    metadata = CefListValue::Create();
    if (args)
      for (size_t i = retained.size(); i < args->GetSize(); ++i) {
        auto value = args->GetDictionary(i);
        if (value && value->GetType("objectId") == VTYPE_STRING) {
          auto release = CefDictionaryValue::Create();
          release->SetString("objectId", value->GetString("objectId"));
          SendDevTools("Runtime.releaseObject", release, session);
        }
      }
  }
  info->SetList("arguments", metadata);
  const auto json = Json(info);
  const auto admitted = WorkerEventSequence();
  if (!admitted || *admitted != original_sequence) {
    for (int id : retained) WorkerConsoleDrop(id);
    if (admitted)
      EventCursorFailed("Native context worker console sequence changed during capture");
    return;
  }
  const auto sequence = *admitted;
  console_journal_.Push(sequence, json);
  JournalEvent(sequence, "console", json);
  if (auto owner = owner_.lock()) owner->hooks_.console(context_, info);
}
void ContextConsoleControl(int owner, Dict config) {
  const auto action = config->GetString("action").ToString();
  if (action == "console") {
    const auto params = config->GetDictionary("params");
    if (!params) {
      Complete(owner, false, "Invalid native context worker console command");
      return;
    }
    const auto operation = params->GetString("action").ToString();
    if (operation == "clear") {
      console_journal_.Clear();
      WorkerConsoleClear();
      Complete(owner, true);
      return;
    }
    if (operation != "list") {
      Complete(owner, false, "Unsupported native context worker console command");
      return;
    }
    auto list = CefListValue::Create();
    const auto records = console_journal_.Read(true);
    for (size_t i = 0; i < records.size(); ++i)
      list->SetValue(i, CefParseJSON(records[i], JSON_PARSER_RFC));
    auto value = CefValue::Create();
    value->SetList(list);
    Complete(owner, true, "", CefWriteJSON(value, JSON_WRITER_DEFAULT));
    return;
  }
  Complete(owner, false, "Unsupported native context worker console control");
}
