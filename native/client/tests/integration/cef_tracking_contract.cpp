// SPDX-License-Identifier: MIT
// What a host can rely on from the engine's console and network tracking,
// against the real engine. The engine turns DevTools' Log, Runtime and
// Network domains on for every frame of every page; this case pins what that
// gives a host, so the tracking can be made cheaper (turned on later, or only
// where something uses it) without anyone noticing a difference.
//
// It never asks the engine how it tracks. Every check is either what a page
// sees, what the host is told, or what the test's own server received.
//
// The same contract runs in an engine that keeps request events (the default
// for an embedder) and in one that does not (`network_events = false`, what
// the session service uses). A third engine also hides background pages and
// checks the record of a page nothing drove for longer than the grace.
//
// The site's /main page has a frame of its own site and a frame of another
// site (a separate renderer process); /many has only frames of the other site
// and /plain has none. Frames are also added after load.
//
// - Console: what a page and the browser wrote before the host first asked is
//   all there, per frame, in order; a message is there by the next command;
//   uncaught errors, a worker, a popup, a frame added late and a second page
//   each land in the right record; clearing clears; the record outlives a
//   navigation.
// - Navigation: the answer carries the document's real status and URL; a
//   refused or dropped connection and a download fail with their reason, and
//   the page works afterwards.
// - Network idle: a wait returns only after a slow request has been answered,
//   from the page, its own-site frame and its other-site frame.
// - Request events: with them on, a request from any frame can be waited for
//   and read back, including ones made before the host asked; with them off
//   the wait says so.
// - Settings: extra headers, offline and HTTP credentials reach every frame,
//   a worker and a frame added afterwards (the server's receipts say so).
// - Routes: a routed request from any frame pauses and can be aborted,
//   answered or let through; an unrouted one never pauses.
// - A HAR started on a page whose frames already exist records all of them.
// - Twelve other-site frames: none is missed.
// - A page left alone until it hides keeps its record and takes all of the
//   above when the host comes back.
//
// This is the case cpp.tracking-contract of tests/cef.
//
// usage: suitecut-native-cef_tracking_contract ENGINE OUT_DIR
// Writes OUT_DIR/results.json. CONTRACT_KEEP_GOING=1 records every failed
// check instead of stopping at the first (for writing the case, not for CI);
// unset, empty or 0 leaves it off.
#include "hidden_pages_support.hpp"
#include "tracking_contract_support.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
using namespace tracking_contract;

namespace {
Report report;
void check(bool condition, const std::string& what, const Json& detail = nullptr) {
  report.check(condition, what, detail);
}
// For a detail that costs the engine a command: it is asked for only when the
// check has failed, so never between the step under test and its condition.
void check(bool condition, const std::string& what, const std::function<Json()>& detail) {
  report.check(condition, what, condition ? Json(nullptr) : detail());
}
double ms_since(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
std::string failure(const std::function<void()>& run) {
  try {
    run();
  } catch (const std::exception& error) {
    return error.what();
  }
  return {};
}
bool contains(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

// ---- the console record ----------------------------------------------------
Json::array console(const suitecut::Page& page) { return page.console_messages().as_array(); }
Json texts(const suitecut::Page& page) {
  Json::array out;
  for (const auto& message : console(page))
    out.emplace_back(message.at("type").as_string() + " " + message.at("text").as_string() + " @" +
                     message.at("location").at("url").as_string());
  return Json(out);
}
// The message a page wrote with this exact text, or null.
Json written(const suitecut::Page& page, const std::string& text) {
  for (const auto& message : console(page))
    if (message.at("text").as_string() == text) return message;
  return nullptr;
}
// The browser's own "Failed to load resource" entry for a URL ending `path`.
Json failed_load(const suitecut::Page& page, const std::string& path) {
  for (const auto& message : console(page))
    if (message.at("type").as_string() == "error" &&
        contains(message.at("text").as_string(), "Failed to load resource") &&
        message.at("location").at("url").as_string().ends_with(path))
      return message;
  return nullptr;
}
// The frame a document named `who` runs in, from its own load message.
std::string frame_of(const suitecut::Page& page, const std::string& who) {
  const auto message = written(page, who + ":load-log");
  if (message.is_null() || message.at("arguments").as_array().empty()) return {};
  return message.at("arguments").as_array().at(0).at("frame").as_string();
}
double sequence(const Json& message) { return message.at("sequence").as_double(); }
// A response header by name, whatever case the engine reports it in; empty when absent.
std::string header_of(const Json& headers, const std::string& name) {
  const auto lower = [](std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
  };
  for (const auto& [key, value] : headers.as_object())
    if (lower(key) == lower(name)) return value.as_string();
  return {};
}

// ---- routes ----------------------------------------------------------------
// The next paused request of `page` whose URL contains `part`, taken off the
// transport; null when none arrives within `limit`.
Json paused(suitecut::Browser& browser, const suitecut::Page& page, const std::string& part,
            std::chrono::milliseconds limit = 5000ms) {
  const auto end = Clock::now() + limit;
  while (Clock::now() < end) {
    const auto packet = browser.transport()->poll(50ms);
    if (!packet) continue;
    const auto header = Json::parse(packet->header);
    if (!header.contains("type") || header.at("type") != Json("network") ||
        !header.contains("pageId") || header.at("pageId").as_int() != page.id())
      continue;
    const auto event = Json::parse(std::string(packet->payload.begin(), packet->payload.end()));
    if (event.at("event") == Json("route") &&
        contains(event.at("request").at("url").as_string(), part))
      return event;
  }
  return nullptr;
}
void answer(const suitecut::Page& page, const Json& event, const std::string& action,
            Json fields = Json::object{}) {
  const auto& route = event.at("route");
  fields["action"] = action;
  fields["routeId"] = route.at("id");
  fields["callbackScope"] = route.at("callbackScope");
  fields["callbackToken"] = route.at("callbackToken");
  page.command("network", std::move(fields));
}
void drain(suitecut::Browser& browser) {
  while (browser.transport()->poll(20ms)) {
  }
}

// ---- pages -----------------------------------------------------------------
std::set<int> page_ids(const suitecut::Browser& browser) {
  std::set<int> out;
  const auto pages = browser.pages();
  for (const auto& page : pages.as_array())
    out.insert(static_cast<int>(page.at("pageId").as_int()));
  return out;
}
int closed_port() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t size = sizeof address;
  const bool reserved = fd >= 0 &&
                        !::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) &&
                        !::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size);
  if (fd >= 0) ::close(fd);
  if (!reserved) throw std::runtime_error("Cannot reserve a closed port");
  return ntohs(address.sin_port);
}
suitecut::Browser launch(const std::string& engine, bool events, bool hide) {
  suitecut::LaunchOptions options;
  options.executable = engine;
  options.width = 800;
  options.height = 600;
  options.network_events = events;
  options.hide_background_pages = hide;
  return suitecut::Browser::launch(options);
}
suitecut::Page open(const suitecut::Browser& browser, const std::string& url,
                    const std::string& wait = "load") {
  auto page = browser.new_page();
  page.set_timeout(15s);
  page.navigate(url, wait);
  return page;
}
// Adds a frame of the other site to `page` after load and returns its id.
std::string add_frame(const suitecut::Page& page, const std::string& url, const std::string& who) {
  page.evaluate("new Promise(done=>{const f=document.createElement('iframe');f.src='" + url +
                "';f.onload=()=>done(1);document.body.append(f)})");
  std::string id;
  until(5000ms, [&] { return !(id = frame_of(page, who)).empty(); });
  return id;
}

