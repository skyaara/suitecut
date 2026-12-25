// SPDX-License-Identifier: MIT
#include "network/network_controls.h"
#include "include/cef_api_hash.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>

using Controls = suitecut::NetworkControls;
using Dict = Controls::Dict;
Dict Parse(const std::string& text) {
  auto value = CefParseJSON(text, JSON_PARSER_RFC);
  assert(value);
  return value->GetDictionary()->Copy(false);
}
struct Call {
  std::string method;
  Dict params;
  Controls::Result receipt;
  double deadline = 0;
};
struct Fixture {
  double now = 0;
  int owner = 1;
  std::vector<Call> calls;
  std::vector<Dict> events;
  std::vector<std::string> failures;
  Controls controls;
  Fixture()
      : controls(
            [this](const std::string&, const std::string& method, Dict params,
                   Controls::Result receipt) {
              if (method == "Fetch.enable" || method == "Fetch.disable" ||
                  method == "Network.setCacheDisabled")
                receipt(true, "");
              else
                calls.push_back({method, params->Copy(false), std::move(receipt)});
            },
            [this](Dict event) { events.push_back(event->Copy(false)); },
            [this](const auto& error) { failures.push_back(error); }, [] {},
            [this] { return now; }) {
    controls.SessionAttached("");
    controls.SetBoundedSender([this](const std::string& session, const std::string& method,
                                     Dict params, Controls::Result receipt, double deadline) {
      if (method == "Fetch.enable" || method == "Fetch.disable" ||
          method == "Network.setCacheDisabled") {
        receipt(true, "");
        return;
      }
      assert(deadline == 0 || deadline > now);
      (void)session;
      calls.push_back({method, params->Copy(false), std::move(receipt), deadline});
    });
  }
  ~Fixture() { controls.Clear(); }
  void Register(const char* id, int times = 0) {
    auto config = Parse(R"({"action":"registerRoute","url":"**/*"})");
    config->SetString("registrationId", id);
    config->SetInt("times", times);
    bool done = false;
    controls.Command(owner++, config, [&](bool ok, const auto&, const auto&) {
      assert(ok);
      done = true;
    });
    assert(done);
  }
  Dict Pause(const char* fetch, const char* native = "native-parent", const char* method = "GET") {
    auto value = Parse(
        R"({"resourceType":"XHR","frameId":"actual-frame","request":{"url":"https://native.test/original","method":"GET","headers":{}}})");
    value->SetString("requestId", fetch);
    value->SetString("networkId", native);
    value->GetDictionary("request")->SetString("method", method);
    if (std::string(method) == "OPTIONS")
      value->GetDictionary("request")->GetDictionary("headers")->SetString("Origin",
                                                                           "https://author.test");
    return value;
  }
  Dict Last(const char* kind) {
    for (auto it = events.rbegin(); it != events.rend(); ++it)
      if ((*it)->GetString("event") == kind) return (*it)->Copy(false);
    assert(false);
    return nullptr;
  }
  // Asks for a fallback of the route last handed out.
  void Fallback(Dict route, const char* config, double deadline, Controls::Done done) {
    auto command = Parse(config);
    command->SetString("routeId", route->GetDictionary("route")->GetString("id"));
    controls.Command(51, command, std::move(done), deadline, 7, 1);
  }
  void Ack() {
    while (!calls.empty()) {
      auto call = std::move(calls.front());
      calls.erase(calls.begin());
      call.receipt(true, "");
    }
  }
  Dict Will(const char* native, const char* method, bool preflight = false) {
    auto value = Parse(
        R"({"frameId":"actual-frame","loaderId":"actual-loader","type":"Fetch","request":{"url":"https://native.test/original","method":"GET","headers":{}}})");
    value->SetString("requestId", native);
    value->GetDictionary("request")->SetString("method", method);
    if (preflight)
      value->SetDictionary("initiator",
                           Parse(R"({"type":"preflight","requestId":"native-parent"})"));
    return value;
  }
};
int main() {
  assert(cef_api_hash(CEF_API_VERSION, 0));
  // The newest registration answers first, and a used-up one leaves the rest.
  {
    Fixture f;
    f.Register("first");
    f.Register("once", 1);
    f.controls.Event("Fetch.requestPaused", f.Pause("actual-fetch"), "");
    auto route = f.Last("route")->GetDictionary("route");
    assert(route->GetString("registrationId") == "once" && route->GetBool("exhausted"));
    f.controls.Event("Fetch.requestPaused", f.Pause("second-fetch", "second-network"), "");
    assert(f.Last("route")->GetDictionary("route")->GetString("registrationId") == "first");
    assert(suitecut::GlobalRouteCallbackLeases().size() == 2);
  }
  // A fallback goes to the next route the original address matched, and what it
  // changed stays with the request when no route is left.
  {
    Fixture f;
    f.Register("bottom");
    f.Register("top");
    f.controls.Event("Fetch.requestPaused", f.Pause("fallback-fetch"), "");
    auto top = f.Last("route");
    int replies = 0;
    f.Fallback(top, R"({"action":"fallback","url":"https://changed.test/new"})", 100,
               [&](bool ok, const auto&, const auto&) {
                 assert(ok);
                 ++replies;
               });
    auto bottom = f.Last("route");
    assert(replies == 1 && f.calls.empty() &&
           bottom->GetDictionary("route")->GetString("registrationId") == "bottom" &&
           bottom->GetDictionary("request")->GetString("url") == "https://changed.test/new");
    // The answered route is gone.
    f.Fallback(top, R"({"action":"fallback"})", 100, [&](bool ok, const auto&, const auto&) {
      assert(!ok);
      ++replies;
    });
    assert(replies == 2);
    f.Fallback(bottom, R"({"action":"fallback"})", 100, [&](bool ok, const auto&, const auto&) {
      assert(ok);
      ++replies;
    });
    assert(replies == 2 && f.calls.size() == 1 && f.calls[0].method == "Fetch.continueRequest" &&
           f.calls[0].params->GetString("url") == "https://changed.test/new");
    f.Ack();
    assert(replies == 3);
  }
  // The real answer arrives after the fallback's own deadline, before any Tick.
  {
    Fixture f;
    f.Register("top");
    f.controls.Event("Fetch.requestPaused", f.Pause("late-wire-ack"), "");
    int replies = 0;
    f.Fallback(f.Last("route"), R"({"action":"fallback"})", 5,
               [&](bool ok, const auto& error, const auto&) {
                 assert(!ok && error.find("original operation deadline") != std::string::npos);
                 ++replies;
               });
    assert(f.calls.size() == 1 && f.calls[0].method == "Fetch.continueRequest" &&
           f.calls[0].deadline == 5 && !replies);
    f.now = 6;
    f.Ack();
    assert(replies == 1 && f.calls.empty());
  }
  // A preflight is answered for the request it asks about, also when that
  // request took the route's only use.
  {
    Fixture f;
    f.Register("once", 1);
    f.controls.Event("Network.requestWillBeSent", f.Will("native-parent", "DELETE"), "");
    f.controls.Event("Fetch.requestPaused", f.Pause("parent-pause", "native-parent", "DELETE"), "");
    assert(f.Last("route")->GetDictionary("route")->GetString("registrationId") == "once");
    f.controls.Event("Network.requestWillBeSent", f.Will("native-preflight", "OPTIONS", true), "");
    f.controls.Event("Fetch.requestPaused", f.Pause("child-pause", "native-preflight", "OPTIONS"),
                     "");
    assert(f.calls.size() == 1 && f.calls[0].method == "Fetch.fulfillRequest" &&
           f.calls[0].params->GetInt("responseCode") == 204 &&
           f.calls[0].params->GetString("requestId") == "child-pause");
    f.Ack();
  }
  assert(suitecut::GlobalRouteCallbackLeases().size() == 0);
  std::cout << "Native route pauses: order, fallback, deadline and preflight groups passed\n";
}
