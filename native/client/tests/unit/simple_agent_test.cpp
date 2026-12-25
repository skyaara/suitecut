// SPDX-License-Identifier: MIT
// Controlled real-transport seam, not a browser correctness claim.
#include "suitecut/simple_agent.hpp"
#include <chrono>
#include <cstdint>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <unistd.h>
using suitecut::Json;
using namespace std::chrono_literals;
namespace {
void check(bool value, const char* why) {
  if (!value) throw std::runtime_error(why);
}
void packet(Json head, const Json& value = {}) {
  const auto data = head.at("type") == Json("ready") ? std::string{} : value.dump();
  head["version"] = 1;
  head["bytes"] = data.size();
  const auto text = head.dump();
  const auto n = static_cast<std::uint32_t>(text.size());
  const char prefix[]{static_cast<char>(n), static_cast<char>(n >> 8), static_cast<char>(n >> 16),
                      static_cast<char>(n >> 24)};
  std::cout.write(prefix, 4)
      .write(text.data(), static_cast<std::streamsize>(text.size()))
      .write(data.data(), static_cast<std::streamsize>(data.size()))
      .flush();
}
int engine() {
  packet(Json{{"type", "ready"}, {"pageId", 1}, {"timestampMs", 1}, {"cefVersion", "simple-test"}});
  int mutations = 0, snapshots = 0;
  bool many = false, deep = false;
  int unsettled = 0, settles = 0;
  // Each re-render gives the page's elements new refs and makes the ones before it stale.
  int generation = 0;
  bool extra = false, dialog = false;
  // Pages 2 and 3 are tabs that can close themselves.
  std::set<std::int64_t> closed;
  const auto page_closed = [](std::int64_t page) {
    packet(Json{{"type", "context"}}, Json{{"event", "page-closed"}, {"pageId", page}});
  };
  Json last;
  std::string line;
  while (std::getline(std::cin, line)) {
    const auto q = Json::parse(line);
    const auto command = q.at("command").as_string();
    Json result;
    bool ok = true;
    std::string error;
    Json failure = Json::object{};
    const auto page = q.contains("pageId") ? q.at("pageId").as_int() : 1;
    std::int64_t closing = 0;
    if (command == "context") {
      // No list of pages to give; a page that is closed already is closed at once.
      ok = q.at("action") == Json("closePage");
      error = ok ? "" : "The fixture keeps no such list";
    } else if (closed.contains(page)) {
      ok = false;
      error = "Native page is closed or unknown";
    } else if (command == "snapshotReferences" && page != 1 && unsettled == 9) {
      // It closes under the reading: the reply that says so comes before the event.
      ok = false;
      unsettled = 0;
      closing = page;
      error = "Native page is closed";
      failure = Json{{"code", "pageClosed"}};
    } else if (command == "snapshotReferences" && dialog) {
      ok = false;
      error = "A dialog is open and the page waits for its answer";
      failure = Json{{"code", "dialogOpen"}};
    } else if (command == "snapshotReferences" && unsettled) {
      ++snapshots;
      ok = false;
      // A negative count stands for a failure that reading again cannot cure.
      error = unsettled > 1    ? "Native aggregate snapshot frame context unavailable"
              : unsettled == 1 ? "Native query document changed during builtin selection"
                               : "Native aggregate snapshot merge unavailable";
      unsettled -= unsettled > 0 ? 1 : -1;
    } else if (command == "snapshotReferences") {
      ++snapshots;
      Json::array nodes;
      for (int i = 0; i < (many ? 4200 : extra ? 3 : 2); ++i)
        nodes.emplace_back(
            Json{{"role", i ? "button" : "generic"},
                 {"name", i ? "Run" : "Password"},
                 {"ref", (generation ? "native_g" + std::to_string(generation) + "_doc_"
                                     : std::string("native_doc_")) +
                             std::to_string(i)},
                 {"inputType", i ? "button" : "password"},
                 {"readOnly", false},
                 {"editable", !i}});
      if (!nodes.empty()) {
        nodes[0]["fixtureBoxes"] = q.at("accessibilityBoxes");
        nodes[0]["fixtureDepth"] = q.contains("referenceDepth") ? q.at("referenceDepth") : Json(-1);
        nodes[0]["fixtureFrame"] = q.contains("frame") ? q.at("frame") : Json("main");
      }
      if (deep) {
        // A page nested 200000 elements deep, with a control at the bottom and a named group at
        // every level.
        Json level = Json{{"role", "button"}, {"name", "Deepest"}, {"ref", "native_deep"}};
        for (int i = 0; i < 200000; ++i) {
          Json group{{"role", "group"}, {"name", "Level"}};
          Json::array children;
          children.push_back(std::move(level));
          group["children"] = Json(std::move(children));
          level = std::move(group);
        }
        nodes.clear();
        nodes.push_back(std::move(level));
      }
      result = Json{{"snapshotJSON", Json(nodes).dump()}};
    } else if (command == "evaluate") {
      const auto expression = q.at("expression").as_string();
      Json value;
      if (expression == "location.href")
        value = "https://fixture.test/";
      else if (expression == "document.title")
        value = "Fixture";
      else if (expression == "report")
        value = Json{{"mutations", mutations},
                     {"snapshots", snapshots},
                     {"settles", settles},
                     {"last", last}};
      else if (expression.find("suitecut.settle") != std::string::npos) {
        ++settles;  // The page's own wait for input to be taken in: settled at once here.
        value = true;
      } else if (expression == "many")
        many = true;
      else if (expression == "deep")
        deep = true;
      else if (expression == "unsettled")
        unsettled = 2;
      else if (expression == "rerender")
        ++generation;
      else if (expression == "extra")
        extra = true;
      else if (expression == "plain")
        extra = false;
      else if (expression == "broken")
        unsettled = -1;
      else if (expression == "close")
        page_closed(closing = page);
      else if (expression == "closing")
        unsettled = 9;
      result = Json{{"result", Json{{"value", value}}}};
    } else if (command == "queryEvaluate") {
      result = Json{{"result", Json{{"value", q.contains("elementState")
                                                  ? Json(q.at("state") != Json("hidden"))
                                                  : Json("Visible text")}}}};
    } else if (command == "frames")
      result = Json::array{Json{{"id", "frame_1"}}};
    else if (command == "dialog") {
      if (q.at("action") == Json("handle")) dialog = false;
      auto open = Json::array{};
      if (dialog) open.push_back(Json{{"id", "1"}, {"type", "confirm"}, {"message", "Sure?"}});
      result = Json{{"dialogs", std::move(open)}};
    } else if (command == "requests") {
      // What an action set off, as the engine tells it; the page's own requests are among it.
      if (q.at("action") == Json("watch"))
        result = Json{{"watch", 1}};
      else {
        const auto row = [](const char* method, const char* url, const char* type, int status) {
          return Json{{"method", method}, {"url", url}, {"type", type}, {"status", status}};
        };
        Json::array rows;
        if (last.contains("key") && last.at("key") == Json("S")) {
          rows = {row("POST", "https://fixture.test/api/save?token=abc", "Fetch", 200),
                  row("POST", "https://fixture.test/api/save?token=abd", "Fetch", 200),
                  row("GET", "https://fixture.test/list", "Fetch", 200),
                  row("GET", "https://api.other.test/me", "XHR", 401),
                  row("POST", "https://fixture.test/beacon", "Ping", 204)};
          rows.push_back(Json{{"method", "GET"},
                              {"url", "https://fixture.test/slow"},
                              {"type", "Fetch"},
                              {"pending", true}});
        }
        result = Json{{"waited", false}, {"requests", std::move(rows)}};
      }
    } else if (command == "artifact")
      result = Json{{"data", "iVBORw0KGgo="}};
    else if (command != "cancel" && generation && q.dump().find("native_") != std::string::npos &&
             q.dump().find("native_g" + std::to_string(generation) + "_") == std::string::npos) {
      // Input aimed at an element a re-render replaced is refused before anything is sent.
      ok = false;
      error =
          "The element this snapshot ref named is no longer in the page; take a new "
          "snapshot\nCall log:\n - fixture";
      failure = Json{{"code", "staleReference"}, {"input", "notSent"}};
    } else if (q.contains("key") &&
               (q.at("key") == Json("COVERED") || q.at("key") == Json("COVERED_DIALOG"))) {
      // Refused after the wait, before input: another control was in the way throughout.
      if (q.at("key") == Json("COVERED_DIALOG")) dialog = true;
      ok = false;
      error = "press: Native operation timed out";
      failure = Json{{"code", "covered"},
                     {"waitingFor", "another element covers it"},
                     {"timedOut", true},
                     {"input", "notSent"}};
    } else if (command != "cancel") {
      ++mutations;
      last = q;
      if (q.contains("key") && q.at("key") == Json("FAIL")) {
        ok = false;
        error = "Fixture input failed after dispatch";
      }
      if (q.contains("key") && q.at("key") == Json("DIALOG")) {
        dialog = true;
        ok = false;
        error = "Fixture input stopped by a dialog";
      }
      if (q.contains("key") && q.at("key") == Json("SLOW")) std::this_thread::sleep_for(150ms);
    }
    Json head{{"type", "response"}, {"id", q.at("id")}, {"ok", ok}, {"error", error}};
    if (!failure.as_object().empty()) head["failure"] = failure;
    packet(std::move(head), result);
    if (closing) closed.insert(closing);
    if (closing && !ok) page_closed(closing);
  }
  return 0;
}
std::string first(const Json& observation) {
  return observation.at("snapshot").at(0).at("ref").as_string();
}
// A tab that closed itself: the one that was active before it is active again, the next
// observation says so, and no input meant for the closed tab goes to another.
void closed_tabs(suitecut::AgentDriver& driver, suitecut::SimpleAgent& simple) {
  const auto pages = [&](const char* action, int page) {
    return driver.call("pages", Json{{"action", action}, {"pageId", page}});
  };
  const auto run = [&](const char* expression) {
    return driver.call("evaluate", Json{{"expression", expression}});
  };
  const auto refused = [](const Json& result, int page) {
    return !result.at("ok").as_bool() && result.at("execution") == Json("notSent") &&
           result.at("error").at("code") == Json("pageClosed") &&
           result.at("closedPageId") == Json(page);
  };
  for (const int page : {2, 3}) pages("adopt", page);
  pages("switch", 2);
  pages("switch", 3);
  const auto ref = first(simple.call("observe"));
  run("close");
  const auto listed = driver.call("pages");
  check(listed.at("activePageId") == Json(2) && listed.at("pages").as_array().size() == 2,
        "A closed tab leaves the list and the one before it is active");
  const auto seen = simple.call("observe", Json{{"scope", "#gone"}, {"format", "outline"}});
  check(seen.at("ok").as_bool() && seen.at("closedPageId") == Json(3),
        "The next observation says which tab closed");
  check(!simple.call("observe").contains("closedPageId"), "It is said once");
  // It closes while it is read, and the reply to that comes before the browser's event.
  run("closing");
  const auto under = simple.call("observe");
  check(under.at("ok").as_bool() && under.at("closedPageId") == Json(2) &&
            driver.call("pages").at("activePageId") == Json(1),
        "A tab that closes under a reading gives way to the one before it");
  // Input for a tab that is gone.
  for (const int page : {4, 5, 6, 7}) {
    pages("adopt", page);
    pages("switch", page);
    simple.call("observe");
    run("close");
    check(driver.call("pages").at("activePageId") == Json(1), "Page 1 is active again");
    const auto held = run("report").at("mutations");
    const auto result =
        page == 4 ? simple.call("act", Json{{"action", "press"}, {"key", "Enter"}})
        : page == 5
            ? simple.call("act", Json{{"response", "none"},
                                      {"actions",
                                       Json::array{Json{{"action", "press"}, {"key", "Enter"}}}}})
        : page == 6 ? simple.call("act", Json{{"action", "click"}, {"ref", ref}})
                    : simple.call("act", Json{{"action", "click"}, {"ref", "button \"Run\""}});
    check(refused(result, page) && run("report").at("mutations") == held &&
              (page == 5) != result.contains("observation"),
          "Input meant for a closed tab goes to no other");
    check(simple.call("act", Json{{"action", "press"}, {"key", "Tab"}}).at("ok").as_bool(),
          "The tab that is active now takes the next input");
  }
  // One the agent chose itself since needs no such word.
  pages("adopt", 8);
  pages("switch", 8);
  run("close");
  pages("switch", 1);
  check(simple.call("act", Json{{"action", "press"}, {"key", "Tab"}}).at("ok").as_bool(),
        "A tab chosen after one closed takes input");
  // Closed on request: the one before it is active too, and nobody is told.
  for (const int page : {9, 10}) {
    pages("adopt", page);
    pages("switch", page);
  }
  check(pages("close", 10).at("activePageId") == Json(9) &&
            pages("close", 9).at("activePageId") == Json(1) &&
            !simple.call("observe").contains("closedPageId"),
        "Closing a tab goes back to the one before it");
}
// An agent's files root (FilesRoot): traversal, links, absolute paths outside
// it, new files over old ones and programs are refused before anything is
// sent; files inside go to the engine by their resolved path; without a root
// (a host's calls) paths go as given.
void files_root(suitecut::AgentDriver& driver) {
  namespace fs = std::filesystem;
  char made[] = "/tmp/sc-agent-files-XXXXXX";
  check(::mkdtemp(made) != nullptr, "Files scratch directory");
  const std::string scratch = made;
  try {
    check(fs::is_directory(scratch) && !fs::exists(scratch + "/root"), "Fresh scratch");
    auto root = std::make_shared<const suitecut::FilesRoot>(scratch + "/root");
    const auto base = root->path();
    check(base == fs::canonical(scratch + "/root").string() &&
              (fs::status(base).permissions() & fs::perms::all) == fs::perms::owner_all,
          "A missing root is made private and kept resolved");
    const auto bad_root = [](const std::string& directory) {
      try {
        suitecut::FilesRoot{directory};
        return false;
      } catch (const std::exception&) {
        return true;
      }
    };
    check(bad_root("/") && bad_root("relative") && bad_root(scratch + "/no/such/parent"),
          "The root is an absolute directory other than /, in a parent that exists");
    std::ofstream(base + "/inside.txt") << "in";
    std::ofstream(scratch + "/outside.txt") << "out";
    check(::symlink((scratch + "/outside.txt").c_str(), (base + "/link.txt").c_str()) == 0 &&
              ::symlink(scratch.c_str(), (base + "/out").c_str()) == 0,
          "Links in the root");
    const auto refused = [&](const std::string& path, suitecut::FileUse use) {
      try {
        root->check(path, use);
        return false;
      } catch (const suitecut::PathRefused&) {
        return true;
      }
    };
    using suitecut::FileUse;
    for (const auto& path :
         {scratch + "/outside.txt", std::string("/etc/hosts"), std::string("../outside.txt"),
          base + "/../outside.txt", std::string("a/../inside.txt"), std::string("link.txt"),
          std::string("out/outside.txt"), std::string("missing.txt"), std::string(""),
          std::string("in\0side", 7), base})
      check(refused(path, FileUse::read),
            "A read outside the root, by .., by a link or of "
            "nothing is refused");
    for (const auto& path :
         {scratch + "/new.txt", std::string("inside.txt"), std::string("link.txt"),
          std::string("out/new.txt"), std::string("../new.txt")})
      check(refused(path, FileUse::create),
            "A new file outside the root, over a file or a link "
            "is refused");
    try {
      root->check("sub/new.txt", FileUse::create);
      check(false, "A new file in a missing directory is refused");
    } catch (const suitecut::PathRefused& refusal) {
      check(std::string(refusal.what()).starts_with("No such directory in the files root"),
            "A missing directory in the root is named as such");
    }
    check(refused(scratch, FileUse::directory) && refused("out", FileUse::directory) &&
              refused("inside.txt", FileUse::directory),
          "A directory outside the root, a linked one or a file is refused");
    check(root->check("inside.txt", FileUse::read) == base + "/inside.txt" &&
              root->check(base + "//./inside.txt", FileUse::read) == base + "/inside.txt" &&
              root->check(scratch + "/root/inside.txt", FileUse::read) == base + "/inside.txt",
          "A file in the root resolves however it is spelled");
    check(root->check("new.txt", FileUse::create) == base + "/new.txt" &&
              !fs::exists(base + "/new.txt"),
          "A new file in the root is allowed and not made");
    check(root->check(".", FileUse::directory) == base &&
              root->check(base + "/", FileUse::directory) == base &&
              root->check("downloads", FileUse::directory) == base + "/downloads" &&
              fs::is_directory(base + "/downloads"),
          "The root and a new directory in it are allowed; the new one is made");

    const auto mutations = [&] {
      return driver.call("evaluate", Json{{"expression", "report"}}).at("mutations");
    };
    const auto last = [&] {
      return driver.call("evaluate", Json{{"expression", "report"}}).at("last");
    };
    const auto throws = [&](const char* tool, Json arguments) {
      try {
        driver.call(tool, arguments);
        return false;
      } catch (const suitecut::PathRefused&) {
        return true;
      }
    };
    const Json input{{"kind", "css"}, {"value", "input"}};
    const auto upload = [&](const std::string& path) {
      return Json{{"target", input}, {"files", Json::array{Json(path)}}};
    };
    driver.set_files_root(root);
    check(driver.files_root() == root.get(), "The driver keeps the root");
    const auto before = mutations();
    check(throws("upload", upload(scratch + "/outside.txt")) &&
              throws("upload", upload("../outside.txt")) && throws("upload", upload("link.txt")) &&
              throws("upload", upload("out/outside.txt")),
          "An agent's upload outside the root is refused");
    check(throws("download", Json{{"fields", Json{{"action", "saveAs"},
                                                  {"downloadId", "d"},
                                                  {"path", scratch + "/saved"}}}}) &&
              throws("download", Json{{"fields", Json{{"action", "saveAs"},
                                                      {"downloadId", "d"},
                                                      {"path", "inside.txt"}}}}) &&
              throws("download",
                     Json{{"fields", Json{{"action", "setDirectory"}, {"path", "/tmp"}}}}),
          "An agent's download outside the root or over a file is refused");
    check(throws("recording",
                 Json{{"fields", Json{{"action", "start"}, {"path", scratch + "/clip.webm"}}}}) &&
              throws("recording", Json{{"fields", Json{{"action", "start"},
                                                       {"path", "clip.webm"},
                                                       {"ffmpegPath", "/bin/sh"}}}}),
          "An agent's recording outside the root, or with its own program, is refused");
    check(throws("image_compare", Json{{"expectedPath", "link.txt"}}) &&
              throws("image_compare",
                     Json{{"expectedPath", "inside.txt"}, {"diffPath", scratch + "/diff.png"}}),
          "An agent's image files outside the root are refused");
    check(
        throws("tracing",
               Json{{"fields", Json{{"action", "start"}, {"path", scratch + "/trace.json"}}}}) &&
            throws("profiler", Json{{"fields", Json{{"action", "start"}, {"path", "inside.txt"}}}}),
        "An agent's trace or profile outside the root or over a file is refused");
    const auto batch = driver.call(
        "batch", Json{{"actions", Json::array{Json{{"action", "press"}, {"key", "Tab"}},
                                              Json{{"action", "upload"},
                                                   {"target", input},
                                                   {"files", Json::array{Json("/etc/hosts")}}}}},
                      {"finalObservation", false}});
    check(batch.at("ok") == Json(false) && batch.at("error").at("code") == Json("pathRefused") &&
              batch.at("error").at("index") == Json(1),
          "A batch that uploads outside the root fails before dispatch");
    check(mutations() == before, "No refused call reached the engine");

    driver.call("upload", upload("inside.txt"));
    check(last().at("files").at(0).at("path") == Json(base + "/inside.txt"),
          "A file in the root goes to the engine by its resolved path");
    driver.call("batch",
                Json{{"actions", Json::array{Json{{"action", "upload"},
                                                  {"target", input},
                                                  {"files", Json::array{Json("inside.txt")}}}}},
                     {"finalObservation", false}});
    check(last().at("files").at(0).at("path") == Json(base + "/inside.txt"),
          "A batch's upload goes by its resolved path too");
    // Raw tools are outside the root (see FilesRoot): they go as given.
    driver.call("devtools", Json{{"method", "Page.setDownloadBehavior"},
                                 {"params", Json{{"behavior", "allow"}, {"downloadPath", "dl"}}}});
    check(last().dump().find("\"dl\"") != std::string::npos,
          "A raw DevTools call is not rewritten");
    // Page data that looks like a path is not a file: a storage state with an
    // IndexedDB key path and a record naming a file restores as it is.
    bool storage_refused = false;
    try {
      Json store{{"name", "files"}, {"keyPath", "path"}};
      store["records"] = Json::array{Json{{"value", Json{{"path", "/x"}}}}};
      Json database{{"name", "db"}};
      database["stores"] = Json::array{store};
      Json origin{{"origin", "https://fixture.test"}};
      origin["indexedDB"] = Json::array{database};
      Json fields{{"action", "setState"}};
      fields["state"] = Json{{"origins", Json::array{origin}}};
      driver.call("storage", Json{{"fields", fields}});
    } catch (const suitecut::PathRefused&) {
      storage_refused = true;
    } catch (const std::exception&) {
      // The fixture engine has no storage; only a path refusal matters here.
    }
    check(!storage_refused, "A storage state's key paths and records are not checked as files");

    driver.set_files_root(nullptr);
    driver.call("upload", upload(scratch + "/outside.txt"));
    check(last().at("files").at(0).at("path") == Json(scratch + "/outside.txt"),
          "Without a root (a host's call) a path goes as given");
  } catch (...) {
    driver.set_files_root(nullptr);
    fs::remove_all(scratch);
    throw;
  }
  fs::remove_all(scratch);
}
}  // namespace
int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i)
    if (std::string(argv[i]) == "--simple-test-engine") return engine();
  try {
    suitecut::LaunchOptions options;
    options.executable = std::filesystem::canonical(argv[0]).string();
    options.arguments = {"--simple-test-engine"};
    auto browser = suitecut::Browser::launch(options);
    suitecut::AgentDriver driver(browser);
    suitecut::SimpleAgent simple(driver);
    const auto catalog = suitecut::SimpleAgent::tools();
    check(catalog.as_array().size() == 3 && catalog.at(0).at("name") == Json("observe") &&
              catalog.at(1).at("name") == Json("act") && catalog.at(2).at("name") == Json("wait"),
          "Exactly three tools");
    auto observed = simple.call("observe");
    const auto old = first(observed);
    check(old == "e1" && observed.at("controls").at(0).at("inputType") == Json("password"),
          "Public control metadata and short refs");
    const auto acted =
        simple.call("act", Json{{"action", "fill"}, {"ref", old}, {"value", "secret"}});
    check(acted.at("ok").as_bool() && acted.at("delivered").as_bool() &&
              acted.at("effect") == Json("unverified") &&
              acted.at("completion") == Json("unverified"),
          "Delivered input is not verified task completion");
    const auto current = first(acted.at("observation"));
    check(current == old, "An element that stayed in the page lost its ref");
    const auto before = driver.call("evaluate", Json{{"expression", "report"}}).at("mutations");
    const auto stale = simple.call("act", Json{{"action", "click"}, {"ref", "e999999"}});
    check(!stale.at("ok").as_bool() && stale.at("execution") == Json("notSent"),
          "Unknown ref rejected before dispatch");
    check(driver.call("evaluate", Json{{"expression", "report"}}).at("mutations") == before,
          "Unknown ref never mutates");
    auto failure = simple.call("act", Json{{"action", "press"}, {"key", "FAIL"}});
    check(failure.at("execution") == Json("outcomeUnknown") && failure.at("delivered").is_null() &&
              failure.at("error").at("cause") == Json("Fixture input failed after dispatch") &&
              failure.contains("observation"),
          "Original failure preserved with uncertainty and fresh observation");
    // What the engine refused before input is not an unknown outcome.
    const auto count = [&] {
      return driver.call("evaluate", Json{{"expression", "report"}}).at("mutations");
    };
    auto held = count();
    const auto covered = simple.call("act", Json{{"action", "press"}, {"key", "COVERED"}});
    check(!covered.at("ok").as_bool() && covered.at("execution") == Json("notSent") &&
              covered.at("delivered") == Json(false) && count() == held,
          "An action refused before input says that nothing was sent");
    // A dialog the action opened: what it did is unknown until the dialog is answered.
    const auto opened = simple.call("act", Json{{"action", "press"}, {"key", "DIALOG"}});
    check(opened.at("error").at("code") == Json("dialogOpen") &&
              opened.at("execution") == Json("outcomeUnknown") &&
              opened.at("dialogs").as_array().size() == 1,
          "An action stopped by its own dialog names it");
    // Nor is the page read, and the answer to that names the dialog too.
    const auto unseen = simple.call("observe", Json{{"scope", "#stopped"}});
    check(unseen.at("error").at("code") == Json("dialogOpen") &&
              unseen.at("dialogs").at(0).at("message") == Json("Sure?"),
          "A page a dialog has stopped is not said to have timed out");
    const auto stalled = simple.call("wait", Json{{"text", "Never"}, {"timeoutMs", 1000}});
    check(stalled.at("error").at("code") == Json("dialogOpen") && stalled.contains("dialogs"),
          "Nor is a wait");
    // From then on input is refused before it is sent, and says so.
    held = count();
    const auto refused = simple.call("act", Json{{"action", "press"}, {"key", "Tab"}});
    check(refused.at("error").at("code") == Json("dialogOpen") &&
              refused.at("execution") == Json("notSent") &&
              refused.at("delivered") == Json(false) &&
              refused.at("dialogs").at(0).at("message") == Json("Sure?") && count() == held,
          "No input is sent to a page a dialog has stopped");
    check(simple.call("act", Json{{"action", "dialog"}, {"accept", true}}).at("ok").as_bool() &&
              simple.call("act", Json{{"action", "press"}, {"key", "Tab"}}).at("ok").as_bool(),
          "The dialog's answer lets the page take input again");
    // One that opened by itself while the action waited: the action still sent nothing.
    const auto overtaken = simple.call("act", Json{{"action", "press"}, {"key", "COVERED_DIALOG"}});
    check(overtaken.at("error").at("code") == Json("dialogOpen") &&
              overtaken.at("execution") == Json("notSent"),
          "A dialog that overtook an unsent action does not make it delivered");
    simple.call("act", Json{{"action", "dialog"}, {"accept", false}});
    closed_tabs(driver, simple);
    const auto saved =
        simple.call("act", Json{{"action", "press"}, {"key", "S"}, {"response", "outline"}});
    check(
        saved.at("ok").as_bool() &&
            saved.at("requests") == Json(Json::array{Json("POST /api/save 200 (2 times)"),
                                                     Json("GET https://api.other.test/me 401")}) &&
            saved.at("unsettled") == Json(Json::array{Json("GET /slow")}),
        "An action lists the requests that changed something, failed or are unanswered");
    check(!simple.call("act", Json{{"action", "press"}, {"key", "A"}, {"response", "outline"}})
               .contains("requests"),
          "An action without such requests lists none");
    const auto confirmed =
        simple.call("act", Json{{"action", "press"},
                                {"key", "Tab"},
                                {"expect", Json{{"url", "https://fixture.test/"}}}});
    check(confirmed.at("effect") == Json("confirmed") &&
              confirmed.at("completion") == Json("unverified"),
          "UI predicate distinct from task grade");
    const auto changed = simple.call("wait", Json{{"changed", true}, {"timeoutMs", 100}});
    check(!changed.at("ok").as_bool(), "Regenerated aliases do not count as semantic change");
    simple.call("observe", Json{{"boxes", true}, {"depth", 12}, {"frame", "frame_1"}});
    check(!simple.call("wait", Json{{"changed", true}, {"timeoutMs", 100}}).at("ok").as_bool(),
          "Changed compares identical box/depth/frame observation settings");
    const auto started = std::chrono::steady_clock::now();
    const auto slow =
        simple.call("act", Json{{"action", "press"}, {"key", "SLOW"}, {"timeoutMs", 60}});
    check(!slow.at("ok").as_bool() && slow.at("execution") == Json("outcomeUnknown") &&
              std::chrono::steady_clock::now() - started < 130ms,
          "One action/observation deadline bounds timeout");
    // Let the controlled late response retire without racing subsequent tests.
    std::this_thread::sleep_for(180ms);
    observed = simple.call("observe");
    const auto baseline = driver.call("evaluate", Json{{"expression", "report"}});
    auto sequence = simple.call(
        "act",
        Json{{"actions",
              Json::array{Json{{"action", "mouse"}, {"event", "move"}, {"x", 10}, {"y", 20}},
                          Json{{"action", "keyboard"}, {"event", "down"}, {"key", "Shift"}},
                          Json{{"action", "keyboard"}, {"event", "up"}, {"key", "Shift"}}}}});
    const auto after = driver.call("evaluate", Json{{"expression", "report"}});
    check(sequence.at("ok").as_bool() && sequence.at("results").as_array().size() == 3 &&
              after.at("mutations").as_int() == baseline.at("mutations").as_int() + 3 &&
              after.at("snapshots").as_int() == baseline.at("snapshots").as_int() + 1,
          "Known sequence gets exactly one final observation");
    // A step can read the page or wait for it: what a snapshot read is in its own result, or
    // the sequence's observation when it is the last step.
    const auto report = [&] { return driver.call("evaluate", Json{{"expression", "report"}}); };
    const auto reads = report().at("snapshots").as_int();
    const Json tab{{"action", "press"}, {"key", "Tab"}};
    auto looked = simple.call(
        "act",
        Json{{"response", "changes"},
             {"actions", Json::array{Json{{"action", "wait"}, {"url", "https://fixture.test/"}},
                                     tab, Json{{"action", "snapshot"}}, tab}}});
    check(looked.at("ok").as_bool() && looked.at("delivered").as_bool() &&
              looked.at("results").at(2).at("observation").at("outline").as_string().find("Run") !=
                  std::string::npos &&
              !looked.at("results").at(1).contains("observation") &&
              looked.at("observation").at("format") == Json("changes") &&
              report().at("snapshots").as_int() == reads + 2,
          "A snapshot step reads the page where it stands");
    looked = simple.call(
        "act", Json{{"response", "none"},
                    {"actions", Json::array{tab, Json{{"action", "snapshot"}, {"query", "run"}}}}});
    check(looked.at("ok").as_bool() &&
              looked.at("observation").at("outline").as_string().find("Run") != std::string::npos &&
              !looked.at("results").at(1).contains("observation") &&
              report().at("snapshots").as_int() == reads + 3,
          "A last snapshot step is the sequence's one observation");
    const auto sent = report().at("mutations");
    for (const auto& step :
         {Json{{"action", "snapshot"}, {"mode", "screenshot"}},
          Json{{"action", "snapshot"}, {"x", 1}}, Json{{"action", "wait"}},
          Json{{"action", "snapshot"}, {"maxControls", -1}},
          Json{{"action", "wait"}, {"text", "x"}, {"timeoutMs", 5}},
          Json(Json::array{"click", "e1"}), Json{{"tool", "click"}},
          Json{{"action", "mouse"}, {"event", "wheel"}, {"deltaY", 5}, {"x", 1}}})
      check(!simple.call("act", Json{{"actions", Json::array{tab, step}}}).at("ok").as_bool() &&
                report().at("mutations") == sent,
            "A step that cannot run stops the sequence before its first action");
    const auto shape = simple.call("act", Json{{"actions", Json::array{Json{{"tool", "click"}}}}});
    check(shape.at("error").at("message").as_string().find(R"({"action":"fill")") !=
                  std::string::npos &&
              simple.call("act", Json{{"action", "fill"}, {"ref", "e1"}, {"text", "a"}})
                      .at("error")
                      .at("message")
                      .as_string()
                      .find("value") != std::string::npos,
          "A step or action of the wrong shape says what shape it has");
    const auto unmet = simple.call(
        "act", Json{{"timeoutMs", 400},
                    {"response", "none"},
                    {"actions",
                     Json::array{Json{{"action", "wait"}, {"url", "https://other.test/"}}, tab}}});
    check(!unmet.at("ok").as_bool() && unmet.at("error").at("index") == Json(0) &&
              unmet.at("results").at(1).at("status") == Json("skipped") &&
              report().at("mutations") == sent,
          "A wait that is not met stops the sequence");
    // A wheel turns at the point it is given, or where the pointer is.
    simple.call("act", Json{{"action", "mouse"},
                            {"event", "wheel"},
                            {"deltaY", 50},
                            {"x", 30},
                            {"y", 40},
                            {"response", "none"}});
    check(report().at("last").at("x").as_double() == 30 &&
              report().at("last").at("y").as_double() == 40,
          "A wheel's point reaches the engine");
    simple.call(
        "act", Json{{"action", "mouse"}, {"event", "wheel"}, {"deltaY", 50}, {"response", "none"}});
    check(!report().at("last").contains("x"), "A wheel without a point stays where the pointer is");
    // Typing gets time for its text, one command's worth; anything else keeps the usual time.
    const std::string essay(20000, 'a');
    simple.call(
        "act",
        Json{{"action", "keyboard"}, {"event", "type"}, {"value", essay}, {"response", "none"}});
    check(report().at("last").at("timeoutMs").as_int() > 150000, "A long text gets time to type");
    simple.call("act", Json{{"action", "keyboard"},
                            {"event", "insertText"},
                            {"value", essay},
                            {"response", "none"}});
    check(report().at("last").at("timeoutMs").as_int() <= 5000,
          "A text sent in one go keeps the usual time");
    simple.call("act", Json{{"action", "keyboard"},
                            {"event", "type"},
                            {"value", essay},
                            {"timeoutMs", 3000},
                            {"response", "none"}});
    check(report().at("last").at("timeoutMs").as_int() <= 3000,
          "A caller's own timeout holds for typing too");
    observed = simple.call("observe");
    const auto preflight = driver.call("evaluate", Json{{"expression", "report"}}).at("mutations");
    const auto invalid = simple.call(
        "act", Json{{"actions", Json::array{Json{{"action", "press"}, {"key", "Enter"}},
                                            Json{{"action", "evaluate"}, {"value", "evil"}}}}});
    check(!invalid.at("ok").as_bool() &&
              driver.call("evaluate", Json{{"expression", "report"}}).at("mutations") == preflight,
          "Sequence prevalidation prevents partial mutation on invalid UI action");
    for (const auto& malformed :
         Json::array{Json{{"action", "mouse"}, {"event", "explode"}},
                     Json{{"action", "keyboard"}, {"event", "eval"}},
                     Json{{"action", "mouse"}, {"event", "click"}, {"x", "wrong"}, {"y", 20}},
                     Json{{"action", "mouse"},
                          {"event", "click"},
                          {"x", 10},
                          {"y", 20},
                          {"options", Json{{"force", "wrong"}}}},
                     Json{{"action", "mouse"},
                          {"event", "click"},
                          {"x", 10},
                          {"y", 20},
                          {"options", Json{{"modifiers", Json::array{Json("eval")}}}}}}) {
      const auto rejected = simple.call(
          "act",
          Json{{"actions", Json::array{Json{{"action", "press"}, {"key", "Enter"}}, malformed}}});
      check(
          !rejected.at("ok").as_bool() &&
              driver.call("evaluate", Json{{"expression", "report"}}).at("mutations") == preflight,
          "Whole sequence validates mouse, keyboard and pointer options before any mutation");
    }
    const auto stopped = simple.call(
        "act", Json{{"actions", Json::array{Json{{"action", "press"}, {"key", "FAIL"}},
                                            Json{{"action", "press"}, {"key", "Enter"}}}}});
    check(
        !stopped.at("ok").as_bool() && stopped.at("results").at(1).at("status") == Json("skipped"),
        "Sequence stops without retry");
    const auto framed = simple.call("observe", Json{{"frame", "frame_1"}});
    const auto frame_action = simple.call("act", Json{{"action", "click"}, {"ref", first(framed)}});
    check(frame_action.at("ok").as_bool() &&
              driver.call("evaluate", Json{{"expression", "report"}}).at("last").at("frame") ==
                  Json("frame_1"),
          "Observed frame context is retained by aliases");
    check(simple.call("observe", Json{{"mode", "screenshot"}}).at("mimeType") == Json("image/png"),
          "Screenshot passthrough");
    check(!simple.call("evaluate", Json{{"expression", "evil"}}).at("ok").as_bool(),
          "Raw evaluation is not a simple tool");
    auto compact = simple.call("observe", Json{{"format", "compact"}});
    check(
        compact.at("ok").as_bool() && !compact.contains("snapshot") && compact.contains("controls"),
        "Compact output still duplicates the full snapshot");
    const auto compact_ref = compact.at("controls").at(0).at("ref").as_string();
    const auto snapshots_before =
        driver.call("evaluate", Json{{"expression", "report"}}).at("snapshots");
    auto ack = simple.call(
        "act",
        Json{{"action", "fill"}, {"ref", compact_ref}, {"value", "x"}, {"response", "none"}});
    check(ack.at("ok").as_bool() && !ack.contains("observation") &&
              driver.call("evaluate", Json{{"expression", "report"}}).at("snapshots") ==
                  snapshots_before,
          "Acknowledgement-only action performs an unwanted snapshot");
    check(simple.target_ref(compact_ref).at("kind") == Json("ref"),
          "Acknowledgement-only action unexpectedly invalidates aliases");
    auto delta = simple.call("observe", Json{{"format", "compact"}, {"delta", true}});
    check(!delta.at("reset").as_bool() && delta.contains("refIndex") &&
              !delta.contains("controls") && delta.at("changes").at("changed").as_array().empty(),
          "Unchanged compact delta is not a bounded current-ref update");
    check(
        delta.at("refIndex").contains(compact_ref) &&
            simple
                .call("act", Json{{"action", "click"}, {"ref", compact_ref}, {"response", "none"}})
                .at("ok")
                .as_bool(),
        "An element that stayed in the page lost its ref across a delta");
    auto double_click = simple.call("act", Json{{"action", "mouse"},
                                                {"event", "doubleclick"},
                                                {"x", 10},
                                                {"y", 20},
                                                {"response", "none"}});
    check(double_click.at("ok").as_bool() &&
              driver.call("evaluate", Json{{"expression", "report"}}).at("last").at("clickCount") ==
                  Json(2),
          "Coordinate double-click is not one native input with clickCount2");
    const auto mutations_before_drag =
        driver.call("evaluate", Json{{"expression", "report"}}).at("mutations").as_int();
    auto drag = simple.call("act", Json{{"action", "drag"},
                                        {"from", Json{{"x", 10}, {"y", 20}}},
                                        {"to", Json{{"x", 100}, {"y", 120}}},
                                        {"response", "none"}});
    check(drag.at("ok").as_bool() && drag.at("result").at("steps") == Json(20) &&
              driver.call("evaluate", Json{{"expression", "report"}}).at("mutations").as_int() ==
                  mutations_before_drag + 4,
          "Coordinate drag lacks its bounded interpolated native gesture");
    const auto scoped = simple.call("observe", Json{{"scope", "#form"}, {"format", "compact"}});
    check(scoped.at("ok").as_bool(), "Scoped snapshot rejected");
    {
      // A re-render replaces the elements refs were bound to. The control in the same place gets
      // the action once, and the other refs the agent holds keep working.
      const auto report = [&] { return driver.call("evaluate", Json{{"expression", "report"}}); };
      const auto held = simple.call("observe", Json{{"format", "compact"}});
      const auto run = held.at("controls").at(1).at("ref").as_string();
      const auto field = held.at("controls").at(0).at("ref").as_string();
      check(held.at("controls").at(1).at("name") == Json("Run"), "Fixture controls changed");
      driver.call("evaluate", Json{{"expression", "rerender"}});
      auto before = report();
      auto moved =
          simple.call("act", Json{{"action", "click"}, {"ref", run}, {"response", "none"}});
      auto after = report();
      check(moved.at("ok").as_bool() && moved.at("delivered").as_bool() &&
                moved.at("relocated") == Json(true) &&
                after.at("mutations").as_int() == before.at("mutations").as_int() + 1 &&
                after.at("snapshots").as_int() == before.at("snapshots").as_int() + 1 &&
                after.at("last").dump().find("native_g1_doc_1") != std::string::npos,
            "A click did not follow its control through a re-render, or was sent twice");
      check(simple.target_ref(field).at("value") == Json("native_g1_doc_0") &&
                simple.target_ref(run).at("value") == Json("native_g1_doc_1"),
            "Refs the agent holds did not follow their controls through a re-read");
      // A second re-render: the refs first seen two re-reads ago still follow.
      driver.call("evaluate", Json{{"expression", "rerender"}});
      moved = simple.call("act", Json{{"action", "click"}, {"ref", run}, {"response", "none"}});
      check(
          moved.at("ok").as_bool() && simple.target_ref(run).at("value") == Json("native_g2_doc_1"),
          "A ref moved once did not follow its control a second time");
      // With one more lookalike the place is not known to be the same one: fail as before.
      driver.call("evaluate", Json{{"expression", "rerender"}});
      driver.call("evaluate", Json{{"expression", "extra"}});
      before = report();
      moved = simple.call("act", Json{{"action", "click"}, {"ref", run}, {"response", "none"}});
      check(!moved.at("ok").as_bool() && !moved.contains("relocated") &&
                moved.at("error").at("message").as_string().find("no longer in the page") !=
                    std::string::npos &&
                report().at("mutations") == before.at("mutations"),
            "A click was sent to a lookalike after the page changed");
      driver.call("evaluate", Json{{"expression", "plain"}});
    }
    {
      // A frame that is loading fails the engine's snapshot for a moment; the read is repeated.
      const auto count = [&] {
        return driver.call("evaluate", Json{{"expression", "report"}}).at("snapshots").as_int();
      };
      auto before = count();
      driver.call("evaluate", Json{{"expression", "unsettled"}});
      check(simple.call("observe", Json{{"format", "outline"}}).at("ok").as_bool() &&
                count() == before + 3,
            "An observation did not outlast a frame that was still loading");
      before = count();
      driver.call("evaluate", Json{{"expression", "broken"}});
      check(!simple.call("observe", Json{{"format", "outline"}}).at("ok").as_bool() &&
                count() == before + 1,
            "A snapshot failure of another kind was read again");
    }
    {
      // After an action the agent reads only what changed, and the refs it holds stay good.
      const auto whole = simple.call("observe", Json{{"format", "outline"}});
      const auto& text = whole.at("outline").as_string();
      const auto run_at = text.find("- button \"Run\" [ref=");
      check(run_at != std::string::npos, "Fixture outline lacks its button");
      const auto run_ref = text.substr(run_at + 20, text.find(']', run_at) - run_at - 20);
      auto pressed =
          simple.call("act", Json{{"action", "press"}, {"key", "Tab"}, {"response", "changes"}});
      check(pressed.at("ok").as_bool() &&
                pressed.at("observation").at("format") == Json("changes") &&
                pressed.at("observation").at("outline") == Json("") &&
                pressed.at("observation").at("added") == Json(0) &&
                !pressed.at("observation").contains("reset"),
            "An action that changed nothing did not say so in an empty list of changes");
      check(simple.target_ref(run_ref).at("kind") == Json("ref"),
            "A ref did not outlive the observation after an action");
      // Input that an observation follows lets the page take it in first: once before, to note
      // a navigation that begins, and once after. Input that is only acknowledged does neither.
      const auto settles = [&] {
        return driver.call("evaluate", Json{{"expression", "report"}}).at("settles").as_int();
      };
      auto counted = settles();
      simple.call("act", Json{{"action", "press"}, {"key", "Tab"}, {"response", "none"}});
      check(settles() == counted, "Acknowledged input waited for the page");
      driver.call("evaluate", Json{{"expression", "extra"}});
      counted = settles();
      pressed =
          simple.call("act", Json{{"action", "press"}, {"key", "Tab"}, {"response", "changes"}});
      check(settles() == counted + 2, "Observed input did not let the page take it in");
      const auto& difference = pressed.at("observation").at("outline").as_string();
      check(pressed.at("observation").at("format") == Json("changes") &&
                pressed.at("observation").at("added") == Json(1) &&
                pressed.at("observation").at("removed") == Json(0) &&
                difference.rfind("+ - button \"Run\" [ref=", 0) == 0 &&
                difference.find(run_ref + "]") == std::string::npos &&
                difference.find('\n') == std::string::npos,
            "A new control was not reported as the one change, with a ref of its own");
      driver.call("evaluate", Json{{"expression", "plain"}});
      const auto gone = simple.call("observe", Json{{"format", "outline"}, {"delta", true}});
      check(gone.at("format") == Json("changes") && gone.at("removed") == Json(1) &&
                gone.at("outline").as_string().rfind("- - button \"Run\" [ref=", 0) == 0,
            "observe with delta did not report the control that left");
      // Another form of the outline has nothing to be compared with: the whole of it, and reset.
      const auto lean = simple.call(
          "observe", Json{{"format", "outline"}, {"interactive", true}, {"delta", true}});
      check(lean.at("format") == Json("outline") && lean.at("reset") == Json(true) &&
                lean.at("outline").as_string().find("[ref=" + run_ref + "]") != std::string::npos,
            "A changed form was compared with the outline before it, or lost a ref");
      // And the outlines after actions keep the form the agent asked for.
      pressed =
          simple.call("act", Json{{"action", "press"}, {"key", "Tab"}, {"response", "changes"}});
      check(pressed.at("observation").at("format") == Json("changes") &&
                pressed.at("observation").at("outline") == Json(""),
            "An action's outline did not keep the interactive form asked for");
      // Looking something up in between does not cost the page's own reading: what an action
      // changed is still told against the outline last read in that form.
      simple.call("observe", Json{{"format", "outline"}});
      const auto again = [&] {
        return simple.call("observe", Json{{"format", "outline"}, {"delta", true}});
      };
      simple.call("observe", Json{{"format", "outline"}, {"query", "run"}});
      check(again().at("format") == Json("changes") && again().at("outline") == Json("") &&
                again().at("unchanged").as_int() > 0,
            "A search between two readings made the second one whole");
      // What a script read, its agent did not: each is told what changed since its own last look.
      simple.switch_reader();
      check(!simple.looked(), "A script counts as having looked at what its agent read");
      simple.call("act", Json{{"action", "press"}, {"key", "Tab"}, {"response", "none"}});
      simple.call("observe", Json{{"format", "outline"}, {"query", "run"}});
      check(!simple.looked(), "An action or a search counts as a look at the page");
      check(again().at("reset") == Json(true) && simple.looked(),
            "A script was told its agent's changes");
      driver.call("evaluate", Json{{"expression", "extra"}});
      check(again().at("added") == Json(1), "A script's second reading was not its changes");
      simple.switch_reader();
      const auto unseen = again();
      check(unseen.at("format") == Json("changes") && unseen.at("added") == Json(1),
            "An agent was not told of a change only its script had read");
      driver.call("evaluate", Json{{"expression", "plain"}});
      // A step can ask for a value or the tabs, and says when it could not.
      const auto asked = simple.call(
          "act", Json{{"response", "none"},
                      {"actions", Json::array{Json{{"action", "tabs"}},
                                              Json{{"action", "get"}, {"kind", "url"}},
                                              Json{{"action", "get"}, {"kind", "nonsense"}}}}});
      check(!asked.at("ok").as_bool() && asked.at("error").at("index") == Json(2) &&
                asked.at("results").at(0).at("result").contains("activePageId") &&
                asked.at("results").at(1).at("result") == Json("https://fixture.test/"),
            "A sequence's reading steps did not answer");
      // A host that keeps the pages tool to itself answers the tabs steps. It sees each one
      // before anything is sent, and what it refuses then stops the whole sequence.
      {
        std::vector<std::pair<std::string, bool>> asked_of_host;
        simple.set_tabs([&](const Json& request, bool check_only) {
          const auto action =
              request.contains("action") ? request.at("action").as_string() : std::string("list");
          asked_of_host.emplace_back(action, check_only);
          if (action == "adopt") throw std::runtime_error("the host keeps its tabs");
          return check_only ? Json{} : Json{{"from", "host"}};
        });
        const auto own = simple.call(
            "act", Json{{"response", "none"},
                        {"actions",
                         Json::array{Json{{"action", "tabs"}, {"do", "switch"}, {"pageId", 1}}}}});
        check(own.at("ok").as_bool() &&
                  own.at("results").at(0).at("result") == Json(Json{{"from", "host"}}) &&
                  asked_of_host == std::vector<std::pair<std::string, bool>>{{"switch", true},
                                                                             {"switch", false}},
              "A host's tabs were not asked for a tabs step");
        asked_of_host.clear();
        const auto kept = simple.call(
            "act", Json{{"response", "none"},
                        {"actions",
                         Json::array{Json{{"action", "tabs"}},
                                     Json{{"action", "tabs"}, {"do", "adopt"}, {"pageId", 9}}}}});
        check(!kept.at("ok").as_bool() && kept.at("error").at("index") == Json(1) &&
                  kept.at("error").at("code") == Json("invalidAction") &&
                  asked_of_host ==
                      std::vector<std::pair<std::string, bool>>{{"list", true}, {"adopt", true}},
              "A tabs step the host refuses was sent, or a step before it was");
        simple.set_tabs({});
      }
      check(!simple
                 .call("act", Json{{"actions",
                                    Json::array{Json{
                                        {"action", "get"}, {"kind", "value"}, {"ref", "e99999"}}}}})
                 .at("ok")
                 .as_bool(),
            "A reading step took an unknown ref");
      simple.call("observe", Json{{"format", "outline"}});
    }
    {
      const auto outline = simple.call("observe", Json{{"format", "outline"}});
      check(outline.at("ok").as_bool() && !outline.contains("snapshot") &&
                !outline.contains("controls") && outline.at("format") == Json("outline") &&
                outline.at("controlCount").as_int() > 0 && !outline.at("truncated").as_bool(),
            "Outline observation carries the snapshot or lacks its text");
      const auto& lines = outline.at("outline").as_string();
      const auto at = lines.find("[ref=e");
      check(at != std::string::npos, "Outline lists no control ref");
      const auto outlined_ref = lines.substr(at + 5, lines.find(']', at) - at - 5);
      check(simple.target_ref(outlined_ref).at("kind") == Json("ref"),
            "A ref printed in the outline is not a current alias");
      const auto lean = simple.call("observe", Json{{"format", "outline"}, {"interactive", true}});
      check(lean.at("ok").as_bool() &&
                lean.at("outline").as_string().find("- text ") == std::string::npos,
            "Interactive outline kept page text");
      const auto none =
          simple.call("observe", Json{{"format", "outline"}, {"query", "no such control"}});
      check(none.at("ok").as_bool() && none.at("outline") == Json("") &&
                none.at("controlCount") == Json(0),
            "Outline query without a match listed controls");
      const auto one = simple.call("observe", Json{{"format", "outline"}, {"maxControls", 1}});
      check(one.at("controlCount") == Json(1) && one.at("truncated").as_bool(),
            "Outline ignored the caller's control limit");
      const auto waited =
          simple.call("wait", Json{{"changed", false}, {"timeoutMs", 50}, {"response", "outline"}});
      check(!waited.contains("observation") ||
                waited.at("observation").at("format") == Json("outline"),
            "Outline response returned another format");
      check(!simple.call("observe", Json{{"format", "compact"}, {"interactive", true}})
                 .at("ok")
                 .as_bool(),
            "interactive was accepted outside the outline format");
      check(
          simple
              .call("observe", Json{{"format", "compact"}, {"interactive", false}, {"urls", false}})
              .at("ok")
              .as_bool(),
          "interactive:false and urls:false ask for nothing and suit any format");
    }
    const auto searched =
        simple.call("observe", Json{{"format", "compact"}, {"query", "RUN"}, {"maxTextBytes", 24}});
    std::size_t text_bytes = 0;
    auto count_text = [&](auto&& self, const Json& node) -> void {
      if (node.is_string())
        text_bytes += node.as_string().size();
      else if (node.is_array())
        for (const auto& child : node.as_array()) self(self, child);
      else if (node.is_object())
        for (const auto& [key, child] : node.as_object())
          if (key != "actions") self(self, child);
    };
    count_text(count_text, searched.at("controls"));
    check(searched.at("ok").as_bool() && !searched.at("controls").as_array().empty() &&
              text_bytes <= 24,
          "Search did not enforce its output text budget");
    auto short_failure = simple.call(
        "act", Json{{"actions", Json::array{Json{{"action", "press"}, {"key", "FAIL"}}}},
                    {"response", "compact"}});
    check(short_failure.at("error").contains("cause") &&
              !short_failure.at("results").at(0).at("error").contains("cause"),
          "Batch duplicates the original error cause");
    driver.call("evaluate", Json{{"expression", "many"}});
    const auto whole = simple.call("observe");
    check(!whole.contains("truncated") && whole.at("controls").as_array().size() >= 4199,
          "Large snapshot refs or controls were limited");
    const auto compact_whole = simple.call("observe", Json{{"format", "compact"}});
    check(!compact_whole.at("truncated").as_bool() &&
              compact_whole.at("controls").as_array().size() >= 4199,
          "Default compact observation was limited");
    const auto compact_capped =
        simple.call("observe", Json{{"format", "compact"}, {"maxControls", 5}});
    check(compact_capped.at("truncated").as_bool() &&
              compact_capped.at("controls").as_array().size() == 5,
          "Caller maxControls was ignored");
    // The observation an action returns takes observe's limits.
    const auto act_capped = simple.call(
        "act",
        Json{{"action", "press"}, {"key", "Enter"}, {"response", "compact"}, {"maxControls", 5}});
    check(act_capped.at("observation").at("truncated").as_bool() &&
              act_capped.at("observation").at("controls").as_array().size() == 5,
          "Action ignored its maxControls");
    check(!simple
               .call("act", Json{{"action", "press"},
                                 {"key", "Enter"},
                                 {"response", "compact"},
                                 {"maxControls", -1}})
               .at("ok")
               .as_bool(),
          "Negative action limit accepted");
    for (const auto* response : {"full", "none"})
      check(!simple
                 .call("act", Json{{"action", "press"},
                                   {"key", "Enter"},
                                   {"response", response},
                                   {"maxControls", 5}})
                 .at("ok")
                 .as_bool(),
            "An action limit was silently ignored by a full or acknowledgement-only response");
    driver.call("evaluate", Json{{"expression", "deep"}});
    // Alias rewriting, ref stripping, text search and the compact projection walk the tree without
    // recursion.
    const auto tall = simple.call("observe", Json{{"timeoutMs", 30000}});
    check(tall.at("ok").as_bool() && tall.at("controls").as_array().size() == 1 &&
              tall.at("controls").at(0).at("name") == Json("Deepest"),
          "Deep snapshot control lost");
    check(simple.call("wait", Json{{"text", "Deepest"}, {"timeoutMs", 30000}}).at("ok").as_bool(),
          "Deep text search failed");
    check(!simple.call("wait", Json{{"changed", true}, {"timeoutMs", 200}}).at("ok").as_bool(),
          "Deep unchanged snapshot reported a change");
    const auto tall_compact =
        simple.call("observe", Json{{"format", "compact"}, {"timeoutMs", 30000}});
    const auto& tall_controls = tall_compact.at("controls").as_array();
    check(tall_controls.size() == 1 && tall_compact.at("ancestors").as_array().size() == 200000 &&
              tall_compact.at("ancestors")
                      .at(static_cast<std::size_t>(tall_controls.at(0).at("parent").as_int()))
                      .at("name") == Json("Level"),
          "Deep compact control lost its context");
    const auto tall_query = simple.call("observe", Json{{"format", "compact"},
                                                        {"query", "deepest"},
                                                        {"maxTextBytes", 64},
                                                        {"timeoutMs", 30000}});
    check(tall_query.at("truncated").as_bool() && tall_query.at("controls").as_array().size() == 1,
          "Deep query ignored its text budget");
    files_root(driver);
    std::cout << "PASS simple aliases, validation, UI evidence, sequence, frame context and "
                 "bounded deadline\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