// Everything a host can rely on once a page with frames is open. `who` names
// the page's documents: `who`, `who`-same and `who`-cross.
struct Frames {
  std::string main, same, cross;
};
Frames frames_of(const suitecut::Page& page, const std::string& who) {
  Frames out;
  until(5000ms, [&] {
    out = {frame_of(page, who), frame_of(page, who + "-same"), frame_of(page, who + "-cross")};
    return !out.main.empty() && !out.same.empty() && !out.cross.empty();
  });
  check(!out.main.empty() && !out.same.empty() && !out.cross.empty() && out.main != out.same &&
            out.main != out.cross && out.same != out.cross,
        "each of the page's three documents has its own frame identity: " + who,
        [&] { return texts(page); });
  return out;
}

// ---- console ---------------------------------------------------------------
void console_contract(suitecut::Browser& browser, const Site& site) {
  auto page = open(browser, site.a() + "/main?who=c");
  // Nothing asks the engine anything while the page settles: whatever is in
  // the record afterwards was kept without a host having shown interest.
  std::this_thread::sleep_for(2500ms);
  const auto record = texts(page);
  for (const auto* who : {"c", "c-same", "c-cross"}) {
    const auto log = written(page, std::string(who) + ":load-log");
    const auto warn = written(page, std::string(who) + ":load-warn");
    check(!log.is_null() && log.at("type") == Json("log"),
          std::string("console.log written at load is recorded: ") + who, record);
    check(!warn.is_null() && warn.at("type") == Json("warning"),
          std::string("console.warn written at load is recorded: ") + who, record);
    check(!log.is_null() && !warn.is_null() && sequence(log) < sequence(warn),
          std::string("and in the order it was written: ") + who, record);
    check(!failed_load(page, std::string("/missing/") + who + "-load.png").is_null(),
          std::string("the browser's own failed-resource entry is recorded: ") + who, record);
  }
  // The six messages the documents wrote, once each. Whatever else is there is the browser's
  // entry for one of the three missing images; how many it writes for one is its own business.
  int page_written = 0, unexpected = 0;
  for (const auto& message : console(page)) {
    const auto& text = message.at("text").as_string();
    const auto& url = message.at("location").at("url").as_string();
    if (text.ends_with(":load-log") || text.ends_with(":load-warn"))
      ++page_written;
    else if (!contains(text, "Failed to load resource") || !contains(url, "/missing/c") ||
             !url.ends_with("-load.png"))
      ++unexpected;
  }
  check(page_written == 6 && unexpected == 0, "nothing else is in the record of a page left alone",
        record);
  const auto frames = frames_of(page, "c");
  check(contains(written(page, "c-cross:load-log").at("location").at("url").as_string(),
                 site.b() + "/child"),
        "a message names the document that wrote it", record);

  // A message is in the record by the time the command that caused it returns.
  page.evaluate("console.log('c:now'),1");
  check(!written(page, "c:now").is_null(), "a page's message is there by the next command",
        [&] { return texts(page); });
  page.frame(frames.cross).evaluate("console.log('c-cross:now'),1");
  check(!written(page, "c-cross:now").is_null(), "and so is one from a frame of another site",
        [&] { return texts(page); });
  page.frame(frames.same).evaluate("console.log('c-same:now'),1");
  check(!written(page, "c-same:now").is_null(), "and one from a frame of its own site",
        [&] { return texts(page); });

  // Browser-written entries keep arriving from every frame.
  check(page.evaluate("act('again')") == Json("api:again?who=c") &&
            page.frame(frames.same).evaluate("act('again')") == Json("api:again?who=c-same") &&
            page.frame(frames.cross).evaluate("act('again')") == Json("api:again?who=c-cross"),
        "each frame runs the script addressed to it");
  for (const auto* who : {"c", "c-same", "c-cross"})
    check(until(3000ms,
                [&] {
                  return !failed_load(page, std::string("/missing/") + who + "-again.png")
                              .is_null();
                }),
          std::string("a later failed resource is recorded: ") + who, [&] { return texts(page); });

  // Uncaught errors.
  page.evaluate("setTimeout(()=>{throw new Error('c-uncaught')},0),1");
  page.frame(frames.cross).evaluate("setTimeout(()=>{throw new Error('c-cross-uncaught')},0),1");
  const auto error_of = [&](const std::string& text) -> Json {
    const auto errors = page.page_errors();
    for (const auto& error : errors.as_array())
      if (error.at("message") == Json(text)) return error;
    return nullptr;
  };
  check(until(3000ms, [&] { return !error_of("c-uncaught").is_null(); }),
        "an uncaught error in the page is recorded", [&] { return page.page_errors(); });
  check(until(3000ms, [&] { return !error_of("c-cross-uncaught").is_null(); }),
        "an uncaught error in a frame of another site is recorded",
        [&] { return page.page_errors(); });
  check(error_of("c-uncaught").at("frame").at("id") == Json(frames.main) &&
            error_of("c-cross-uncaught").at("frame").at("id") == Json(frames.cross),
        "each error names its frame", [&] { return page.page_errors(); });

  // A worker.
  check(page.evaluate("new Promise(done=>{const w=new Worker('/worker.js');"
                      "w.onmessage=e=>done(e.data)})") == Json("api:worker"),
        "a worker starts and fetches");
  check(until(3000ms, [&] { return !written(page, "worker:load-log").is_null(); }),
        "a worker's message is recorded", [&] { return texts(page); });

  // A frame added after load.
  const auto late = add_frame(page, site.b() + "/child?who=c-late", "c-late");
  check(!late.empty() && late != frames.cross, "a frame added later has its own identity",
        [&] { return texts(page); });
  check(!written(page, "c-late:load-warn").is_null() &&
            until(3000ms, [&] { return !failed_load(page, "/missing/c-late-load.png").is_null(); }),
        "its load messages and failed resource are recorded", [&] { return texts(page); });
  page.frame(late).evaluate("console.log('c-late:now'),1");
  check(!written(page, "c-late:now").is_null(), "and a message from it is there at once",
        [&] { return texts(page); });

  // A second page and a popup keep their own records.
  auto other = open(browser, site.a() + "/plain?who=d");
  check(!written(other, "d:load-log").is_null() && written(other, "c:load-log").is_null() &&
            written(page, "d:load-log").is_null(),
        "two pages keep separate records", [&] { return texts(other); });
  const auto before = page_ids(browser);
  page.evaluate("window.open('/plain?who=c-pop'),1");
  int popup_id = 0;
  check(until(5000ms,
              [&] {
                for (const int id : page_ids(browser))
                  if (!before.contains(id)) popup_id = id;
                return popup_id != 0;
              }),
        "a popup becomes a page");
  auto popup = browser.page(popup_id);
  popup.set_timeout(15s);
  // What a popup writes while it is still becoming a page is not pinned here:
  // the engine starts a page's record when the page is ready, and a popup's
  // first script can run before that.
  check(until(5000ms,
              [&] {
                // Until the popup has its document, a script for it has nowhere to run.
                try {
                  return popup.evaluate("document.readyState=='complete'&&typeof act") ==
                         Json("function");
                } catch (const std::exception&) {
                  return false;
                }
              }) &&
            popup.evaluate("act('pop')") == Json("api:pop?who=c-pop"),
        "a popup loads and runs script");
  check(!written(popup, "c-pop:pop-log").is_null() &&
            until(3000ms, [&] { return !failed_load(popup, "/missing/c-pop-pop.png").is_null(); }),
        "a popup's messages and failed resources are in its own record",
        [&] { return texts(popup); });
  check(written(page, "c-pop:pop-log").is_null() &&
            failed_load(page, "/missing/c-pop-pop.png").is_null(),
        "and not in its opener's", [&] { return texts(page); });

  // The record outlives a navigation and can be cleared.
  page.navigate(site.a() + "/plain?who=e");
  // The browser writes its entry for the new document's missing image a moment after the
  // load. It is waited for here, so that it cannot land after the clear below.
  const bool settled =
      until(3000ms, [&] { return !failed_load(page, "/missing/e-load.png").is_null(); });
  check(settled && !written(page, "c:load-log").is_null() && !written(page, "e:load-log").is_null(),
        "the record keeps earlier documents' messages across a navigation and takes the new "
        "document's",
        [&] { return texts(page); });
  page.clear_console();
  check(console(page).empty(), "clearing empties the record", [&] { return texts(page); });
  check(!error_of("c-uncaught").is_null() && !error_of("c-cross-uncaught").is_null(),
        "and keeps the uncaught errors, which are a separate record",
        [&] { return page.page_errors(); });
  page.evaluate("console.log('e:after-clear'),1");
  check(console(page).size() == 1 && !written(page, "e:after-clear").is_null(),
        "and recording goes on after it", [&] { return texts(page); });
  check(!written(other, "d:load-log").is_null(), "clearing one page leaves another's record",
        [&] { return texts(other); });
}

// What the engine says it is still waiting on, for a failed check's detail.
Json state(const suitecut::Page& page) {
  const auto all = page.command("diagnostics", Json::object{});
  Json out = Json::object{};
  for (const auto* key : {"activeRequests", "pendingDocumentResponses", "documentResponses",
                          "navigations", "frames", "sessions", "pendingSessionTrees"})
    if (all.contains(key)) out[key] = all.at(key);
  return out;
}

// ---- navigation ------------------------------------------------------------
void navigation_contract(suitecut::Browser& browser, const Site& site) {
  auto page = browser.new_page();
  page.set_timeout(15s);
  const auto ok = page.navigate(site.a() + "/plain?who=n");
  check(ok.at("status").as_int() == 200 && ok.at("url") == Json(site.a() + "/plain?who=n") &&
            header_of(ok.at("headers"), "Content-Type") == "text/html; charset=utf-8",
        "a navigation answers with its document's status, URL and headers", ok);
  const auto gone = page.navigate(site.a() + "/status/404");
  check(gone.at("status").as_int() == 404 && page.title() == "gone",
        "a 404 document answers 404 and still loads", gone);
  const auto broken = page.navigate(site.a() + "/status/500");
  check(broken.at("status").as_int() == 500, "a 500 document answers 500", broken);
  const auto moved = page.navigate(site.a() + "/redirect");
  check(moved.at("status").as_int() == 200 &&
            moved.at("url") == Json(site.a() + "/plain?who=redirected") &&
            page.url() == site.a() + "/plain?who=redirected",
        "a redirect answers with the final document", moved);
  const auto again = page.reload();
  check(again.at("status").as_int() == 200, "a reload answers with its document", again);
  page.navigate(site.a() + "/plain?who=n2");
  const auto back = page.go_back();
  check(page.url() == site.a() + "/plain?who=redirected", "going back lands on the previous URL",
        back);

  const auto refused = failure(
      [&] { page.navigate("http://127.0.0.1:" + std::to_string(closed_port()) + "/x"); });
  check(contains(refused, "ERR_CONNECTION_REFUSED"),
        "a refused connection fails the navigation with its reason", refused);
  const auto dropped = failure([&] { page.navigate(site.a() + "/drop"); });
  check(contains(dropped, "ERR_EMPTY_RESPONSE"),
        "a dropped connection fails the navigation with its reason", dropped);
  const auto idle_start = Clock::now();
  const auto after_failures =
      failure([&] { page.navigate(site.a() + "/plain?who=n3", "networkidle"); });
  check(after_failures.empty(),
        "the page navigates and goes network-idle after failed navigations",
        Json{{"error", after_failures},
             {"ms", ms_since(idle_start)},
             {"engine", after_failures.empty() ? Json(nullptr) : state(page)}});

  const auto download = failure([&] { page.navigate(site.a() + "/download"); });
  check(contains(download, "Download is starting"),
        "a navigation that turns into a download says so", download);
  check(page.evaluate("document.title") == Json("n3") &&
            page.evaluate("fetch('/api/still').then(r=>r.text())") == Json("api:still"),
        "and leaves the page as it was, still working");
  const auto after_download = failure([&] { page.wait_for_load_state("networkidle"); });
  check(after_download.empty(), "and the page still goes network-idle after it", after_download);
}

// ---- network idle ----------------------------------------------------------
void idle_contract(suitecut::Browser& browser, const Site& site) {
  auto page = open(browser, site.a() + "/main?who=i", "networkidle");
  for (const auto* who : {"i", "i-same", "i-cross"})
    check(site.exact(std::string("/api/load?who=") + who) == 1,
          std::string("a network-idle navigation returns after the load request of: ") + who);
  const auto frames = frames_of(page, "i");
  const auto slow = [&](const std::string& name, const std::string& key,
                        const std::function<void(const std::string&)>& run) {
    const auto path = "/slow?ms=1500&from=" + key;
    const auto start = Clock::now();
    run("fetch('" + path + "').then(r=>r.text()),1");
    const auto error = failure([&] { page.wait_for_load_state("networkidle"); });
    const auto took = ms_since(start);
    check(error.empty() && site.exact(path) == 1 && took >= 1200,
          "a network-idle wait returns only after a slow request is answered, made by " + name,
          Json{{"waitedMs", took}, {"answered", site.exact(path)}, {"error", error}});
    check(took < 6000, "and does not wait long after it: " + name, took);
  };
  slow("the page", "page", [&](const std::string& js) { page.evaluate(js); });
  slow("its own-site frame", "same",
       [&](const std::string& js) { page.frame(frames.same).evaluate(js); });
  slow("its other-site frame", "cross",
       [&](const std::string& js) { page.frame(frames.cross).evaluate(js); });
  const auto late = add_frame(page, site.b() + "/child?who=i-late", "i-late");
  slow("a frame added later", "late",
       [&](const std::string& js) { page.frame(late).evaluate(js); });

  // A request still unanswered when its document is replaced belongs to the
  // old document: the new one's network-idle must not wait for it.
  // This page stays open throughout, so the site's renderer process outlives each old document.
  const auto keeper = open(browser, site.a() + "/plain?who=i-keeps-the-process");
  const auto replaced = [&](const std::string& name, const std::string& key,
                            const std::string& next) {
    auto old = open(browser, site.a() + "/plain?who=i-old-" + key);
    old.evaluate("fetch('/slow?ms=9000&from=old-" + key + "').catch(()=>0),1");
    check(until(3000ms, [&] { return site.arrived("/slow?ms=9000&from=old-" + key) == 1; }),
          "a slow request is under way before a navigation " + name);
    const auto start = Clock::now();
    const auto error = failure([&] { old.navigate(next, "networkidle"); });
    const auto took = ms_since(start);
    check(error.empty() && took < 5000,
          "a navigation " + name +
              " goes network-idle without waiting for the old document's "
              "unanswered request",
          [&] { return Json{{"error", error}, {"ms", took}, {"engine", state(old)}}; });
  };
  replaced("to another site", "cross", site.b() + "/plain?who=i-new-cross");
  replaced("within the site", "same", site.a() + "/plain?who=i-new-same");
  {
    auto old = open(browser, site.a() + "/plain?who=i-old-failed");
    old.evaluate("fetch('/slow?ms=9000&from=old-failed').catch(()=>0),1");
    check(until(3000ms, [&] { return site.arrived("/slow?ms=9000&from=old-failed") == 1; }),
          "a slow request is under way before a navigation that fails");
    const auto refused = failure(
        [&] { old.navigate("http://127.0.0.1:" + std::to_string(closed_port()) + "/x"); });
    const auto start = Clock::now();
    const auto error =
        failure([&] { old.navigate(site.a() + "/plain?who=i-after-failed", "networkidle"); });
    const auto took = ms_since(start);
    check(contains(refused, "ERR_CONNECTION_REFUSED") && error.empty() && took < 5000,
          "and after a navigation that failed, the next one goes network-idle the same way", [&] {
            return Json{
                {"refused", refused}, {"error", error}, {"ms", took}, {"engine", state(old)}};
          });
  }
}

// ---- request events --------------------------------------------------------
void events_contract(suitecut::Browser& browser, const Site& site, bool events) {
  auto page = open(browser, site.a() + "/main?who=r");
  const auto frames = frames_of(page, "r");
  const auto wait = [&](const std::string& event, const std::string& url) {
    return page.command("network", Json{{"action", "waitEvent"},
                                        {"event", event},
                                        {"url", url},
                                        {"afterSequence", 0}});
  };
  if (!events) {
    const auto off = failure([&] { wait("request", "**/api/load*"); });
    check(contains(off, "Network events are off"),
          "with request events off a wait for one says so", off);
    return;
  }
  // Requests made while the page loaded, before the host asked for any.
  const std::map<std::string, std::string> owners{
      {"r", frames.main}, {"r-same", frames.same}, {"r-cross", frames.cross}};
  for (const auto& [who, frame] : owners) {
    const auto sent = wait("request", "**/api/load?who=" + who);
    check(sent.at("request").at("method") == Json("GET") &&
              sent.at("request").at("resourceType") == Json("Fetch") &&
              sent.at("request").at("frameId") == Json(frame),
          "a request made before the host asked can be waited for, with its frame: " + who, sent);
    const auto done = wait("requestfinished", "**/api/load?who=" + who);
    check(done.at("response").at("status").as_int() == 200,
          "and its finish carries the response: " + who, done);
    const auto id = sent.at("request").at("id");
    const auto response = page.command("network", Json{{"action", "response"}, {"requestId", id}});
    check(response.at("status").as_int() == 200, "its response reads back by request id: " + who,
          response);
    const auto headers =
        page.command("network", Json{{"action", "responseHeaders"}, {"requestId", id}});
    check(contains(headers.dump(), "no-store"), "and so do its response headers: " + who, headers);
  }
  const auto document = wait("request", "**/child?who=r-cross");
  check(document.at("request").at("isNavigationRequest") == Json(true) &&
            document.at("request").at("resourceType") == Json("Document"),
        "a frame's own document request is among them", document);
  // Requests made now.
  page.frame(frames.cross).evaluate("fetch('/drop?from=r-cross').catch(()=>0),1");
  const auto failed = wait("requestfailed", "**/drop?from=r-cross");
  check(failed.at("errorText") == Json("net::ERR_EMPTY_RESPONSE") &&
            failed.at("request").at("frameId") == Json(frames.cross),
        "a failed request from a frame of another site reports its reason", failed);
  page.evaluate("new Promise(done=>{const w=new Worker('/worker.js');w.onmessage=e=>done(1)})");
  const auto worker = wait("requestfinished", "**/api/worker");
  check(worker.at("response").at("status").as_int() == 200, "a worker's request is reported",
        worker);
  const auto late = add_frame(page, site.b() + "/child?who=r-late", "r-late");
  const auto late_load = wait("requestfinished", "**/api/load?who=r-late");
  check(late_load.at("request").at("frameId") == Json(late),
        "and so is a request from a frame added later", late_load);
}

// ---- settings --------------------------------------------------------------
void settings_contract(suitecut::Browser& browser, const Site& site) {
  auto page = open(browser, site.a() + "/main?who=s");
  const auto frames = frames_of(page, "s");
  const auto header = [](const Json& answer) { return answer.at("contract").as_string(); };
  const std::string ask = "fetch('/api/headers').then(r=>r.json())";
  check(header(page.evaluate(ask)).empty(), "no extra header before one is set");
  page.command("network", Json{{"action", "setExtraHTTPHeaders"},
                               {"headers", Json{{"X-Contract", "one"}}}});
  check(header(page.evaluate(ask)) == "one", "an extra header reaches a request from the page");
  check(header(page.frame(frames.same).evaluate(ask)) == "one", "and from its own-site frame");
  check(header(page.frame(frames.cross).evaluate(ask)) == "one", "and from its other-site frame");
  const auto workers_before = site.count("/api/worker");
  page.evaluate("new Promise(done=>{const w=new Worker('/worker.js');w.onmessage=e=>done(1)})");
  const auto worker = site.seen("/api/worker");
  check(static_cast<int>(worker.size()) == workers_before + 1 && worker.back().contract == "one",
        "and from a worker", worker.empty() ? Json(nullptr) : Json(worker.back().contract));
  const auto late = add_frame(page, site.b() + "/child?who=s-late", "s-late");
  const auto late_document = site.seen("/child?who=s-late");
  check(!late_document.empty() && late_document.back().contract == "one",
        "and the document request of a frame added afterwards");
  check(header(page.frame(late).evaluate(ask)) == "one", "and a request from that frame");
  page.command("network", Json{{"action", "setExtraHTTPHeaders"},
                               {"headers", Json{{"X-Contract", "two"}}}});
  check(header(page.evaluate(ask)) == "two" &&
            header(page.frame(frames.cross).evaluate(ask)) == "two" &&
            header(page.frame(late).evaluate(ask)) == "two",
        "a changed header replaces it in every frame");
  page.navigate(site.a() + "/main?who=s2");
  const auto next = frames_of(page, "s2");
  const auto next_document = site.seen("/main?who=s2");
  const auto next_child = site.seen("/child?who=s2-cross");
  check(!next_document.empty() && next_document.back().contract == "two" && !next_child.empty() &&
            next_child.back().contract == "two",
        "and it stays for the next document and its frames");
  page.command("network", Json{{"action", "setExtraHTTPHeaders"}, {"headers", Json::object{}}});
  check(header(page.evaluate(ask)).empty() && header(page.frame(next.cross).evaluate(ask)).empty(),
        "an empty set removes it");

  const std::string reach = "fetch('/api/reach').then(r=>r.text(),e=>'failed')";
  page.command("network", Json{{"action", "setOffline"}, {"offline", true}});
  Json offline_main, offline_same, offline_cross;
  const auto offline_error = failure([&] {
    offline_main = page.evaluate(reach);
    offline_same = page.frame(next.same).evaluate(reach);
    offline_cross = page.frame(next.cross).evaluate(reach);
  });
  page.command("network", Json{{"action", "setOffline"}, {"offline", false}});
  check(offline_error.empty() && offline_main == Json("failed") &&
            offline_cross == Json("failed") && offline_same == Json("failed"),
        "offline fails requests from the page and both of its frames",
        Json::array{offline_main, offline_same, offline_cross, offline_error});
  check(page.evaluate(reach) == Json("api:reach") &&
            page.frame(next.cross).evaluate(reach) == Json("api:reach"),
        "and back online they succeed");

  // HTTP credentials belong to a context.
  auto bare = open(browser, site.a() + "/plain?who=s3");
  check(bare.navigate(site.a() + "/auth?who=denied").at("status").as_int() == 401,
        "a protected document answers 401 without credentials");
  auto context = browser.new_context();
  context.set_http_credentials(Json{{"username", "user"}, {"password", "pass"}});
  auto signed_in = context.new_page();
  signed_in.set_timeout(15s);
  check(signed_in.navigate(site.a() + "/auth?who=k").at("status").as_int() == 200 &&
            signed_in.title() == "k",
        "HTTP credentials answer a protected top-level document");
  signed_in.navigate(site.a() + "/plain?who=k2");
  const auto framed = add_frame(signed_in, site.b() + "/auth?who=k-frame", "k-frame");
  const auto framed_requests = site.seen("/auth?who=k-frame");
  check(!framed.empty() && !framed_requests.empty() &&
            framed_requests.back().authorization == "Basic dXNlcjpwYXNz",
        "and a protected document in a frame of another site", [&] { return texts(signed_in); });
  // A request from script, in a context that has only loaded an open page: nothing it has
  // cached can answer ahead of the challenge, so the site's first receipt has no credentials.
  auto fresh = browser.new_context();
  fresh.set_http_credentials(Json{{"username", "user"}, {"password", "pass"}});
  auto script = fresh.new_page();
  script.set_timeout(15s);
  script.navigate(site.a() + "/plain?who=k3");
  const auto fetched = script.evaluate("fetch('/auth?who=k-fetch').then(r=>r.status)");
  const auto fetches = site.seen("/auth?who=k-fetch");
  check(fetched == Json(200) && !fetches.empty() && fetches.front().authorization.empty() &&
            fetches.back().authorization == "Basic dXNlcjpwYXNz",
        "and a protected request from script, which the site challenged first",
        Json{{"status", fetched}, {"requests", fetches.size()}});
}

// ---- routes ----------------------------------------------------------------
void routes_contract(suitecut::Browser& browser, const Site& site) {
  auto page = open(browser, site.a() + "/main?who=t");
  const auto frames = frames_of(page, "t");
  page.command("network", Json{{"action", "registerRoute"},
                               {"registrationId", "contract"},
                               {"url", "**/api/routed*"},
                               {"times", 0}});
  drain(browser);
  const std::string result = ".then(async r=>r.status+':'+await r.text(),e=>'failed')";
  const auto start = [&](const std::string& tag) {
    return "window.r_" + tag + "=fetch('/api/routed?tag=" + tag + "')" + result + ",1";
  };

  page.evaluate(start("abort"));
  auto event = paused(browser, page, "tag=abort");
  check(!event.is_null() && event.at("request").at("frameId") == Json(frames.main),
        "a routed request from the page pauses and reaches the host", event);
  answer(page, event, "abort", Json{{"errorReason", "Failed"}});
  check(page.evaluate("window.r_abort") == Json("failed") &&
            site.count("/api/routed?tag=abort") == 0,
        "aborting it fails the request and nothing reaches the server");

  page.frame(frames.cross).evaluate(start("fulfill"));
  event = paused(browser, page, "tag=fulfill");
  check(!event.is_null() && event.at("request").at("frameId") == Json(frames.cross),
        "a routed request from a frame of another site pauses too", event);
  answer(page, event, "fulfill",
         Json{{"status", 201},
              {"body", "bW9ja2Vk"},  // "mocked"
              {"headers",
               Json::array{Json{{"name", "Access-Control-Allow-Origin"}, {"value", "*"}}}}});
  check(page.frame(frames.cross).evaluate("window.r_fulfill") == Json("201:mocked") &&
            site.count("/api/routed?tag=fulfill") == 0,
        "answering it gives the frame that response and nothing reaches the server");

  page.frame(frames.same).evaluate(start("continue"));
  event = paused(browser, page, "tag=continue");
  check(!event.is_null() && event.at("request").at("frameId") == Json(frames.same),
        "a routed request from a frame of the page's site pauses too", event);
  answer(page, event, "continue");
  check(page.frame(frames.same).evaluate("window.r_continue") ==
                Json("200:api:routed?tag=continue") &&
            site.count("/api/routed?tag=continue") == 1,
        "letting it through reaches the server once");

  const auto late = add_frame(page, site.b() + "/child?who=t-late", "t-late");
  page.frame(late).evaluate(start("late"));
  event = paused(browser, page, "tag=late");
  check(!event.is_null() && event.at("request").at("frameId") == Json(late),
        "a frame added after the route was set is routed too", event);
  answer(page, event, "abort", Json{{"errorReason", "Failed"}});
  check(page.frame(late).evaluate("window.r_late") == Json("failed"), "and its abort lands");

  // Nobody answers a route here, so a request that paused would never get its body.
  check(page.evaluate("fetch('/api/free').then(r=>r.text())") == Json("api:free") &&
            site.count("/api/free") == 1,
        "a request the route does not match never pauses");
  page.command("network", Json{{"action", "removeRoute"}, {"registrationId", "contract"}});
  drain(browser);
  check(page.frame(frames.cross).evaluate("fetch('/api/routed?tag=removed').then(r=>r.text())") ==
                Json("api:routed?tag=removed") &&
            site.count("/api/routed?tag=removed") == 1,
        "after the route is removed its requests go straight through");
}

// ---- a HAR started late ----------------------------------------------------
void har_contract(suitecut::Browser& browser, const Site& site) {
  auto page = open(browser, site.a() + "/main?who=h");
  const auto frames = frames_of(page, "h");
  // Every frame's load request has been answered before the recording starts.
  page.wait_for_load_state("networkidle");
  page.start_har(Json{{"content", "embed"}});
  page.evaluate("act('har')");
  page.frame(frames.same).evaluate("act('har')");
  page.frame(frames.cross).evaluate("act('har')");
  const auto late = add_frame(page, site.b() + "/child?who=h-late", "h-late");
  page.frame(late).evaluate("act('har')");
  Json entries = Json::array{};
  const auto entry = [&](const std::string& url) -> Json {
    for (const auto& item : entries.as_array())
      if (item.at("request").at("url") == Json(url)) return item;
    return nullptr;
  };
  const std::map<std::string, std::string> origins{
      {"h", site.a()}, {"h-same", site.a()}, {"h-cross", site.b()}, {"h-late", site.b()}};
  const auto complete = [&] {
    entries = page.export_har().at("log").at("entries");
    for (const auto& [who, origin] : origins)
      if (entry(origin + "/api/har?who=" + who).is_null() ||
          entry(origin + "/missing/" + who + "-har.png").is_null())
        return false;
    return true;
  };
  Json::array urls;
  const bool recorded = until(5000ms, complete);
  for (const auto& item : entries.as_array()) urls.push_back(item.at("request").at("url"));
  check(recorded, "a HAR started after the frames exist records requests from all of them",
        Json(urls));
  for (const auto& [who, origin] : origins) {
    const auto item = entry(origin + "/api/har?who=" + who);
    check(item.at("response").at("status").as_int() == 200 &&
              item.at("response").at("content").at("text") == Json("api:har?who=" + who),
          "with the response and its body: " + who, item);
    check(entry(origin + "/missing/" + who + "-har.png").at("response").at("status").as_int() ==
              404,
          "and the failed resource's status: " + who);
  }
  check(!entry(site.b() + "/child?who=h-late").is_null(),
        "and the document of a frame added while recording", Json(urls));
  check(entry(site.a() + "/api/load?who=h").is_null(),
        "but nothing from before the recording started", Json(urls));
  page.stop_har();
}

// ---- many frames -----------------------------------------------------------
void many_contract(suitecut::Browser& browser, const Site& site) {
  auto page = open(browser, site.a() + "/many?who=m&n=12", "networkidle");
  std::set<std::string> identities;
  for (int i = 0; i < 12; ++i) {
    const auto who = "m-" + std::to_string(i);
    check(until(3000ms,
                [&] {
                  return !written(page, who + ":load-warn").is_null() &&
                         !failed_load(page, "/missing/" + who + "-load.png").is_null();
                }),
          "every one of twelve other-site frames has its load record: " + who,
          [&] { return texts(page); });
    const auto frame = frame_of(page, who);
    identities.insert(frame);
    check(page.frame(frame).evaluate("act('each')") == Json("api:each?who=" + who) &&
              !written(page, who + ":each-log").is_null(),
          "and answers and records when driven: " + who);
  }
  check(identities.size() == 12 && !identities.contains(""),
        "twelve frames have twelve identities");
  bool once_each = true;
  for (int i = 0; i < 12; ++i)
    once_each = once_each && site.exact("/api/each?who=m-" + std::to_string(i)) == 1;
  check(once_each, "and the server heard from each of them once");
}

// ---- a page left alone until it hides --------------------------------------
void hidden_contract(suitecut::Browser& browser, const Site& site) {
  auto page = open(browser, site.a() + "/main?who=z&tick=1");
  // Long enough after the page's last command for the engine to have hidden it.
  const auto left_alone = hidden_pages::kHidden;
  std::this_thread::sleep_for(left_alone);
  const auto before = Clock::now();
  const auto record = texts(page);  // this command shows the page again
  // The show is posted to the page: its visibility event can land after the command's answer.
  Json seen;
  const bool shown = until(2000ms, [&] {
    seen = page.evaluate("JSON.stringify(vis)");
    return seen == Json("[\"hidden\",\"visible\"]");
  });
  check(shown, "the page hid while nothing drove it, and the first command showed it", seen);
  // Timers of a hidden page run at most once a second, so a 2 s timer keeps its rate.
  const int ticks = static_cast<int>(left_alone / 2s);
  for (const auto* who : {"z", "z-same", "z-cross"}) {
    check(!written(page, std::string(who) + ":load-log").is_null() &&
              !failed_load(page, std::string("/missing/") + who + "-load.png").is_null(),
          std::string("its load record is intact: ") + who, record);
    int logged = 0;
    for (const auto& message : record.as_array())
      if (contains(message.as_string(), std::string(" ") + who + ":tick:")) ++logged;
    int received = 0;
    for (const auto& receipt : site.seen(std::string("/api/tick?who=") + who + "&"))
      if (receipt.arrived <= before) ++received;
    // Two thirds of them is enough to say the timer was not throttled further.
    check(logged >= ticks * 2 / 3 && received >= ticks * 2 / 3,
          std::string("messages and requests it made while hidden were recorded and sent: ") + who,
          Json{{"logged", logged}, {"received", received}, {"ticks", ticks}});
    check(logged >= received - 1 && logged <= received + 1,
          std::string("the record and the server agree on its ticks, to within one: ") + who,
          Json{{"logged", logged}, {"received", received}});
  }
  const auto frames = frames_of(page, "z");
  page.frame(frames.cross).evaluate("console.log('z-cross:back'),1");
  check(!written(page, "z-cross:back").is_null(),
        "a message from a frame of another site is there at once after the page comes back",
        [&] { return texts(page); });
  page.command("network", Json{{"action", "setExtraHTTPHeaders"},
                               {"headers", Json{{"X-Contract", "woke"}}}});
  check(page.frame(frames.cross)
                .evaluate("fetch('/api/headers').then(r=>r.json())")
                .at("contract") == Json("woke"),
        "a header set after it comes back reaches its other-site frame");
  page.command("network", Json{{"action", "registerRoute"},
                               {"registrationId", "woke"},
                               {"url", "**/api/routed*"},
                               {"times", 0}});
  drain(browser);
  page.frame(frames.cross)
      .evaluate("window.r=fetch('/api/routed?tag=woke').then(r=>r.status,e=>'failed'),1");
  const auto event = paused(browser, page, "tag=woke");
  check(!event.is_null(), "a route set after it comes back pauses that frame's request", event);
  answer(page, event, "abort", Json{{"errorReason", "Failed"}});
  check(page.frame(frames.cross).evaluate("window.r") == Json("failed"), "and its abort lands");
}

using Part = void (*)(suitecut::Browser&, const Site&);
}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: suitecut-native-cef_tracking_contract ENGINE OUT_DIR\n";
    return 2;
  }
  const std::string engine = argv[1];
  const std::filesystem::path out(argv[2]);
  const char* keep_going = std::getenv("CONTRACT_KEEP_GOING");
  report.keep_going = keep_going && *keep_going && std::string(keep_going) != "0";
  // With keep_going a part that cannot go on is recorded and the next runs.
  const auto guarded = [](const std::function<void()>& run) {
    try {
      run();
    } catch (const std::exception& error) {
      if (!report.keep_going) throw;
      ++report.failed;
      report.json["checks"].as_array().push_back(
          Json{{"check", report.scope + "stopped: " + error.what()}, {"ok", false}});
    }
  };
  try {
    std::filesystem::create_directories(out);
    // The session service's configuration first, then an embedder's default.
    for (const bool events : {false, true}) {
      Site site;
      report.scope = events ? "[request events on] " : "[request events off] ";
      auto browser = launch(engine, events, false);
      for (const Part part : {console_contract, navigation_contract, idle_contract,
                              settings_contract, routes_contract, har_contract, many_contract})
        guarded([&] { part(browser, site); });
      guarded([&] { events_contract(browser, site, events); });
      browser.close();
      report.check(site.errors() == 0, "no request made the site's handler throw");
    }
    report.scope = "[hidden background pages] ";
    {
      Site site;
      auto browser = launch(engine, false, true);
      guarded([&] { hidden_contract(browser, site); });
      browser.close();
      report.check(site.errors() == 0, "no request made the site's handler throw");
    }
    report.scope.clear();
    report.json["ok"] = report.failed == 0;
  } catch (const std::exception& error) {
    report.json["error"] = error.what();
  }
  std::ofstream(out / "results.json") << report.json.dump() << '\n';
  std::cout << report.json.dump() << '\n';
  return report.json.at("ok") == Json(true) ? 0 : 1;
}
