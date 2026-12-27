// SPDX-License-Identifier: MIT
// Protocol 1 of the session service (docs/embedding/api-design.md): the
// handshake and detecting a protocol 0 service, request ids and typed
// errors, roles and grants, the control rules with expectGeneration and
// claiming before the call, the event cursor, views and input. It runs the
// service against the session fake engine; nothing here is a browser.
//
// usage: session_protocol_test SERVICE FAKE_ENGINE
#include <cstdlib>
#include <fstream>
#include <future>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>

#include "session_harness.hpp"

#ifdef __APPLE__
#include <IOSurface/IOSurfaceRef.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>
#endif

using namespace session_test;

namespace {
std::string binary, engine;

using session_test::check;
// A check that prints |detail| when it fails.
void check(bool condition, const std::string& description, const Json& detail) {
  check(condition, condition ? description : description + ": " + detail.dump());
}

// A protocol 1 client over one connection: it says hello, then numbers its
// requests.
class Client {
 public:
  Client(const Service& service, Json hello_params) : connection_(service.socket()) {
    hello_ = connection_.call(
        Json{{"v", 1}, {"id", next_++}, {"op", "hello"}, {"params", std::move(hello_params)}});
  }
  static Json host(const std::string& owner) {
    return Json{{"protocols", Json::array{Json(1)}},
                {"owner", owner},
                {"role", "host"},
                {"client", Json{{"name", "session_protocol_test"}, {"version", "1"}}}};
  }
  static Json agent(const std::string& owner, const std::string& grant = "") {
    Json params{{"protocols", Json::array{Json(1)}}, {"owner", owner}, {"role", "agent"}};
    if (!grant.empty()) params["grant"] = grant;
    return params;
  }
  const Json& hello() const { return hello_; }
  // The protocol a hello reply shows: a reply without "v" is protocol 0's.
  int protocol() const { return hello_.is_object() && hello_.contains("v") ? 1 : 0; }

  Json call(const std::string& op, Json params = Json::object{}, Clock::duration timeout = 30s) {
    const auto id = next_++;
    auto reply = connection_.call(
        Json{{"v", 1}, {"id", id}, {"op", op}, {"params", std::move(params)}}, timeout);
    require(reply.is_object(), op + " got a reply");
    check(reply.at("v") == Json(1) && reply.at("id") == Json(id),
          op + " reply carries v and its id");
    if (!ok(reply))
      check(reply.at("error").contains("retryable") && reply.at("error").at("message").is_string(),
            op + " error carries message and retryable");
    return reply;
  }
  Json result(const std::string& op, Json params = Json::object{}) {
    const auto reply = call(op, std::move(params));
    require(ok(reply), op + " is ok: " + reply.dump());
    return reply.at("result");
  }
  Connection& raw() { return connection_; }

 private:
  Connection connection_;
  std::int64_t next_ = 1;
  Json hello_;
};

Json tab_of(Client& client, int page) {
  const auto listed = client.result("tabs.list");
  for (const auto& tab : listed.at("tabs").as_array())
    if (tab.at("page").as_int() == page) return tab;
  return Json{};
}
std::string control(const Json& tab) {
  return tab.is_object() ? tab.at("control").as_string() : "gone";
}
std::int64_t generation(const Json& tab) {
  return tab.is_object() ? tab.at("generation").as_int() : -1;
}
int page_of(const Json& tab) { return static_cast<int>(tab.at("page").as_int()); }

void detects_protocol0() {
  Service old(binary, engine, "old", {"--protocol-1", "off"});
  require(ok(old.start()), "start a protocol 0 only service");
  Client client(old, Client::host("detect"));
  check(client.protocol() == 0 && code(client.hello()) == "invalid_owner",
        "a protocol 0 service answers hello without v, as invalid_owner");
}

void handshake(Service& service) {
  {
    Client client(service, Client::host("hello-owner"));
    const auto& hello = client.hello();
    check(client.protocol() == 1 && ok(hello) && hello.at("id") == Json(1),
          "hello is answered in protocol 1");
    const auto& result = hello.at("result");
    check(result.at("protocol") == Json(1) &&
              result.at("service").at("name") == Json("suitecut-session") &&
              result.at("service").at("version").is_string(),
          "hello names the service and its version");
    check(result.at("owner") == Json("hello-owner") && result.at("role") == Json("host") &&
              result.at("session") == Json("protocol"),
          "hello binds owner and role");
    check(result.at("engine").at("pid").as_int() > 0 &&
              result.at("runtime").at("cef") == Json("session-fake"),
          "hello reports the engine");
    std::set<std::string> capabilities;
    for (const auto& name : result.at("capabilities").as_array())
      capabilities.insert(name.as_string());
    check(capabilities.contains("tabs") && capabilities.contains("events") &&
              capabilities.contains("agent.call") && capabilities.contains("grants"),
          "hello lists the capabilities");
    check(code(client.call("hello", Client::host("hello-owner"))) == "invalid_request",
          "a second hello is refused");
    const auto status = client.result("session.status");
    check(status.at("protocols") == Json(Json::array{Json(0), Json(1)}) &&
              status.at("session") == Json("protocol"),
          "session.status lists both protocols");
  }
  {
    Connection connection(service.socket());
    const auto first = connection.call(Json{{"v", 1}, {"id", 9}, {"op", "tabs.list"}});
    check(code(first) == "hello_required" && first.at("id") == Json(9) && first.at("v") == Json(1),
          "a connection that does not begin with hello gets hello_required");
    const auto unversioned = connection.call(Json{{"owner", "a"}, {"tabs", Json{{"op", "list"}}}});
    check(unversioned.at("v") == Json(1) && code(unversioned) == "invalid_request",
          "a protocol 1 connection stays protocol 1");
  }
  {
    Connection connection(service.socket());
    check(
        code(connection.call(Json{{"v", 2}, {"id", 1}, {"op", "hello"}})) == "protocol_unsupported",
        "an unknown v is protocol_unsupported");
  }
  {
    Connection connection(service.socket());
    const auto reply = connection.call(
        Json{{"v", 1},
             {"id", 1},
             {"op", "hello"},
             {"params", Json{{"protocols", Json::array{Json(2)}}, {"owner", "a"}}}});
    check(code(reply) == "protocol_unsupported", "no protocol in common is protocol_unsupported");
  }
  {
    Connection connection(service.socket());
    const auto reply = connection.call(Json{{"v", 1}, {"id", "seven"}, {"op", "hello"}});
    check(code(reply) == "invalid_request" && reply.at("id").is_null(),
          "a non-integer id is invalid_request, id null");
  }
  {
    Client client(service, Json{{"protocols", Json::array{Json(1)}}, {"owner", "bad owner"}});
    check(code(client.hello()) == "invalid_owner", "hello with an unsafe owner is invalid_owner");
  }
  {
    Client small(service, Json{{"protocols", Json::array{Json(1)}},
                               {"owner", "small"},
                               {"accept", Json{{"maxMessageBytes", 300}}}});
    check(code(small.call("agent.catalog")) == "reply_too_large",
          "a reply over the client's maxMessageBytes is refused");
    check(ok(small.call("tabs.list")), "a small reply still arrives");
  }
}

// tabs.share: the person and the agent drive the owner's tabs together.
void shared_control(Service& service) {
  const std::string owner = "sharing";
  Client host(service, Client::host(owner));
  Client agent(service, Client::agent(owner));
  check(
      host.hello().at("result").at("capabilities").as_array().size() > 0 &&
          [&] {
            for (const auto& name : host.hello().at("result").at("capabilities").as_array())
              if (name == Json("tabs.share")) return true;
            return false;
          }(),
      "hello names tabs.share");
  check(code(agent.call("tabs.share", Json{{"share", true}})) == "forbidden",
        "an agent may not share");
  check(code(host.call("tabs.share", Json::object{})) == "invalid_request",
        "tabs.share says share: true or false");
  check(host.result("tabs.share", Json{{"share", true}}).at("share") == Json(true),
        "a host shares");
  {
    Client stranger(service, Client::host("stranger"));
    const int theirs =
        page_of(stranger.result("tabs.open", Json{{"url", "https://stranger.test/"}}));
    stranger.call("input.key", Json{{"view", theirs}, {"action", "down"}, {"key", "a"}});
    check(control(tab_of(stranger, theirs)) == "human", "sharing is the owner's own");
  }

  const int page = page_of(host.result("tabs.open", Json{{"url", "https://sharing.test/"}}));
  agent.result(
      "agent.call",
      Json{{"page", page}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "1"}}}});
  check(control(tab_of(host, page)) == "agent" && generation(tab_of(host, page)) == 2,
        "the agent holds the tab");

  host.call("input.pointer",
            Json{{"view", page}, {"action", "down"}, {"x", 3}, {"y", 4}, {"button", "left"}});
  host.call("input.pointer", Json{{"view", page}, {"action", "up"}, {"button", "left"}});
  host.call("input.key", Json{{"view", page}, {"action", "down"}, {"key", "Enter"}});
  host.call("input.text", Json{{"view", page}, {"text", "hi"}});
  host.call("tabs.navigate", Json{{"page", page}, {"url", "https://sharing.test/b"}});
  check(control(tab_of(host, page)) == "agent" && generation(tab_of(host, page)) == 2,
        "sharing, a press, a key, text and a navigation leave the agent's tab with it");

  // A press during the agent's call doesn't take the call's tab from it.
  std::thread presser([&] {
    std::this_thread::sleep_for(300ms);
    Client person(service, Client::host(owner));
    person.call("input.pointer",
                Json{{"view", page}, {"action", "down"}, {"x", 5}, {"y", 5}, {"button", "left"}});
  });
  const auto kept = agent.result(
      "agent.call",
      Json{{"page", page}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "slow:1200"}}}});
  presser.join();
  check(!kept.contains("controlLost") && kept.at("generation") == Json(2),
        "the agent's call keeps its tab through the person's press");

  const int other = page_of(host.result("tabs.open", Json{{"url", "https://sharing.test/c"}}));
  host.call("input.pointer",
            Json{{"view", other}, {"action", "down"}, {"x", 1}, {"y", 1}, {"button", "left"}});
  check(control(tab_of(host, other)) == "human",
        "sharing, a press still takes a tab that isn't the agent's");

  check(ok(host.call("tabs.take", Json{{"page", page}})) &&
            control(tab_of(host, page)) == "human" && generation(tab_of(host, page)) == 3,
        "tabs.take still takes the tab");
  check(code(agent.call("agent.call", Json{{"page", page},
                                           {"tool", "evaluate"},
                                           {"arguments", Json{{"expression", "1"}}}})) ==
            "human_in_control",
        "a tab taken while sharing refuses the agent");
  host.call("tabs.release", Json{{"page", page}});

  check(host.result("tabs.share", Json{{"share", false}}).at("share") == Json(false),
        "a host stops sharing");
  agent.result(
      "agent.call",
      Json{{"page", page}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "1"}}}});
  host.call("input.key", Json{{"view", page}, {"action", "down"}, {"key", "a"}});
  check(control(tab_of(host, page)) == "human", "not sharing, a key takes the tab again");
}

void control_rules(Service& service) {
  const std::string owner = "rules";
  Client host(service, Client::host(owner));
  Client agent(service, Client::agent(owner));
  check(ok(agent.hello()) && agent.hello().at("result").at("role") == Json("agent"),
        "an agent says hello");
  const int page = page_of(host.result("tabs.open", Json{{"url", "https://rules.test/"}}));
  check(control(tab_of(host, page)) == "unclaimed" && generation(tab_of(host, page)) == 1,
        "a host's tab opens unclaimed");

  // Rule 5: an agent call on an unclaimed tab claims it before it runs.
  std::thread slow([&] {
    Client other(service, Client::agent(owner));
    other.call("agent.call", Json{{"page", page},
                                  {"tool", "evaluate"},
                                  {"arguments", Json{{"expression", "slow:1500"}}}});
  });
  check(eventually([&] { return control(tab_of(host, page)) == "agent"; }, 1000ms),
        "the tab is the agent's while its first call still runs");
  slow.join();
  check(generation(tab_of(host, page)) == 2, "claiming is one control change");

  const auto called = agent.result("agent.call", Json{{"page", page},
                                                      {"tool", "evaluate"},
                                                      {"arguments", Json{{"expression", "1"}}},
                                                      {"expectGeneration", 2}});
  check(called.at("result") == Json(42) && called.at("generation") == Json(2) &&
            !called.contains("controlLost"),
        "an agent call returns its result and generation");
  check(code(agent.call("agent.call", Json{{"page", page},
                                           {"tool", "evaluate"},
                                           {"arguments", Json{{"expression", "1"}}},
                                           {"expectGeneration", 1}})) == "stale_generation",
        "rule 6: a stale expectGeneration is refused");

  // Rule 7: a person taking the tab during a call doesn't cancel it.
  std::thread taker([&] {
    std::this_thread::sleep_for(300ms);
    Client person(service, Client::host(owner));
    person.call("tabs.take", Json{{"page", page}});
  });
  const auto lost = agent.result(
      "agent.call",
      Json{{"page", page}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "slow:1200"}}}});
  taker.join();
  check(lost.at("controlLost") == Json(true) && lost.at("generation") == Json(3),
        "rule 7: the result says control was lost");
  // Rule 4.
  check(code(agent.call("agent.call", Json{{"page", page},
                                           {"tool", "evaluate"},
                                           {"arguments", Json{{"expression", "1"}}}})) ==
            "human_in_control",
        "rule 4: a person's tab refuses agent calls");
  check(generation(tab_of(host, page)) == 3, "a refused call changes nothing");

  // Roles.
  for (const auto& [op, params] : std::vector<std::pair<std::string, Json>>{
           {"tabs.take", Json{{"page", page}}},
           {"tabs.navigate", Json{{"page", page}, {"url", "https://rules.test/b"}}},
           {"view.resize", Json{{"view", page}, {"width", 100}, {"height", 100}}},
           {"input.pointer", Json{{"view", page}, {"action", "move"}, {"x", 1}, {"y", 1}}},
           {"input.text", Json{{"view", page}, {"text", "x"}}},
           {"session.close", Json::object{}},
           {"session.grant", Json::object{}},
           {"tabs.open", Json{{"by", "human"}}},
           {"tabs.close", Json{{"page", page}}}})
    check(code(agent.call(op, params)) == "forbidden", "an agent may not use " + op);
  check(ok(agent.call("tabs.release", Json{{"page", page}})) &&
            control(tab_of(host, page)) == "human",
        "an agent's release leaves a person's tab alone");
  check(ok(host.call("tabs.release", Json{{"page", page}})) &&
            control(tab_of(host, page)) == "unclaimed" && generation(tab_of(host, page)) == 4,
        "the host releases its person's tab");
  const int own = page_of(agent.result("tabs.open"));
  check(control(tab_of(host, own)) == "agent", "an agent's tab opens as the agent's");
  check(ok(agent.call("tabs.release", Json{{"page", own}})) &&
            control(tab_of(host, own)) == "unclaimed",
        "an agent releases its own tab");
  agent.call("agent.call",
             Json{{"page", own}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "1"}}}});
  check(ok(agent.call("tabs.close", Json{{"page", own}})), "an agent closes a tab it controls");

  // Rule 8.
  Client stranger(service, Client::host("stranger"));
  check(stranger.result("tabs.list").at("tabs").as_array().empty(),
        "rule 8: another owner lists none of these tabs");
  for (const auto& [op, params] : std::vector<std::pair<std::string, Json>>{
           {"tabs.take", Json{{"page", page}}},
           {"tabs.close", Json{{"page", page}}},
           {"view.screenshot", Json{{"page", page}}},
           {"agent.call",
            Json{{"page", page}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "1"}}}}}})
    check(code(stranger.call(op, params)) == "unknown_page",
          "rule 8: another owner's " + op + " is unknown_page");
  check(code(stranger.call("input.key", Json{{"view", page}, {"action", "down"}, {"key", "a"}})) ==
            "unknown_page",
        "rule 8: another owner's view is unknown");
  check(code(host.call("tabs.open", Json{{"url", "javascript:alert(1)"}})) == "invalid_url",
        "only http and https open");
  check(code(host.call("tabs.fly")) == "invalid_request", "an unknown op is invalid_request");
  host.call("tabs.close", Json{{"page", page}});
}

// A tabs step of an act sequence reaches the tabs the session keeps from
// agents' tools. It lists the owner's tabs and shows one of them, under the
// rules a call's own page is held to, and does nothing else.
void tabs_steps() {
  Service service(binary, engine, "steps");
  require(ok(service.start()), "start a service for tabs steps");
  const std::string owner = "steps";
  Client host(service, Client::host(owner));
  Client agent(service, Client::agent(owner));
  Client stranger(service, Client::host("steps-stranger"));
  const int page = page_of(host.result("tabs.open", Json{{"url", "https://steps.test/"}}));
  const int second = page_of(host.result("tabs.open", Json{{"url", "https://steps.test/b"}}));
  const int theirs = page_of(stranger.result("tabs.open", Json{{"url", "https://stranger.test/"}}));
  const auto act = [&](Json step) {
    return agent
        .result("agent.call", Json{{"page", page},
                                   {"tool", "act"},
                                   {"arguments", Json{{"response", "none"},
                                                      {"actions", Json::array{std::move(step)}}}}})
        .at("result");
  };
  const auto refused = [](const Json& result) {
    return result.at("ok") == Json(false) && result.contains("error");
  };
  const auto listed = [&] {
    std::set<std::int64_t> pages;
    const auto result = act(Json{{"action", "tabs"}, {"do", "list"}});
    require(result.at("ok") == Json(true), "a tabs step lists: " + result.dump());
    for (const auto& entry : result.at("results").at(0).at("result").at("pages").as_array())
      pages.insert(entry.at("pageId").as_int());
    return pages;
  };
  check(listed() == std::set<std::int64_t>{page, second},
        "a tabs step lists the owner's tabs and takes none of another owner's");

  for (const auto& step : {Json{{"action", "tabs"}, {"do", "adopt"}, {"pageId", theirs}},
                           Json{{"action", "tabs"}, {"do", "new"}},
                           Json{{"action", "tabs"}, {"do", "new"}, {"incognito", true}},
                           Json{{"action", "tabs"}, {"do", "new"}, {"profile", "work"}},
                           Json{{"action", "tabs"}, {"do", "close"}, {"pageId", second}}}) {
    const auto result = act(step);
    check(refused(result) && result.at("execution") == Json("notSent"),
          "a tabs step does not " + step.at("do").as_string(), result);
  }
  check(refused(act(Json{{"action", "tabs"}, {"do", "switch"}, {"pageId", theirs}})),
        "a tabs step does not show another owner's tab");
  check(listed() == std::set<std::int64_t>{page, second} &&
            static_cast<int>(host.result("tabs.list").at("tabs").as_array().size()) == 2 &&
            control(tab_of(stranger, theirs)) == "unclaimed",
        "the refused steps opened, took and closed nothing");

  host.result("tabs.take", Json{{"page", second}});
  const auto generation_taken = generation(tab_of(host, second));
  check(refused(act(Json{{"action", "tabs"}, {"do", "switch"}, {"pageId", second}})) &&
            control(tab_of(host, second)) == "human" &&
            generation(tab_of(host, second)) == generation_taken,
        "a tabs step does not show a tab the person is using");
  host.result("tabs.release", Json{{"page", second}});
  const auto shown = act(Json{{"action", "tabs"}, {"do", "switch"}, {"pageId", second}});
  check(shown.at("ok") == Json(true) && control(tab_of(host, second)) == "agent",
        "a tabs step shows the owner's free tab and takes it for the agent", shown);
  // The next call is on its own page again.
  check(agent.result("agent.call", Json{{"page", page},
                                        {"tool", "evaluate"},
                                        {"arguments", Json{{"expression", "1"}}}})
                .at("result") == Json(42),
        "a call after a switching step runs on its own page");
}

void grants(Service& service) {
  const std::string owner = "granting";
  Client host(service, Client::host(owner));
  const auto granted = host.result("session.grant", Json{{"tools", Json::array{Json("core")}}});
  const auto token = granted.at("grant").as_string();
  check(token.size() == 64 && token.find_first_not_of("0123456789abcdef") == std::string::npos,
        "a grant is 32 random bytes in hex");
  check(code(host.call("session.grant", Json{{"owner", "someone-else"}})) == "forbidden",
        "a host grants only its owner");
  check(code(host.call("session.grant", Json{{"tools", Json::array{Json("wizardry")}}})) ==
            "invalid_request",
        "an unknown tool group is refused");

  Client agent(service, Client::agent(owner, token));
  const auto& bound = agent.hello().at("result");
  check(bound.at("role") == Json("agent") && bound.at("tools") == Json(Json::array{Json("core")}),
        "a granted agent gets the grant's tools");
  std::set<std::string> names;
  const auto catalog = agent.result("agent.catalog");
  for (const auto& tool : catalog.at("tools").as_array()) names.insert(tool.at("name").as_string());
  check(names.contains("navigate") && !names.contains("evaluate"), "the catalogue is the grant's");
  const int page = page_of(agent.result("tabs.open"));
  check(
      code(agent.call("agent.call", Json{{"page", page},
                                         {"tool", "evaluate"},
                                         {"arguments", Json{{"expression", "1"}}}})) == "forbidden",
      "a tool outside the grant is forbidden");
  check(
      code(agent.call("agent.call", Json{{"page", page}, {"tool", "wizardry"}})) == "unknown_tool",
      "a tool nobody offers is unknown_tool");
  check(ok(agent.call("agent.call", Json{{"page", page},
                                         {"tool", "navigate"},
                                         {"arguments", Json{{"url", "https://granted.test/"}}}})),
        "a tool in the grant runs");

  Client wrong(service, Client::agent("not-granting", token));
  check(code(wrong.hello()) == "not_granted", "a grant does not work for another owner");
  Client forged(service, Client::agent(owner, std::string(64, 'a')));
  check(code(forged.hello()) == "not_granted", "a made-up grant is refused");

  check(ok(host.call("session.revoke", Json{{"grant", token}})), "the host revokes the grant");
  check(code(agent.call("tabs.list")) == "not_granted", "a revoked grant's connection is refused");
  check(code(host.call("session.revoke", Json{{"grant", token}})) == "not_granted",
        "a grant revokes once");

  const auto brief = host.result("session.grant", Json{{"ttlMs", 200}}).at("grant").as_string();
  std::this_thread::sleep_for(400ms);
  Client late(service, Client::agent(owner, brief));
  check(code(late.hello()) == "not_granted", "an expired grant is refused");
  host.call("tabs.close", Json{{"page", page}});
}

// Code mode: the code tool runs a script over the caller's own tools. The
// fake engine plays the script page: `SCRIPT [calls]` asks for those calls in
// order and returns their results.
Json script(Json::array calls) { return Json{{"code", "SCRIPT " + Json(std::move(calls)).dump()}}; }
Json step(const char* tool, Json arguments) {
  return Json{{"tool", tool}, {"arguments", std::move(arguments)}};
}
void code_mode(Service& service) {
  const std::string owner = "scripting";
  Client host(service, Client::host(owner));
  std::set<std::string> capabilities;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    capabilities.insert(name.as_string());
  check(capabilities.contains("agent.code"), "hello offers agent.code");
  const auto token = host.result("session.grant", Json{{"tools", Json::array{Json("core")}}})
                         .at("grant")
                         .as_string();
  Client agent(service, Client::agent(owner, token));
  std::string api;
  const auto catalog = agent.result("agent.catalog");
  for (const auto& tool : catalog.at("tools").as_array())
    if (tool.at("name") == Json("code")) api = tool.at("description").as_string();
  check(api.find("  navigate(") != std::string::npos && api.find("  act(") != std::string::npos,
        "the code tool's description is the API of the caller's tools");
  check(api.find("  evaluate(") == std::string::npos && api.find("  pages(") == std::string::npos &&
            api.find("  code(") == std::string::npos,
        "and of nothing outside the grant, the session's own tools or itself");

  const int page = page_of(agent.result("tabs.open"));
  const auto run = [&](Client& client, int tab, Json::array calls) {
    return client.result("agent.call",
                         Json{{"page", tab}, {"tool", "code"}, {"arguments", script(calls)}});
  };
  const auto url = [&](int tab) { return tab_of(host, tab).at("url").as_string(); };
  auto ran = run(agent, page,
                 {step("navigate", Json{{"url", "https://first.test/"}}),
                  step("navigate", Json{{"url", "https://second.test/"}})});
  check(ran.at("result").at("ok") == Json(true) && ran.at("result").at("calls") == Json(2) &&
            ran.at("result").at("result").as_array().size() == 2 &&
            ran.at("result").at("logs") == Json(Json::array{Json("ran 2")}),
        "a script's calls run in order and its value and logs come back: " + ran.dump());
  check(eventually([&] { return url(page) == "https://second.test/"; }, 2000ms) &&
            control(tab_of(host, page)) == "agent" && !ran.contains("controlLost"),
        "the calls reached the tab, which is the agent's");

  ran = run(agent, page,
            {step("evaluate", Json{{"expression", "1"}}),
             step("navigate", Json{{"url", "https://third.test/"}})});
  check(ran.at("result").at("ok") == Json(false) &&
            ran.at("result").at("error").as_string().find("grant does not include evaluate") !=
                std::string::npos,
        "a script cannot call a tool outside its grant: " + ran.dump());
  check(url(page) == "https://second.test/", "and the run ends there");
  for (const auto& [tool, why] : std::map<std::string, std::string>{{"pages", "Not a session tool"},
                                                                    {"code", "another run"}}) {
    ran = run(agent, page, {step(tool.c_str(), Json::object{})});
    check(ran.at("result").at("ok") == Json(false) &&
              ran.at("result").at("error").as_string().find(why) != std::string::npos,
          "a script cannot call " + tool + ": " + ran.dump());
  }
  check(code(agent.call("agent.call", Json{{"page", page}, {"tool", "code"}})) == "failed",
        "code needs its code");

  // A person who takes the tab stops the script's next call.
  Client driver(service, Client::agent(owner));
  const int own = page_of(driver.result("tabs.open", Json{{"url", "https://taken.test/"}}));
  std::thread taker([&] {
    std::this_thread::sleep_for(300ms);
    Client person(service, Client::host(owner));
    person.call("tabs.take", Json{{"page", own}});
  });
  const auto lost = run(driver, own,
                        {step("evaluate", Json{{"expression", "slow:1000"}}),
                         step("navigate", Json{{"url", "https://after.test/"}})});
  taker.join();
  check(lost.at("controlLost") == Json(true) && lost.at("result").at("ok") == Json(false) &&
            lost.at("result").at("error").as_string().find("person took this tab") !=
                std::string::npos,
        "a person taking the tab ends the script at its next call: " + lost.dump());
  check(url(own) == "https://taken.test/", "which never reaches the tab");
  host.call("tabs.close", Json{{"page", page}});
  host.call("tabs.close", Json{{"page", own}});
}

void code_off() {
  Service service(binary, engine, "no-code", {"--code", "off"});
  require(ok(service.start()), "start a service without code mode");
  Client host(service, Client::host("plain"));
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    check(name != Json("agent.code"), "with --code off, hello does not offer agent.code");
  const auto catalog = host.result("agent.catalog");
  for (const auto& tool : catalog.at("tools").as_array())
    check(tool.at("name") != Json("code"), "nor does the catalogue");
  const int page = page_of(host.result("tabs.open"));
  check(code(host.call("agent.call",
                       Json{{"page", page}, {"tool", "code"}, {"arguments", script({})}})) ==
            "unknown_tool",
        "and code is not a tool");
}

void events(Service& service) {
  const std::string owner = "eventful";
  Client host(service, Client::host(owner));
  Client reader(service, Client::host(owner));
  const auto first = reader.result("events.next", Json{{"cursor", 0}, {"timeoutMs", 0}});
  check(first.at("events").at(0).at("type") == Json("resync"), "a first read is resync");
  auto cursor = first.at("cursor").as_int();
  const auto idle_start = Clock::now();
  const auto idle = reader.result("events.next", Json{{"cursor", cursor}, {"timeoutMs", 300}});
  check(idle.at("events").as_array().empty() && idle.at("cursor").as_int() == cursor &&
            Clock::now() - idle_start >= 250ms,
        "with nothing new, events.next waits and returns none");

  const int page = page_of(host.result("tabs.open", Json{{"url", "https://events.test/"}}));
  const auto opened = reader.result("events.next", Json{{"cursor", cursor}, {"timeoutMs", 5000}});
  check(!opened.at("events").as_array().empty() &&
            opened.at("events").at(0).at("type") == Json("tab.changed") &&
            opened.at("cursor").as_int() > cursor,
        "opening a tab is a tab.changed event");
  cursor = opened.at("cursor").as_int();
  if (!eventually([&] {
        const auto next = reader.result("events.next", Json{{"cursor", cursor}, {"timeoutMs", 0}});
        cursor = next.at("cursor").as_int();
        return tab_of(host, page).at("url") == Json("https://events.test/");
      }))
    check(false, "the tab's URL arrives");

  std::thread later([&] {
    std::this_thread::sleep_for(200ms);
    Client person(service, Client::host(owner));
    person.call("tabs.take", Json{{"page", page}});
  });
  const auto taken = reader.result("events.next", Json{{"cursor", cursor}, {"timeoutMs", 5000}});
  later.join();
  const auto& event = taken.at("events").at(0);
  check(event.at("type") == Json("tab.changed") && event.at("tab").at("control") == Json("human") &&
            event.at("tab").at("title") == Json("Title of https://events.test/"),
        "a take wakes the reader with the tab as it is, title included");
  cursor = taken.at("cursor").as_int();

  Client stranger(service, Client::host("other-events"));
  const auto other_first = stranger.result("events.next", Json{{"cursor", 0}, {"timeoutMs", 0}});
  const auto mine = host.result("tabs.release", Json{{"page", page}});
  (void)mine;
  const auto other = stranger.result(
      "events.next", Json{{"cursor", other_first.at("cursor").as_int()}, {"timeoutMs", 300}});
  check(other.at("events").as_array().empty(), "another owner sees none of these events");

  host.call("tabs.close", Json{{"page", page}});
  bool closed = false;
  for (int round = 0; round < 5 && !closed; ++round) {
    const auto next = reader.result("events.next", Json{{"cursor", cursor}, {"timeoutMs", 2000}});
    for (const auto& item : next.at("events").as_array())
      closed =
          closed || (item.at("type") == Json("tab.closed") && item.at("page").as_int() == page);
    cursor = next.at("cursor").as_int();
  }
  check(closed, "closing a tab is a tab.closed event");
}

// With no reader left, events are not kept: a new reader with an old cursor
// starts again from resync.
void reader_resync(Service& service) {
  const std::string owner = "resyncing";
  Client host(service, Client::host(owner));
  std::int64_t cursor = 0;
  {
    Client reader(service, Client::host(owner));
    cursor =
        reader.result("events.next", Json{{"cursor", 0}, {"timeoutMs", 0}}).at("cursor").as_int();
  }
  // The reader's connection has gone; give the service a moment to notice.
  std::this_thread::sleep_for(1500ms);
  const int page = page_of(host.result("tabs.open"));
  Client reader(service, Client::host(owner));
  const auto next = reader.result("events.next", Json{{"cursor", cursor}, {"timeoutMs", 0}});
  check(next.at("events").at(0).at("type") == Json("resync"),
        "events missed with no reader read as resync");
  host.call("tabs.close", Json{{"page", page}});
}

// The last command of a kind the session sent the engine.
Json last_command(const Service& service, const std::string& kind) {
  Json found;
  for (const auto& command : service.commands())
    if (command.at("command") == Json(kind)) found = command;
  return found;
}

#ifdef __APPLE__
// A view's receiving end: a bootstrap name checked in, as an app does.
class Receiver {
 public:
  Receiver() {
    name_ = "com.suitecut.test.view." + std::to_string(::getpid());
    require(bootstrap_check_in(bootstrap_port, name_.c_str(), &port_) == KERN_SUCCESS,
            "check in a view's port");
  }
  ~Receiver() { mach_port_mod_refs(mach_task_self(), port_, MACH_PORT_RIGHT_RECEIVE, -1); }
  const std::string& name() const { return name_; }
  // The next real frame's size and pixel format, or nothing within a second.
  // The fake engine follows each real frame with a forged 2x2 one, skipped.
  struct Frame {
    std::uint32_t width = 0, height = 0, format = 0;
  };
  std::optional<Frame> next() {
    for (;;) {
      struct {
        mach_msg_header_t header;
        mach_msg_body_t body;
        mach_msg_port_descriptor_t surface;
        std::uint32_t magic, width, height, reserved;
        std::uint64_t timestamp;
        mach_msg_trailer_t trailer;
      } message{};
      if (mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof message, port_, 1000,
                   MACH_PORT_NULL) != MACH_MSG_SUCCESS)
        return std::nullopt;
      IOSurfaceRef surface = IOSurfaceLookupFromMachPort(message.surface.name);
      mach_port_deallocate(mach_task_self(), message.surface.name);
      if (!surface) continue;
      Frame frame{message.width, message.height, IOSurfaceGetPixelFormat(surface)};
      CFRelease(surface);
      return frame;
    }
  }

 private:
  std::string name_;
  mach_port_t port_ = MACH_PORT_NULL;
};

// view.attach's scale, fps and format, and view.resize's scale.
void view_options(Service& service) {
  Client host(service, Client::host("view-options"));
  std::set<std::string> capabilities;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    capabilities.insert(name.as_string());
  check(capabilities.contains("view.scale") && capabilities.contains("view.fps") &&
            capabilities.contains("view.format.bgra"),
        "hello lists view.scale, view.fps and view.format.bgra");

  Receiver receiver;
  const Json sink{{"kind", "mach-bootstrap"}, {"name", receiver.name()}};
  int page = page_of(host.result("tabs.open"));
  host.result("view.resize", Json{{"view", page}, {"width", 101}, {"height", 51}});
  auto attached = host.result("view.attach", Json{{"page", page}, {"sink", sink}});
  check(attached.at("scale").as_double() == 2 && attached.at("fps").as_int() == 120 &&
            attached.at("format") == Json("nv12"),
        "a view keeps the launch scale, runs at the session's view rate and gets NV12");
  auto output = last_command(service, "surfaceOutput");
  check(output.at("fps").as_int() == 120 && output.at("format") == Json("nv12"),
        "the engine is asked for the view's rate and format");
  auto frame = receiver.next();
  check(frame && frame->width == 202 && frame->height == 102 && frame->format == 0x34323066,
        "an NV12 frame is the CSS size at the launch scale, in 420f");
  host.call("view.detach", Json{{"view", page}});
  host.call("tabs.close", Json{{"page", page}});

  page = page_of(host.result("tabs.open"));
  host.result("view.resize", Json{{"view", page}, {"width", 101}, {"height", 51}});
  attached = host.result(
      "view.attach",
      Json{{"page", page}, {"sink", sink}, {"scale", 1.5}, {"fps", 60}, {"format", "bgra"}});
  check(attached.at("scale").as_double() == 1.5 && attached.at("fps").as_int() == 60 &&
            attached.at("format") == Json("bgra"),
        "view.attach answers with the scale, rate and format it asked for");
  check(last_command(service, "viewport").at("scale").as_double() == 1.5,
        "the engine is asked for the view's scale");
  output = last_command(service, "surfaceOutput");
  check(output.at("fps").as_int() == 60 && output.at("format") == Json("bgra"),
        "the engine is asked for the view's own rate and BGRA");
  frame = receiver.next();
  check(frame && frame->width == 152 && frame->height == 77 && frame->format == 0x42475241,
        "a BGRA frame is the CSS size at the view's scale, rounded up and not to even");
  auto resized = host.result("view.resize",
                             Json{{"view", page}, {"width", 200}, {"height", 100}, {"scale", 1}});
  check(resized.at("scale").as_double() == 1, "view.resize changes the scale");
  frame = receiver.next();
  check(frame && frame->width == 200 && frame->height == 100,
        "frames follow a resize to the new scale");
  resized = host.result("view.resize", Json{{"view", page}, {"width", 300}, {"height", 100}});
  check(
      resized.at("scale").as_double() == 1 && !last_command(service, "viewport").contains("scale"),
      "a resize without a scale keeps the view's");

  for (const auto& [params, expected] :
       std::vector<std::pair<Json, std::string>>{{Json{{"fps", 0}}, "invalid_input"},
                                                 {Json{{"fps", 241}}, "invalid_input"},
                                                 {Json{{"fps", 59.94}}, "invalid_input"},
                                                 {Json{{"scale", 0.1}}, "invalid_input"},
                                                 {Json{{"scale", "2"}}, "invalid_input"},
                                                 {Json{{"format", "rgb565"}}, "unsupported"}}) {
    auto request = params;
    request["page"] = page;
    request["sink"] = sink;
    request["replace"] = true;
    check(code(host.call("view.attach", request)) == expected,
          "view.attach refuses " + params.dump());
  }
  check(code(host.call("view.resize",
                       Json{{"view", page}, {"width", 9}, {"height", 9}, {"scale", 9}})) ==
            "invalid_input",
        "view.resize refuses a scale over 8");
  host.call("tabs.close", Json{{"page", page}});

  // A host that goes without detaching leaves the tab as a detach does.
  double unwatched = 0;
  {
    Client second(service, Client::host("view-left"));
    page = page_of(second.result("tabs.open"));
    second.result("view.resize", Json{{"view", page}, {"width", 80}, {"height", 60}});
    const Json view{{"page", page}, {"sink", sink}, {"scale", 1.5}};
    second.result("view.attach", view);
    second.result("view.detach", Json{{"view", page}});
    unwatched = last_command(service, "viewport").at("scale").as_double();
    second.result("view.attach", view);
    check(unwatched != 1.5 && last_command(service, "viewport").at("scale").as_double() == 1.5,
          "a view's scale is the tab's while it is attached");
  }
  bool restored = false;
  for (int tries = 0; tries < 100 && !restored; ++tries) {
    const auto viewport = last_command(service, "viewport");
    restored = viewport.contains("scale") && viewport.at("scale").as_double() == unwatched;
    if (!restored) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  check(restored, "a tab whose host went gets its own scale back");
  Client third(service, Client::host("view-left"));
  check(ok(third.call("view.attach", Json{{"page", page}, {"sink", sink}})),
        "and the next host attaches to it");
  third.call("tabs.close", Json{{"page", page}});
}
#endif

#ifdef __APPLE__
// Remote-layer views: a host opens a windowed tab with sink remote-layer and
// shows it through the engine's Core Animation context. The context id is a
// bearer capability to display the page: only a host gets it.
void remote_layer(Service& service) {
  const std::string owner = "layering";
  Client host(service, Client::host(owner));
  Client agent(service, Client::agent(owner));
  const auto listed = [](const Client& client) {
    std::set<std::string> names;
    for (const auto& name : client.hello().at("result").at("capabilities").as_array())
      names.insert(name.as_string());
    return names;
  };
  check(listed(host).contains("view.remoteLayer"), "a host hears of view.remoteLayer");
  check(!listed(agent).contains("view.remoteLayer"), "an agent doesn't");

  const Json rect{{"x", 100}, {"y", 200.5}, {"width", 640}, {"height", 480}};
  check(code(agent.call("tabs.open", Json{{"sink", "remote-layer"}})) == "forbidden",
        "an agent may not open a remote-layer tab");
  check(code(host.call("tabs.open", Json{{"sink", "dmabuf"}})) == "unsupported",
        "a tab's sink is remote-layer or none");
  const auto agent_page =
      agent.call("agent.call",
                 Json{{"tool", "pages"}, {"arguments", Json{{"action", "new"}, {"layer", true}}}});
  check(!ok(agent_page), "the pages tool takes no layer argument");

  const auto opened = host.result("tabs.open", Json{{"sink", "remote-layer"}});
  const int page = page_of(opened);
  check(opened.at("sink") == Json("remote-layer"), "the tab says its sink");
  check(last_command(service, "context").at("params").at("layer") == Json(true),
        "the engine is asked for a layer page");
  check(tab_of(agent, page).at("sink") == Json("remote-layer") &&
            !tab_of(agent, page).contains("contextId"),
        "tabs.list shows the sink and no context id");

  Receiver receiver;
  check(code(host.call("view.attach", Json{{"page", page},
                                           {"sink", Json{{"kind", "mach-bootstrap"},
                                                         {"name", receiver.name()}}}})) ==
            "unsupported",
        "a remote-layer tab has no mach view");
  check(code(host.call("view.attach", Json{{"page", page}, {"sink", "remote-layer"}})) ==
            "invalid_input",
        "a remote-layer view needs its screenRect");
  check(code(host.call(
            "view.attach",
            Json{{"page", page},
                 {"sink", "remote-layer"},
                 {"screenRect", Json{{"x", 0}, {"y", 0}, {"width", 0}, {"height", 9}}}})) ==
            "invalid_input",
        "a screenRect has a size");
  check(code(agent.call("view.attach",
                        Json{{"page", page}, {"sink", "remote-layer"}, {"screenRect", rect}})) ==
            "forbidden",
        "an agent may not attach a view");

  const auto attached = host.result(
      "view.attach", Json{{"page", page}, {"sink", "remote-layer"}, {"screenRect", rect}});
  check(attached.at("view").as_int() == page && attached.at("sink") == Json("remote-layer") &&
            attached.at("contextId").as_int() == 4000000001LL &&
            attached.at("width").as_int() == 640 && attached.at("height").as_int() == 480 &&
            attached.at("scale").as_double() == 2 && attached.at("engine").at("pid").as_int() > 0,
        "view.attach answers with the context id, size, scale and engine");
  auto command = last_command(service, "layerView");
  check(command.at("action") == Json("attach") && command.at("screenRect").at("y") == Json(200.5) &&
            command.at("visible") == Json(true),
        "the engine is asked to attach at the screenRect");
  check(code(host.call("view.attach", Json{{"page", page},
                                           {"sink", Json{{"kind", "remote-layer"}}},
                                           {"screenRect", rect}})) == "view_busy",
        "a second view is view_busy");
  check(ok(host.call("view.attach", Json{{"page", page},
                                         {"sink", Json{{"kind", "remote-layer"}}},
                                         {"screenRect", rect},
                                         {"replace", true}})),
        "replace makes a new view");

  const Json moved{{"x", -500}, {"y", 40}, {"width", 800}, {"height", 600}};
  const auto placed = host.result("view.place", Json{{"view", page}, {"screenRect", moved}});
  check(placed.at("width").as_int() == 800 && placed.at("height").as_int() == 600 &&
            last_command(service, "layerView").at("action") == Json("place"),
        "view.place moves and sizes the view");
  check(code(agent.call("view.place", Json{{"view", page}, {"screenRect", moved}})) == "forbidden",
        "an agent may not place a view");
  check(code(host.call("view.resize", Json{{"view", page}, {"width", 300}, {"height", 200}})) ==
            "invalid_input",
        "a remote-layer view's resize takes a screenRect");
  check(host.result("view.resize", Json{{"view", page}, {"screenRect", rect}}).at("width") ==
            Json(640),
        "view.resize with a screenRect places the view");

  check(host.result("view.visible", Json{{"view", page}, {"visible", false}}).at("visible") ==
                Json(false) &&
            last_command(service, "layerView").at("visible") == Json(false),
        "view.visible hides the view");
  check(code(host.call("view.visible", Json{{"view", page}, {"visible", "no"}})) == "invalid_input",
        "visible is true or false");

  check(ok(host.call("input.key", Json{{"view", page}, {"action", "down"}, {"key", "a"}})) &&
            last_command(service, "input").at("backend") == Json("cef"),
        "a viewer's keys go to the engine's native input");
  host.call("tabs.release", Json{{"page", page}});

  check(ok(host.call("view.detach", Json{{"view", page}})) &&
            last_command(service, "layerView").at("action") == Json("detach"),
        "view.detach revokes the engine's context");
  check(code(host.call("view.place", Json{{"view", page}, {"screenRect", rect}})) == "unknown_view",
        "a detached view can't be placed");
  check(code(host.call("view.visible", Json{{"view", page}, {"visible", true}})) == "unknown_view",
        "or shown");
  check(ok(host.call("view.attach", Json{{"page", page},
                                         {"sink", "remote-layer"},
                                         {"screenRect", rect},
                                         {"visible", false}})) &&
            last_command(service, "layerView").at("visible") == Json(false),
        "a view can attach hidden");
  host.call("tabs.close", Json{{"page", page}});

  // An offscreen tab has no remote-layer view.
  const int plain = page_of(host.result("tabs.open"));
  check(code(host.call("view.attach",
                       Json{{"page", plain}, {"sink", "remote-layer"}, {"screenRect", rect}})) ==
            "unsupported",
        "an offscreen tab has no remote-layer view");
  check(code(host.call("view.place", Json{{"view", plain}, {"screenRect", rect}})) != "",
        "nor a place");
  host.call("tabs.close", Json{{"page", plain}});
}
#endif

void views_and_input(Service& service) {
  const std::string owner = "viewing";
  Client host(service, Client::host(owner));
  const int page = page_of(host.result("tabs.open"));
#ifdef __APPLE__
  const Json sink{{"kind", "mach-bootstrap"}, {"name", "com.example.view.1"}};
  const auto attached = host.result("view.attach", Json{{"page", page}, {"sink", sink}});
  check(attached.at("view").as_int() == page && attached.at("engine").at("pid").as_int() > 0,
        "view.attach answers");
  check(code(host.call("view.attach", Json{{"page", page}, {"sink", sink}})) == "view_busy",
        "a second view is view_busy");
  check(ok(host.call("view.attach", Json{{"page", page}, {"sink", sink}, {"replace", true}})),
        "replace moves the view");
  check(ok(host.call("view.detach", Json{{"view", page}})), "view.detach answers");
  check(ok(host.call("view.attach", Json{{"page", page}, {"sink", sink}})),
        "a detached tab attaches again");
  check(code(host.call("view.attach", Json{{"page", page}, {"sink", Json{{"kind", "dmabuf"}}}})) ==
            "unsupported",
        "an unknown sink is unsupported");
#endif
  check(host.result("view.resize", Json{{"view", page}, {"width", 900}, {"height", 700}})
                .at("width") == Json(900),
        "view.resize answers");

  check(ok(host.call("input.pointer",
                     Json{{"view", page}, {"action", "move"}, {"x", 10.5}, {"y", 20}})) &&
            control(tab_of(host, page)) == "unclaimed",
        "a pointer move does not take the tab");
  check(ok(host.call("input.pointer",
                     Json{{"view", page}, {"action", "move"}, {"x", -12.5}, {"y", -3}})) &&
            last_command(service, "input").at("x") == Json(-12.5) &&
            last_command(service, "input").at("y").as_double() == -3,
        "a drag that leaves the view at its left or top keeps its position");
  check(ok(host.call("input.wheel",
                     Json{{"view", page}, {"x", 5}, {"y", 5}, {"deltaX", 0}, {"deltaY", 30}})) &&
            control(tab_of(host, page)) == "unclaimed",
        "a wheel does not take the tab");
  check(ok(host.call(
            "input.pointer",
            Json{{"view", page}, {"action", "down"}, {"x", 30}, {"y", 40}, {"button", "left"}})) &&
            control(tab_of(host, page)) == "human",
        "a press takes the tab");
  bool moved_then_pressed = false;
  const auto commands = service.commands();
  for (std::size_t i = 0; i + 1 < commands.size(); ++i)
    if (commands[i].at("command") == Json("input") && commands[i].at("action") == Json("move") &&
        commands[i].at("x") == Json(30.0) && commands[i + 1].at("action") == Json("down"))
      moved_then_pressed = true;
  check(moved_then_pressed, "a press at a position moves there first");
  host.call("input.pointer", Json{{"view", page}, {"action", "up"}, {"button", "left"}});
  host.call("tabs.release", Json{{"page", page}});
  check(ok(host.call("input.key", Json{{"view", page}, {"action", "down"}, {"key", "Enter"}})) &&
            control(tab_of(host, page)) == "human",
        "a key takes the tab");
  host.call("tabs.release", Json{{"page", page}});
  check(ok(host.call("input.text", Json{{"view", page}, {"text", "héllo"}})) &&
            control(tab_of(host, page)) == "human",
        "text takes the tab");
  check(code(host.call("input.pointer", Json{{"view", page}, {"action", "fling"}})) ==
            "invalid_input",
        "an unknown pointer action is invalid_input");
  check(code(host.call("input.key", Json{{"view", 9999}, {"action", "down"}, {"key", "a"}})) ==
            "unknown_page",
        "input on a view that does not exist is unknown");

  const auto inline_shot = host.result("view.screenshot", Json{{"page", page}});
  check(inline_shot.at("base64") == Json("iVBORw0KGgo=") &&
            inline_shot.at("mimeType") == Json("image/png"),
        "an inline screenshot is base64 PNG");
  char scratch[] = "/tmp/sc-shot-XXXXXX";
  require(::mkdtemp(scratch) != nullptr, "scratch directory");
  const std::string path = std::string(scratch) + "/shot.png";
  const auto filed =
      host.result("view.screenshot", Json{{"page", page}, {"to", Json{{"file", path}}}});
  std::ifstream in(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  check(filed.at("path") == Json(path) && bytes == std::string("\x89PNG\r\n\x1a\n", 8),
        "a screenshot to a file writes the PNG");
  std::filesystem::remove_all(scratch);
  check(code(host.call("view.screenshot",
                       Json{{"page", page}, {"to", Json{{"file", "relative.png"}}}})) ==
            "invalid_request",
        "a screenshot file is an absolute path");
  check(tab_of(host, page).is_object(), "screenshots leave the tab open");
  host.call("tabs.close", Json{{"page", page}});
}

// Reads one owner's events from a cursor, keeping what it has seen.
class Reader {
 public:
  Reader(const Service& service, const std::string& owner) : client_(service, Client::host(owner)) {
    cursor_ =
        client_.result("events.next", Json{{"cursor", 0}, {"timeoutMs", 0}}).at("cursor").as_int();
  }
  // The first event, from now on, that |match| accepts; null after |timeout|.
  Json wait_for(const std::function<bool(const Json&)>& match, Clock::duration timeout = 5s) {
    const auto deadline = Clock::now() + timeout;
    for (;;) {
      for (; next_ < seen_.size(); ++next_)
        if (match(seen_[next_])) return seen_[next_++];
      const auto left =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
      if (left <= 0) return Json{};
      const auto reply = client_.result(
          "events.next",
          Json{{"cursor", cursor_}, {"timeoutMs", std::min<std::int64_t>(left, 1000)}});
      cursor_ = reply.at("cursor").as_int();
      for (const auto& event : reply.at("events").as_array()) seen_.push_back(event);
    }
  }
  const std::vector<Json>& seen() const { return seen_; }

 private:
  Client client_;
  std::int64_t cursor_ = 0;
  std::vector<Json> seen_;
  std::size_t next_ = 0;
};

bool is(const Json& event, const char* type) { return event.at("type") == Json(type); }
std::vector<Json> commands_named(const Service& service, const std::string& name) {
  std::vector<Json> out;
  for (const auto& command : service.commands())
    if (command.at("command") == Json(name)) out.push_back(command);
  return out;
}

// Input as notifications and batches, wheel phases, zoom, find in page and
// native menus.
void native_input(Service& service) {
  const std::string owner = "streaming";
  Client host(service, Client::host(owner));
  std::set<std::string> capabilities;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    capabilities.insert(name.as_string());
  check(capabilities.contains("input.notify") && capabilities.contains("input.batch") &&
            capabilities.contains("input.wheel.phase") && capabilities.contains("view.zoom") &&
            capabilities.contains("find") && capabilities.contains("view.menus"),
        "hello lists input.notify, input.batch, input.wheel.phase, view.zoom, find, view.menus");
  Reader reader(service, owner);
  const int page = page_of(host.result("tabs.open"));

  // The display a view is on.
  check(capabilities.contains("view.screen") && capabilities.contains("tab.popup"),
        "hello lists view.screen and tab.popup");
  const Json display{{"x", -1440}, {"y", 0}, {"width", 1440}, {"height", 900}};
  host.result("view.screen",
              Json{{"view", page},
                   {"screen", display},
                   {"available", Json{{"x", -1440}, {"y", 25}, {"width", 1440}, {"height", 800}}},
                   {"position", Json{{"x", -1200.4}, {"y", 110}}}});
  const auto told = last_command(service, "screen");
  check(told.at("screen") == display && told.at("available").at("height") == Json(800) &&
            told.at("position").at("x") == Json(-1200) && told.at("pageId") == Json(page),
        "view.screen gives the engine the display, its free part and the view's place on it");
  host.result("view.screen", Json{{"view", page}, {"screen", Json{}}});
  check(!last_command(service, "screen").contains("screen"), "a null screen takes it back");
  const auto refused = [&](Json params) {
    params["view"] = page;
    return code(host.call("view.screen", params)) == "invalid_input";
  };
  check(refused(Json::object{}) && refused(Json{{"screen", "big"}}) &&
            refused(Json{{"screen", Json{{"x", 0}, {"y", 0}, {"width", 0}, {"height", 9}}}}),
        "a screen without sides is invalid");
  host.result("view.screen", Json{{"view", page}, {"screen", display}});
  host.result("view.detach", Json{{"view", page}});
  check(!last_command(service, "screen").contains("screen"), "detaching takes it back too");
  const auto on_view = [page](const char* type) {
    return [page, type](const Json& event) {
      return is(event, type) && event.contains("view") && event.at("view") == Json(page);
    };
  };
  const auto inputs = [&] {
    std::vector<Json> out;
    for (const auto& command : commands_named(service, "input"))
      if (command.at("pageId") == Json(page)) out.push_back(command);
    return out;
  };

  // Notifications: no id, no reply; a later request sees them all.
  for (int x = 1; x <= 3; ++x)
    host.raw().send(Json{{"v", 1},
                         {"op", "input.pointer"},
                         {"params", Json{{"view", page}, {"action", "move"}, {"x", x}, {"y", 7}}}});
  host.raw().send(Json{{"v", 1},
                       {"op", "input.key"},
                       {"params", Json{{"view", page}, {"action", "down"}, {"key", "Fail"}}}});
  host.raw().send(Json{
      {"v", 1}, {"op", "input.pointer"}, {"params", Json{{"view", page}, {"action", "fling"}}}});
  check(ok(host.call("tabs.list")), "a request after notifications gets its own reply");
  auto sent = inputs();
  check(sent.size() == 4 && sent[0].at("x") == Json(1.0) && sent[2].at("x") == Json(3.0) &&
            sent[0].at("backend") == Json("cef") && sent[3].at("key") == Json("Fail"),
        "notifications reach the engine in order, pointer through CEF's own input");
  const auto failed = reader.wait_for([&](const Json& event) {
    return on_view("input.failed")(event) && event.at("op") == Json("input.key");
  });
  check(failed.is_object() && failed.at("message").as_string().find("Fail") != std::string::npos,
        "a notification the engine refuses is input.failed");
  // Refused before it reached the engine, so it came first.
  Json invalid;
  for (const auto& event : reader.seen())
    if (on_view("input.failed")(event) && event.contains("code") &&
        event.at("code") == Json("invalid_input"))
      invalid = event;
  check(invalid.is_object() && invalid.at("op") == Json("input.pointer"),
        "an invalid notification is input.failed with its code");
  check(control(tab_of(host, page)) == "human", "a notified key down takes the tab");
  host.call("tabs.release", Json{{"page", page}});

  // A batch: in order, one reply.
  const auto before = inputs().size();
  const auto batch = host.call(
      "input.batch",
      Json{{"view", page},
           {"events",
            Json::array{Json{{"op", "input.pointer"},
                             {"action", "down"},
                             {"x", 5},
                             {"y", 6},
                             {"button", "left"}},
                        Json{{"op", "input.pointer"}, {"action", "up"}, {"button", "left"}},
                        Json{{"op", "input.key"}, {"action", "down"}, {"key", "a"}},
                        Json{{"op", "input.text"}, {"text", "b"}}}}});
  sent = inputs();
  check(ok(batch) && batch.at("result").at("count") == Json(4) && sent.size() == before + 5 &&
            sent[before].at("action") == Json("move") &&
            sent[before + 1].at("action") == Json("down") &&
            sent[before + 2].at("action") == Json("up") &&
            sent[before + 3].at("key") == Json("a") &&
            sent[before + 4].at("action") == Json("insertText"),
        "input.batch sends its events in order and answers once");
  check(code(host.call(
            "input.batch",
            Json{{"view", page},
                 {"events", Json::array{Json{{"op", "input.text"}, {"text", "c"}},
                                        Json{{"op", "input.pointer"}, {"action", "fling"}}}}})) ==
                "invalid_input" &&
            inputs().size() == before + 5,
        "a batch with an invalid event sends none of it");
  check(code(host.call(
            "input.batch",
            Json{{"view", page},
                 {"events",
                  Json::array{Json{{"op", "input.key"}, {"action", "down"}, {"key", "Fail"}}}}})) ==
            "failed",
        "a batch whose event the engine refuses fails");
  check(code(host.call("input.batch", Json{{"view", page}, {"events", Json::array{}}})) ==
            "invalid_input",
        "an empty batch is invalid_input");
  host.call("tabs.release", Json{{"page", page}});

  // Wheel phases.
  check(ok(host.call("input.wheel", Json{{"view", page},
                                         {"deltaX", 0},
                                         {"deltaY", 2.5},
                                         {"precise", true},
                                         {"phase", "began"}})),
        "a precise wheel with a phase answers");
  const auto wheel = inputs().back();
  check(wheel.at("action") == Json("wheel") && wheel.at("precise") == Json(true) &&
            wheel.at("phase") == Json("began") && wheel.at("deltaY") == Json(2.5),
        "the wheel's precision and phase reach the engine");
  check(ok(host.call("input.wheel", Json{{"view", page},
                                         {"deltaX", 0},
                                         {"deltaY", 9},
                                         {"precise", true},
                                         {"momentum", "changed"}})) &&
            inputs().back().at("momentum") == Json("changed"),
        "a momentum wheel reaches the engine");
  check(
      code(host.call("input.wheel",
                     Json{{"view", page}, {"deltaX", 0}, {"deltaY", 1}, {"phase", "spinning"}})) ==
          "invalid_input",
      "an unknown wheel phase is invalid_input");

  // A pointer leaving the view, and the modifier keys held on pointer and
  // wheel events.
  check(capabilities.contains("input.pointer.leave") && capabilities.contains("input.modifiers"),
        "hello lists input.pointer.leave and input.modifiers");
  check(ok(host.call("input.pointer", Json{{"view", page}, {"action", "leave"}})) &&
            inputs().back().at("action") == Json("leave") && !inputs().back().contains("x"),
        "a pointer leave reaches the engine where the pointer last was");
  check(ok(host.call("input.pointer", Json{{"view", page},
                                           {"action", "down"},
                                           {"x", 5},
                                           {"y", 6},
                                           {"modifiers", Json::array{"Meta", "Shift"}}})) &&
            inputs().back().at("action") == Json("down") &&
            inputs().back().at("modifiers") == Json(12),
        "a press's modifiers reach the engine as DevTools' bits");
  check(ok(host.call("input.pointer", Json{{"view", page},
                                           {"action", "up"},
                                           {"x", 5},
                                           {"y", 6},
                                           {"modifiers", Json::array{}}})) &&
            inputs().back().at("modifiers") == Json(0),
        "no modifiers held is said too, so a lost key-up is let go");
  check(ok(host.call("input.wheel", Json{{"view", page},
                                         {"deltaX", 0},
                                         {"deltaY", 3},
                                         {"modifiers", Json::array{"Control"}}})) &&
            inputs().back().at("modifiers") == Json(2),
        "a wheel's modifiers reach the engine");
  check(code(host.call("input.pointer", Json{{"view", page},
                                             {"action", "move"},
                                             {"x", 1},
                                             {"y", 1},
                                             {"modifiers", Json::array{"Hyper"}}})) ==
            "invalid_input",
        "an unknown modifier is invalid_input");
  host.call("tabs.release", Json{{"page", page}});

  // Zoom.
  check(
      host.result("view.zoom", Json{{"view", page}, {"command", "in"}}).at("factor").as_double() ==
          1.1,
      "zooming in takes Chrome's next step");
  check(host.result("view.zoom", Json{{"view", page}, {"factor", 1.5}}).at("factor").as_double() ==
            1.5,
        "a factor sets the zoom");
  check(host.result("view.zoom", Json{{"view", page}}).at("factor").as_double() == 1.5,
        "view.zoom with neither reads the zoom");
  check(host.result("view.zoom", Json{{"view", page}, {"command", "reset"}})
                .at("factor")
                .as_double() == 1,
        "reset goes back to 100%");
  check(code(host.call("view.zoom", Json{{"view", page}, {"factor", 9}})) == "invalid_input" &&
            code(host.call("view.zoom", Json{{"view", page}, {"command", "in"}, {"factor", 2}})) ==
                "invalid_input" &&
            code(host.call("view.zoom", Json{{"view", page}, {"command", "sideways"}})) ==
                "invalid_input",
        "a zoom out of range or ambiguous is invalid_input");

  // Find.
  check(ok(host.call("find.start", Json{{"view", page}, {"text", "needle"}})),
        "find.start answers");
  auto found = reader.wait_for(on_view("view.find"));
  check(found.is_object() && found.at("text") == Json("needle") && found.at("matches") == Json(3) &&
            found.at("active") == Json(1) && found.at("final") == Json(true) &&
            found.at("rect").as_array().size() == 4,
        "matches come as view.find");
  check(ok(host.call("find.next", Json{{"view", page}})), "find.next answers");
  found = reader.wait_for(on_view("view.find"));
  check(found.is_object() && found.at("active") == Json(2), "find.next moves to the next match");
  check(ok(host.call("find.previous", Json{{"view", page}})) &&
            reader.wait_for(on_view("view.find")).at("active") == Json(1),
        "find.previous moves back");
  check(ok(host.call("find.stop", Json{{"view", page}, {"clear", true}})) &&
            commands_named(service, "host").back().at("clear") == Json(true),
        "find.stop answers and can clear the selection");
  check(code(host.call("find.next", Json{{"view", page}})) == "failed",
        "find.next with nothing being found fails");
  check(code(host.call("find.start", Json{{"view", page}, {"text", ""}})) == "invalid_input",
        "find.start without text is invalid_input");

#ifdef __APPLE__
  // Menus: a view that takes them gets the page's menus as events.
  const Json sink{{"kind", "mach-bootstrap"}, {"name", "com.example.view.menus"}};
  const auto attached =
      host.result("view.attach", Json{{"page", page}, {"sink", sink}, {"menus", true}});
  check(attached.at("menus") == Json(true) &&
            commands_named(service, "host").back().at("action") == Json("menus") &&
            commands_named(service, "host").back().at("enabled") == Json(true),
        "view.attach with menus turns them on");
  check(ok(host.call(
            "input.pointer",
            Json{{"view", page}, {"action", "down"}, {"x", 30}, {"y", 40}, {"button", "right"}})),
        "a right press answers");
  const auto menu = reader.wait_for(on_view("view.menu"));
  check(menu.is_object() && menu.at("state") == Json("opened") &&
            menu.at("kind") == Json("context") && menu.at("items").as_array().size() == 1 &&
            menu.at("items").as_array()[0].at("label") == Json("Back"),
        "a context menu comes as view.menu with its items");
  check(ok(host.call("menu.answer",
                     Json{{"view", page}, {"menu", menu.at("menu")}, {"item", 100}})) &&
            commands_named(service, "host").back().at("item") == Json(100),
        "menu.answer sends the chosen item");
  check(code(host.call("menu.answer", Json{{"view", page}, {"menu", menu.at("menu")}})) ==
            "menu_closed",
        "answering a closed menu is menu_closed");
  check(code(host.call("menu.answer", Json{{"view", page}, {"menu", "x"}})) == "invalid_input",
        "a menu is named by its integer id");
  host.call("input.pointer", Json{{"view", page}, {"action", "up"}, {"button", "right"}});
  check(ok(host.call("view.detach", Json{{"view", page}})) &&
            commands_named(service, "host").back().at("enabled") == Json(false),
        "view.detach turns menus off");
  check(code(host.call("view.attach", Json{{"page", page}, {"sink", sink}, {"menus", 1}})) ==
            "invalid_input",
        "menus is a boolean");
#endif
}

// Host events: loading, titles, stop, cursor, IME and edit commands, dialogs as
// prompts, popups with their opener, and protocol 0 unchanged.
void host_events(Service& service) {
  const std::string owner = "hosting";
  Client host(service, Client::host(owner));
  std::set<std::string> capabilities;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    capabilities.insert(name.as_string());
  check(capabilities.contains("tabs.stop") && capabilities.contains("tab.loading") &&
            capabilities.contains("tab.title") && capabilities.contains("view.cursor") &&
            capabilities.contains("input.ime") && capabilities.contains("input.edit") &&
            capabilities.contains("prompts"),
        "with host events, hello lists them");
  Reader reader(service, owner);

  // Loading state and title.
  const int page = page_of(host.result("tabs.open", Json{{"url", "https://host.test/"}}));
  const auto on_page = [page](const char* type) {
    return [page, type](const Json& event) {
      return is(event, type) &&
             ((event.contains("page") && event.at("page") == Json(page)) ||
              (event.contains("view") && event.at("view") == Json(page)) ||
              (event.contains("tab") && event.at("tab").at("page") == Json(page)));
    };
  };
  const auto started = reader.wait_for([&](const Json& event) {
    return on_page("tab.loading")(event) && event.at("loading") == Json(true);
  });
  check(started.is_object() && started.at("progress").as_double() == 0,
        "a load start is tab.loading");
  bool tab_first = false;
  for (const auto& event : reader.seen()) {
    if (on_page("tab.changed")(event)) {
      tab_first = true;
      break;
    }
    if (on_page("tab.loading")(event)) break;
  }
  check(tab_first, "a new tab's tab.changed comes before its loading events");
  const auto progress = reader.wait_for([&](const Json& event) {
    return on_page("tab.loading")(event) && event.at("progress").as_double() == 0.5;
  });
  check(progress.is_object() && progress.at("loading") == Json(true),
        "progress is tab.loading with the progress");
  const auto title = reader.wait_for(on_page("tab.title"));
  check(title.is_object() && title.at("title") == Json("Title of https://host.test/"),
        "a title change is tab.title");
  const auto stopped = reader.wait_for([&](const Json& event) {
    return on_page("tab.loading")(event) && event.at("loading") == Json(false);
  });
  check(stopped.is_object() && stopped.at("canGoBack") == Json(true) &&
            stopped.at("progress").as_double() == 1,
        "a finished load is tab.loading with history");
  const auto listed = tab_of(host, page);
  check(listed.at("loading") == Json(false) && listed.at("canGoBack") == Json(true) &&
            listed.at("canGoForward") == Json(false),
        "tabs.list carries loading and history");

  // Stop.
  check(ok(host.call("tabs.stop", Json{{"page", page}})) && control(tab_of(host, page)) == "human",
        "tabs.stop answers and, as navigating, takes the tab");
  check(!commands_named(service, "host").empty() &&
            commands_named(service, "host").back().at("action") == Json("stop"),
        "tabs.stop reaches the engine");
  host.call("tabs.release", Json{{"page", page}});

  // IME and edit commands.
  check(ok(host.call("input.ime.cancel", Json{{"view", page}})) &&
            control(tab_of(host, page)) == "unclaimed",
        "cancelling a composition does not take the tab");
  check(ok(host.call("input.ime.set",
                     Json{{"view", page}, {"text", "かな"}, {"selection", Json::array{1, 2}}})) &&
            control(tab_of(host, page)) == "human",
        "setting a composition takes the tab");
  const auto set = commands_named(service, "host").back();
  check(set.at("action") == Json("ime") && set.at("op") == Json("set") &&
            set.at("text") == Json("かな") && set.at("selection") == Json(Json::array{1, 2}) &&
            !set.contains("replacement"),
        "input.ime.set reaches the engine");
  check(ok(host.call("input.ime.commit",
                     Json{{"view", page}, {"text", "仮名"}, {"replacement", Json::array{0, 2}}})),
        "input.ime.commit answers");
  const auto commit = commands_named(service, "host").back();
  check(commit.at("op") == Json("commit") && commit.at("replacement") == Json(Json::array{0, 2}) &&
            !commit.contains("selection"),
        "input.ime.commit reaches the engine");
  check(code(host.call("input.ime.set",
                       Json{{"view", page}, {"text", "x"}, {"selection", Json::array{2, 1}}})) ==
            "invalid_input",
        "a backwards range is invalid_input");
  check(code(host.call("input.ime.commit", Json{{"view", page}})) == "invalid_input",
        "a commit has text");
  host.call("tabs.release", Json{{"page", page}});
  check(ok(host.call("input.edit", Json{{"view", page}, {"command", "copy"}})) &&
            control(tab_of(host, page)) == "unclaimed",
        "copy does not take the tab");
  check(ok(host.call("input.edit", Json{{"view", page}, {"command", "paste"}})) &&
            control(tab_of(host, page)) == "human",
        "paste takes the tab");
  check(commands_named(service, "host").back().at("edit") == Json("paste"),
        "input.edit reaches the engine");
  check(
      code(host.call("input.edit", Json{{"view", page}, {"command", "format"}})) == "invalid_input",
      "an unknown edit is invalid_input");
  host.call("tabs.release", Json{{"page", page}});

  // Cursor and IME placement, raised here through the fake engine. The
  // agent call claims the tab for the agent.
  const auto evaluate = [&](Client& client, int on, const std::string& expression) {
    return client.call(
        "agent.call",
        Json{{"page", on}, {"tool", "evaluate"}, {"arguments", Json{{"expression", expression}}}});
  };
  check(ok(evaluate(host, page, "cursor:pointer")), "raise a cursor change");
  const auto cursor = reader.wait_for(on_page("view.cursor"));
  check(cursor.is_object() && cursor.at("cursor") == Json("pointer"),
        "a cursor change is view.cursor");
  evaluate(host, page, "ime");
  const auto ime = reader.wait_for(on_page("view.ime"));
  check(ime.is_object() && ime.at("range") == Json(Json::array{0, 3}) &&
            ime.at("bounds") == Json(Json::array{Json(Json::array{10, 20, 30, 40})}),
        "a composition range is view.ime");

  // Dialogs: without a connection that answers prompts, the engine answers.
  check(commands_named(service, "dialog").empty(),
        "no dialogs are held while nobody answers prompts");
  const auto prompt_on = [](int on) {
    return [on](const Json& event) {
      return is(event, "prompt.opened") && event.at("prompt").at("page") == Json(on);
    };
  };
  evaluate(host, page, "dialog:alert:unseen");
  check(!reader.wait_for(prompt_on(page), 600ms).is_object(), "an unheld dialog is no prompt");

  auto prompting = std::make_unique<Client>(service, [&] {
    auto params = Client::host(owner);
    params["capabilities"] = Json::array{Json("prompts")};
    return params;
  }());
  require(ok(prompting->hello()), "a host that answers prompts says hello");
  check(eventually([&] {
          const auto held = commands_named(service, "dialog");
          return !held.empty() && held.back().at("action") == Json("subscribe") &&
                 held.back().at("enabled") == Json(true) && held.back().at("pageId") == Json(page);
        }),
        "a prompt host holds its owner's dialogs");
  Client agent(service, Client::agent(owner));
  require(ok(agent.hello()), "an agent of the owner says hello");

  evaluate(host, page, "dialog:confirm:Sure?");
  const auto opened = reader.wait_for(prompt_on(page));
  require(opened.is_object(), "a held dialog is prompt.opened");
  const auto& prompt = opened.at("prompt");
  const auto id = prompt.at("id").as_string();
  check(prompt.at("kind") == Json("dialog") && prompt.at("dialog") == Json("confirm") &&
            prompt.at("message") == Json("Sure?") && prompt.at("deadlineMs") == Json(30000) &&
            id.starts_with("dialog:"),
        "prompt.opened describes the dialog");
  check(control(tab_of(host, page)) == "agent", "the agent holds the tab that opened the dialog");
  check(code(agent.call("prompt.answer", Json{{"prompt", id}})) == "invalid_request",
        "an answer says accept");
  check(ok(agent.call("prompt.answer", Json{{"prompt", id}, {"accept", true}})),
        "the agent answers on a tab it holds");
  const auto answer = commands_named(service, "dialog").back();
  check(answer.at("action") == Json("answer") && answer.at("accept") == Json(true) &&
            answer.at("promptText") == Json(""),
        "the answer reaches the engine");
  const auto closed = reader.wait_for([&](const Json& event) {
    return is(event, "prompt.closed") && event.at("prompt") == Json(id);
  });
  check(closed.is_object() && closed.at("outcome") == Json("accepted") &&
            closed.at("page") == Json(page),
        "an answered dialog is prompt.closed, accepted");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"accept", false}})) == "prompt_gone",
        "a second answer is prompt_gone");
  check(code(host.call("prompt.answer", Json{{"prompt", "nope"}, {"accept", true}})) ==
            "unknown_prompt",
        "an unknown prompt is unknown_prompt");

  const auto next_prompt = [&] {
    const auto event = reader.wait_for([&](const Json& e) { return is(e, "prompt.opened"); });
    require(event.is_object(), "a dialog is prompt.opened");
    return event.at("prompt").at("id").as_string();
  };
  // The person holds the tab: the agent may not answer, the host may.
  evaluate(host, page, "dialog:prompt:Name?");
  const auto named = next_prompt();
  host.call("tabs.take", Json{{"page", page}});
  check(code(agent.call("prompt.answer", Json{{"prompt", named}, {"accept", true}})) == "forbidden",
        "an agent may not answer on a tab the person holds");
  {
    Client stranger(service, Client::host("someone-else"));
    check(code(stranger.call("prompt.answer", Json{{"prompt", named}, {"accept", true}})) ==
              "unknown_prompt",
          "another owner's prompt is unknown_prompt");
  }
  check(ok(host.call("prompt.answer", Json{{"prompt", named}, {"accept", true}})) &&
            control(tab_of(host, page)) == "human",
        "the host answers; answering does not change control");
  check(commands_named(service, "dialog").back().at("promptText") == Json("default"),
        "a prompt answered without text keeps its default");
  check(reader
            .wait_for([&](const Json& e) {
              return is(e, "prompt.closed") && e.at("prompt") == Json(named);
            })
            .is_object(),
        "the host's answer closes the prompt");
  host.call("tabs.release", Json{{"page", page}});

  // A host's navigation dismisses the page's held alert first, as closed:
  // the page is blocked in it and would not navigate.
  evaluate(host, page, "dialog:alert:soon gone");
  const auto reset = next_prompt();
  host.call("tabs.navigate", Json{{"page", page}, {"url", "https://host.test/next"}});
  const auto reset_closed = reader.wait_for(
      [&](const Json& e) { return is(e, "prompt.closed") && e.at("prompt") == Json(reset); });
  check(reset_closed.is_object() && reset_closed.at("outcome") == Json("closed"),
        "a navigation closes a held dialog");
  const auto dismissal = commands_named(service, "dialog").back();
  check(dismissal.at("action") == Json("answer") && dismissal.at("accept") == Json(false),
        "the session dismissed it before navigating");
  check(
      code(host.call("prompt.answer", Json{{"prompt", reset}, {"accept", true}})) == "prompt_gone",
      "a closed prompt is prompt_gone");
  host.call("tabs.release", Json{{"page", page}});
  // A beforeunload is left to the person; the engine's reset closes it here.
  evaluate(host, page, "dialog:beforeunload:Leave?");
  const auto leaving = next_prompt();
  const auto answers_before = commands_named(service, "dialog").size();
  host.call("tabs.navigate", Json{{"page", page}, {"url", "https://host.test/after"}});
  const auto left_closed = reader.wait_for(
      [&](const Json& e) { return is(e, "prompt.closed") && e.at("prompt") == Json(leaving); });
  check(left_closed.is_object() && left_closed.at("outcome") == Json("closed") &&
            commands_named(service, "dialog").size() == answers_before,
        "a beforeunload is not dismissed for the person; a reset closes it");
  host.call("tabs.release", Json{{"page", page}});

  // A popup has its opener, and its dialogs are held too.
  evaluate(host, page, "popup");
  const auto popup_event = reader.wait_for([&](const Json& e) {
    return is(e, "tab.changed") && e.at("tab").contains("opener") &&
           e.at("tab").at("opener") == Json(page);
  });
  require(popup_event.is_object(), "a popup is tab.changed with its opener");
  const int popup = page_of(popup_event.at("tab"));
  check(tab_of(host, popup).at("opener") == Json(page), "tabs.list carries a popup's opener");
  const Json asked{
      {"disposition", "popup"}, {"userGesture", true}, {"width", 420}, {"height", 300}};
  check(popup_event.at("tab").at("popup") == asked && tab_of(host, popup).at("popup") == asked &&
            !tab_of(host, page).contains("popup"),
        "and how its page asked for it, which other tabs don't have");
  check(eventually([&] {
          for (const auto& held : commands_named(service, "dialog"))
            if (held.at("pageId") == Json(popup) && held.at("enabled") == Json(true)) return true;
          return false;
        }),
        "a popup's dialogs are held while a prompt host is connected");

  // Protocol 0 keeps its tab fields.
  {
    Connection old(service.socket());
    const auto reply = old.call(Json{{"owner", owner}, {"tabs", Json{{"op", "list"}}}});
    bool plain = ok(reply);
    for (const auto& tab : plain ? reply.at("result").at("tabs").as_array() : Json::array{})
      plain = plain && !tab.contains("opener") && !tab.contains("popup") &&
              !tab.contains("loading") && !tab.contains("canGoBack") &&
              !tab.contains("canGoForward") && tab.contains("title");
    check(plain, "protocol 0 tabs carry only the fields they always had");
  }

  // The last prompt host leaves: what it held is dismissed, and dialogs go
  // back to default answers.
  evaluate(host, page, "dialog:confirm:left open");
  const auto left = next_prompt();
  prompting.reset();
  const auto dismissed = reader.wait_for(
      [&](const Json& e) { return is(e, "prompt.closed") && e.at("prompt") == Json(left); });
  check(dismissed.is_object() && dismissed.at("outcome") == Json("dismissed"),
        "a prompt host leaving dismisses its prompts");
  check(eventually([&] {
          const auto held = commands_named(service, "dialog");
          return !held.empty() && held.back().at("action") == Json("subscribe") &&
                 held.back().at("enabled") == Json(false);
        }),
        "with no prompt host, dialogs are answered by default again");
  host.call("tabs.close", Json{{"page", popup}});
  host.call("tabs.close", Json{{"page", page}});
}

// The engine commands named |name| sent for |page|.
std::vector<Json> page_commands(const Service& service, const std::string& name, int page) {
  std::vector<Json> out;
  for (const auto& command : service.commands())
    if (command.at("command") == Json(name) && command.contains("pageId") &&
        command.at("pageId") == Json(page))
      out.push_back(command);
  return out;
}

// A tab whose renderer died reports `crashed` and recovers by navigating,
// aimed where the navigation goes; every other call on it is page_crashed;
// the session, the engine and other tabs carry on. A failed main-frame load
// reports `loadError` and the failed URL until the next commit.
void crashes_and_load_errors(Service& service) {
  const std::string owner = "crashing";
  Client host(service, Client::host(owner));
  std::set<std::string> capabilities;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    capabilities.insert(name.as_string());
  check(capabilities.contains("crash") && capabilities.contains("loadError"),
        "with host events, hello lists crash and loadError");
  const auto engine_pid = host.hello().at("result").at("engine").at("pid");
  Reader reader(service, owner);
  const int page = page_of(host.result("tabs.open", Json{{"url", "https://crash.test/one"}}));
  const int other = page_of(host.result("tabs.open", Json{{"url", "https://other.test/a"}}));
  check(!tab_of(host, page).contains("crashed") && !tab_of(host, page).contains("loadError"),
        "a live tab that loaded has neither field");
  // The tab a matching tab.changed carries, or null.
  const auto changed = [&](const std::function<bool(const Json&)>& match) {
    const auto event = reader.wait_for([&](const Json& event) {
      return is(event, "tab.changed") && event.at("tab").at("page") == Json(page) &&
             match(event.at("tab"));
    });
    return event.is_object() ? event.at("tab") : Json{};
  };
  const auto crashed = [](const Json& tab) {
    return tab.is_object() && tab.contains("crashed") && tab.at("crashed") == Json(true);
  };
  const auto live = [](const Json& tab) { return tab.is_object() && !tab.contains("crashed"); };
  const auto evaluate = [&](const std::string& expression) {
    host.call("tabs.release", Json{{"page", page}});
    return host.call("agent.call", Json{{"page", page},
                                        {"tool", "evaluate"},
                                        {"arguments", Json{{"expression", expression}}}});
  };
  const auto crash = [&](const char* how) {
    evaluate(how);
    host.call("tabs.release", Json{{"page", page}});
  };
  const auto count = [&](const char* name) { return page_commands(service, name, page).size(); };
  const auto last_recovery = [&] {
    const auto all = page_commands(service, "recoverPage", page);
    return all.empty() ? Json{} : all.back();
  };
  const auto navigate = [&](Json params) {
    params["page"] = page;
    const auto reply = host.call("tabs.navigate", std::move(params));
    host.call("tabs.release", Json{{"page", page}});
    return reply;
  };
  // From event |from| on, no tab.changed may show the tab crashed again once
  // it has shown live: the recovery waits for the engine's own pagerecovered.
  const auto no_flicker = [&](std::size_t from, const std::string& name) {
    bool was_live = false, flickered = false;
    reader.wait_for([](const Json&) { return false; }, 300ms);
    for (std::size_t i = from; i < reader.seen().size(); ++i) {
      const auto& event = reader.seen()[i];
      if (!is(event, "tab.changed") || event.at("tab").at("page") != Json(page)) continue;
      if (live(event.at("tab")))
        was_live = true;
      else if (was_live)
        flickered = true;
    }
    check(!flickered && live(tab_of(host, page)), name);
  };

  // 1. A crash during a load: crashed, and the load ends.
  crash("crash:loading");
  const auto dead = changed(crashed);
  check(dead.is_object() && dead.at("loading") == Json(false),
        "a renderer crash is tab.changed with crashed:true and loading:false");
  check(reader
            .wait_for([&](const Json& event) {
              return is(event, "tab.loading") && event.at("page") == Json(page) &&
                     event.at("loading") == Json(false);
            })
            .is_object(),
        "a crash during a load ends it with tab.loading");
  check(crashed(tab_of(host, page)), "tabs.list shows the tab crashed");

  // 2. The session, the engine and the owner's other tabs carry on.
  check(ok(host.call("tabs.navigate", Json{{"page", other}, {"url", "https://other.test/b"}})) &&
            tab_of(host, other).at("url") == Json("https://other.test/b") &&
            live(tab_of(host, other)),
        "another tab still navigates while one is crashed");
  host.call("tabs.release", Json{{"page", other}});
  {
    Client again(service, Client::host(owner));
    check(ok(again.hello()) && again.hello().at("result").at("engine").at("pid") == engine_pid,
          "a new connection finds the same engine after a crash");
  }

  // 3. Calls on a crashed tab: page_crashed, and stop has nothing to stop.
  const auto shot = host.call("view.screenshot", Json{{"page", page}, {"format", "png"}});
  check(code(shot) == "page_crashed" &&
            shot.at("error").at("message").as_string().find("crashed") != std::string::npos,
        "a screenshot of a crashed tab is page_crashed, plainly", shot);
  const auto agent_call = evaluate("1+1");
  check(code(agent_call) == "page_crashed", "an agent call on a crashed tab is page_crashed",
        agent_call);
  const auto stops = page_commands(service, "host", page).size();
  check(ok(host.call("tabs.stop", Json{{"page", page}})) &&
            page_commands(service, "host", page).size() == stops,
        "tabs.stop on a crashed tab answers and sends the engine nothing");
  host.call("tabs.release", Json{{"page", page}});
  check(crashed(tab_of(host, page)), "the refused calls left the tab crashed");

  // 4. Reload: the recovery is the reload.
  const auto reloads = count("reload");
  reader.wait_for([](const Json&) { return false; }, 300ms);  // read what came before
  const auto before_reload = reader.seen().size();
  check(ok(navigate(Json{{"history", "reload"}})), "reloading a crashed tab answers");
  check(
      count("recoverPage") == 1 && count("reload") == reloads && !last_recovery().contains("url") &&
          !last_recovery().contains("history") && last_recovery().at("waitUntil") == Json("commit"),
      "reload recovers with a plain recoverPage at commit, and no second reload", last_recovery());
  no_flicker(before_reload,
             "the reloaded tab is live, and never crashed again after it showed live");

  // 5. A URL: the recovery goes there, without reloading the crashed page.
  crash("crash");
  check(changed(crashed).is_object(), "a second crash is reported");
  const auto frames = count("navigateFrame");
  check(ok(navigate(Json{{"url", "https://crash.test/two"}})), "navigating a crashed tab answers");
  check(last_recovery().at("url") == Json("https://crash.test/two") &&
            count("navigateFrame") == frames,
        "a URL recovers straight to that URL, with no separate navigation", last_recovery());
  check(eventually([&] {
          const auto tab = tab_of(host, page);
          return live(tab) && tab.at("url") == Json("https://crash.test/two");
        }),
        "the recovered tab is live at the new URL");

  // 6. Back and forward: the recovery goes that way.
  for (const char* way : {"back", "forward"}) {
    crash("crash");
    check(changed(crashed).is_object(), std::string("crashed before going ") + way);
    const auto history = count(std::string(way) == "back" ? "historyBack" : "historyForward");
    check(ok(navigate(Json{{"history", way}})), std::string("going ") + way + " answers");
    check(last_recovery().at("history") == Json(way) &&
              count(std::string(way) == "back" ? "historyBack" : "historyForward") == history &&
              live(tab_of(host, page)),
          std::string("going ") + way + " recovers that way, with no separate history command",
          last_recovery());
  }

  // 7. The engine refuses before its crash packet arrives.
  crash("crash:late");
  check(live(tab_of(host, page)), "a crash not reported yet leaves the tab live");
  const auto refused_first = count("navigateFrame");
  reader.wait_for([](const Json&) { return false; }, 300ms);
  const auto before_late = reader.seen().size();
  check(ok(navigate(Json{{"url", "https://crash.test/three"}})),
        "a refusal for a dead renderer recovers the tab");
  check(count("navigateFrame") == refused_first + 1 &&
            last_recovery().at("url") == Json("https://crash.test/three"),
        "the refused navigation is retried as an aimed recovery");
  no_flicker(before_late,
             "the late crash's own packet does not show the recovered tab crashed again");
  check(tab_of(host, page).at("url") == Json("https://crash.test/three"),
        "the late-crash recovery reached the URL");

  // 8. Two navigations race on a crashed tab: both answer, the second runs
  //    its own command once the first has recovered the tab.
  crash("crash");
  check(changed(crashed).is_object(), "crashed before the race");
  Json first, second;
  {
    Client racer(service, Client::host(owner));
    std::thread other_side([&] {
      first = racer.call("tabs.navigate", Json{{"page", page}, {"url", "https://crash.test/r1"}});
    });
    second = host.call("tabs.navigate", Json{{"page", page}, {"url", "https://crash.test/r2"}});
    other_side.join();
  }
  host.call("tabs.release", Json{{"page", page}});
  check(ok(first) && ok(second) && live(tab_of(host, page)),
        "racing navigations on a crashed tab both answer and leave it live",
        Json{{"first", first}, {"second", second}});

  // 9. Recoveries that fail leave the tab crashed, with a plain message, and
  //    the next navigation recovers it.
  crash("crash");
  check(changed(crashed).is_object(), "crashed before failed recoveries");
  const auto again = navigate(Json{{"url", "https://crash-on-load.test/"}});
  check(code(again) == "navigation_failed" &&
            again.at("error").at("message") ==
                Json("The page crashed again while the tab was recovering"),
        "a recovery whose page crashes again is navigation_failed, plainly", again);
  check(crashed(tab_of(host, page)), "a recovery that crashed leaves the tab crashed");
  const auto blocked = navigate(Json{{"url", "https://norecover.test/"}});
  check(code(blocked) == "navigation_failed" &&
            blocked.at("error").at("message").as_string().starts_with(
                "The crashed page could not be recovered: "),
        "a recovery the engine refuses is navigation_failed with its reason", blocked);
  const auto unreachable = navigate(Json{{"url", "https://unresolved.test/crashed"}});
  check(code(unreachable) == "navigation_failed",
        "a recovery whose load fails is navigation_failed", unreachable);
  check(eventually([&] {
          const auto tab = tab_of(host, page);
          return crashed(tab) && tab.contains("loadError") &&
                 tab.at("loadError").at("url") == Json("https://unresolved.test/crashed");
        }),
        "a recovery whose load failed leaves crashed and its loadError", tab_of(host, page));
  check(ok(navigate(Json{{"url", "https://crash.test/back"}})) && eventually([&] {
          const auto tab = tab_of(host, page);
          return live(tab) && !tab.contains("loadError") &&
                 tab.at("url") == Json("https://crash.test/back");
        }),
        "after failed recoveries, the next navigation recovers the tab");

  // 10. An agent's navigation recovers the tab too, with its own load state.
  for (const auto& [tool, arguments, expect] : std::vector<std::tuple<std::string, Json, Json>>{
           {"navigate",
            Json{{"url", "https://crash.test/agent"}, {"waitUntil", "domcontentloaded"}},
            Json{{"url", "https://crash.test/agent"}, {"waitUntil", "domcontentloaded"}}},
           {"history", Json{{"action", "back"}}, Json{{"history", "back"}, {"waitUntil", "load"}}},
           {"history", Json{{"action", "reload"}}, Json{{"waitUntil", "load"}}}}) {
    crash("crash");
    check(changed(crashed).is_object(), "crashed before the agent's " + tool);
    const auto recoveries = count("recoverPage");
    const auto reply =
        host.call("agent.call", Json{{"page", page}, {"tool", tool}, {"arguments", arguments}});
    bool matches = count("recoverPage") == recoveries + 1;
    for (const auto& [key, value] : expect.as_object())
      matches = matches && last_recovery().contains(key) && last_recovery().at(key) == value;
    if (!expect.contains("url")) matches = matches && !last_recovery().contains("url");
    if (!expect.contains("history")) matches = matches && !last_recovery().contains("history");
    check(ok(reply) && matches && live(tab_of(host, page)),
          "an agent's " + tool + " " + arguments.dump() + " recovers the crashed tab",
          Json{{"reply", reply}, {"recovery", last_recovery()}});
    host.call("tabs.release", Json{{"page", page}});
  }
  crash("crash:late");
  const auto agent_late =
      host.call("agent.call", Json{{"page", page},
                                   {"tool", "navigate"},
                                   {"arguments", Json{{"url", "https://crash.test/al"}}}});
  check(ok(agent_late) && last_recovery().at("url") == Json("https://crash.test/al") &&
            live(tab_of(host, page)),
        "an agent's navigation refused for a dead renderer recovers the tab", agent_late);
  host.call("tabs.release", Json{{"page", page}});

  // 11. A failed load: loadError and the failed URL, until the next commit.
  const auto failed = navigate(Json{{"url", "https://unresolved.test/"}});
  check(code(failed) == "navigation_failed", "a failed load's navigate is navigation_failed");
  const auto erred = changed([](const Json& tab) { return tab.contains("loadError"); });
  check(erred.is_object() &&
            erred.at("loadError") == Json{{"code", -105},
                                          {"name", "ERR_NAME_NOT_RESOLVED"},
                                          {"url", "https://unresolved.test/"}} &&
            erred.at("url") == Json("https://unresolved.test/"),
        "a failed main-frame load is tab.changed with loadError {code, name, url} at that URL",
        erred);
  check(tab_of(host, page).contains("loadError"), "tabs.list keeps the load error");
  host.call("tabs.take", Json{{"page", page}});
  host.call("tabs.release", Json{{"page", page}});
  check(tab_of(host, page).contains("loadError"), "taking and releasing the tab keeps it");
  check(ok(navigate(Json{{"url", "https://crash.test/four"}})), "navigating away answers");
  check(changed([](const Json& tab) { return !tab.contains("loadError"); }).is_object() &&
            !tab_of(host, page).contains("loadError"),
        "the next commit clears loadError");

  // 12. Load errors with missing fields, and packets for no tab.
  evaluate("loaderror:bare");
  const auto bare = changed([](const Json& tab) { return tab.contains("loadError"); });
  check(bare.is_object() && bare.at("loadError").at("code") == Json(-999) &&
            bare.at("loadError").at("name") == Json("-999") &&
            bare.at("loadError").at("url") == Json("") &&
            bare.at("url") == Json("https://crash.test/four"),
        "an unnamed code is named by its number, and no URL leaves the tab's", bare);
  host.call("tabs.release", Json{{"page", page}});
  evaluate("loaderror:empty");
  const auto empty = changed([](const Json& tab) {
    return tab.contains("loadError") && tab.at("loadError").at("code") == Json(-2);
  });
  check(empty.is_object() && empty.at("loadError").at("name") == Json("-2"),
        "a loaderror with no fields is net::ERR_FAILED (-2)", empty);
  host.call("tabs.release", Json{{"page", page}});
  evaluate("stray");
  host.call("tabs.release", Json{{"page", page}});
  check(ok(host.call("session.status")) && live(tab_of(host, page)) && live(tab_of(host, other)),
        "crash, recovery and load-error packets for no tab change nothing");

  // 13. A failed load, then a crash and its recovery elsewhere: the recovery
  //     clears both.
  navigate(Json{{"url", "https://unresolved.test/again"}});
  check(eventually([&] { return tab_of(host, page).contains("loadError"); }),
        "a second failed load reports loadError");
  crash("crash");
  check(changed(crashed).is_object(), "a crash after a failed load is reported");
  // (Reloading would load the failed URL again; section 9 covers that.)
  check(ok(navigate(Json{{"url", "https://crash.test/six"}})) && eventually([&] {
          const auto tab = tab_of(host, page);
          return live(tab) && !tab.contains("loadError");
        }),
        "a recovery clears crashed and loadError", tab_of(host, page));

  // 14. A live tab's navigations send no recoverPage.
  const auto recovered = count("recoverPage");
  check(ok(navigate(Json{{"history", "reload"}})) &&
            ok(navigate(Json{{"url", "https://crash.test/five"}})) &&
            count("recoverPage") == recovered,
        "a live tab's reload and navigation send no recoverPage");

  // 15. Protocol 0 never sees the fields; a crashed tab closes.
  crash("crash");
  check(changed(crashed).is_object(), "crashed for protocol 0's check");
  {
    Connection old(service.socket());
    const auto reply = old.call(Json{{"owner", owner}, {"tabs", Json{{"op", "list"}}}});
    bool plain = ok(reply);
    for (const auto& tab : plain ? reply.at("result").at("tabs").as_array() : Json::array{})
      plain = plain && !tab.contains("crashed") && !tab.contains("loadError");
    check(plain, "protocol 0 tabs carry neither crashed nor loadError");
  }
  check(ok(host.call("tabs.close", Json{{"page", page}})) && !tab_of(host, page).is_object(),
        "a crashed tab closes");
  host.call("tabs.close", Json{{"page", other}});
}

// An engine from before load errors: no loadError in hello, and a crashed
// tab recovers by a reload before its navigation runs.
// The certificate a page was loaded with reaches its host as an event and an
// operation; a refused one comes with the load error, and only a loopback
// server's can be accepted, by a host, for the origin that showed it.
void certificates(Service& service) {
  const std::string owner = "certified";
  Client host(service, Client::host(owner));
  std::set<std::string> capabilities;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    capabilities.insert(name.as_string());
  check(capabilities.contains("tab.certificate") && capabilities.contains("certificate.accept"),
        "hello lists tab.certificate and certificate.accept");
  Reader reader(service, owner);
  const int page = page_of(host.result("tabs.open"));
  const auto read = [&] { return host.result("tabs.certificate", Json{{"page", page}}); };
  const auto navigate = [&](const std::string& url) {
    return host.call("tabs.navigate", Json{{"page", page}, {"url", url}});
  };
  check(read() ==
            Json{{"page", page}, {"origin", ""}, {"certificate", Json{}}, {"connection", Json{}}},
        "a new tab has no certificate", read());

  // The certificate the page was loaded with, by event and by operation.
  navigate("https://fake.test/certified");
  const auto event = reader.wait_for([&](const Json& event) {
    return is(event, "tab.certificate") && event.at("page") == Json(page);
  });
  check(event.is_object() && event.at("origin") == Json("https://fake.test") &&
            event.at("certificate").at("sha256") == Json("aa11") &&
            event.at("certificate").at("trusted") == Json(true) &&
            event.at("certificate").at("issuer").at("organization") == Json("Fake CA") &&
            event.at("connection") == Json{{"protocol", "TLS 1.3"}},
        "tab.certificate carries the page's certificate and connection", event);
  const auto shown = read();
  check(event.is_object() && shown.at("origin") == event.at("origin") &&
            shown.at("certificate") == event.at("certificate") &&
            shown.at("connection") == event.at("connection"),
        "tabs.certificate answers what the event said", shown);
  navigate("http://fake.test/plain");
  const auto none = reader.wait_for([&](const Json& event) {
    return is(event, "tab.certificate") && event.at("page") == Json(page) &&
           event.at("certificate") == Json{};
  });
  check(none.is_object() && none.at("origin") == Json("http://fake.test") &&
            none.at("connection") == Json{} && read().at("certificate") == Json{},
        "an http page has none, and the event says so", none);

  // A refused certificate comes with the load error, and nothing accepts it.
  const auto refused = [&](const std::string& url) {
    navigate(url);
    require(eventually([&] {
              const auto tab = tab_of(host, page);
              return tab.contains("loadError") && tab.at("loadError").at("url") == Json(url);
            }),
            "the refused certificate is a load error");
    return tab_of(host, page).at("loadError");
  };
  const auto accept = [&](const std::string& origin, const std::string& sha256) {
    return host.call("certificate.accept",
                     Json{{"page", page}, {"origin", origin}, {"sha256", sha256}});
  };
  const auto local = refused("https://localhost:3000/selfsigned");
  check(local.at("name") == Json("ERR_CERT_AUTHORITY_INVALID") &&
            local.at("origin") == Json("https://localhost:3000") &&
            local.at("certificate").at("sha256") == Json("bb22") &&
            local.at("certificate").at("trusted") == Json(false) &&
            local.at("acceptable") == Json(true),
        "a loopback refusal names the certificate and can be accepted", local);
  navigate("https://fake.test/plain");
  check(eventually([&] { return !tab_of(host, page).contains("loadError"); }) &&
            refused("https://localhost:3000/selfsigned") == local,
        "loading it again is refused again");
  check(code(accept("https://localhost:4000", "bb22")) == "not_acceptable" &&
            code(accept("https://localhost:3000", "cc33")) == "not_acceptable",
        "another origin or certificate than the refused one is not_acceptable");
  check(code(host.call("certificate.accept", Json{{"page", page}})) == "invalid_request",
        "an acceptance names its origin and certificate");
  {
    Client agent(service, Client::agent(owner));
    check(ok(agent.hello()) &&
              code(agent.call("certificate.accept", Json{{"page", page},
                                                         {"origin", "https://localhost:3000"},
                                                         {"sha256", "bb22"}})) == "forbidden" &&
              code(agent.call("tabs.certificate", Json{{"page", page}})) == "forbidden",
          "both are a host's operations, never an agent's");
  }
  check(accept("https://localhost:3000", "bb22").at("result") == Json{{"accepted", true}},
        "the host accepts the certificate it was shown");
  navigate("https://localhost:3000/selfsigned");
  check(eventually([&] {
          return !tab_of(host, page).contains("loadError") && read().at("certificate").is_object();
        }) &&
            read().at("certificate").at("trusted") == Json(false),
        "the page then loads, with a certificate that is still not trusted", read());
  refused("https://localhost:4000/selfsigned");
  const auto web = refused("https://web.test/selfsigned");
  check(web.at("acceptable") == Json(false) &&
            code(accept("https://web.test", "bb22")) == "not_acceptable",
        "any other host's certificate cannot be accepted", web);
  Client stranger(service, Client::host("stranger"));
  check(code(stranger.call("tabs.certificate", Json{{"page", page}})) == "unknown_page",
        "another owner's tab is unknown_page");
  host.call("tabs.close", Json{{"page", page}});
}
void sleeping(Service& service) {
  const std::string owner = "sleeper";
  Client host(service, Client::host(owner));
  bool offered = false;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    offered = offered || name == Json("tabs.sleep");
  check(offered, "hello lists tabs.sleep");
  Reader reader(service, owner);
  const int page = page_of(host.result("tabs.open", Json{{"url", "https://sleep.test/a"}}));
  const auto evaluate = [&](const std::string& expression) {
    const auto reply =
        host.call("agent.call", Json{{"page", page},
                                     {"tool", "evaluate"},
                                     {"arguments", Json{{"expression", expression}}}});
    require(ok(reply), "evaluate " + expression + ": " + reply.dump());
    host.call("tabs.release", Json{{"page", page}});
  };
  const auto sleep = [&] { return host.call("tabs.sleep", Json{{"page", page}}); };
  const auto asleep = [&] { return tab_of(host, page).at("sleeping") == Json(true); };
  const auto recoveries = [&] { return page_commands(service, "recoverPage", page); };
  const auto sleeps = [&] {
    std::size_t count = 0;
    for (const auto& command : page_commands(service, "host", page))
      count += command.at("action") == Json("sleep");
    return count;
  };
  require(eventually([&] { return tab_of(host, page).at("loading") == Json(false); }),
          "the page has loaded");
  auto tab = tab_of(host, page);
  check(tab.at("audible") == Json(false) && tab.at("capturing") == Json(false) &&
            tab.at("edited") == Json(false) && tab.at("sleeping") == Json(false),
        "a tab says what a sleep would lose, and that it is awake", tab);

  // 1. What the page says of itself is read by a listing.
  for (const std::string word : {"audible", "capturing", "edited"}) {
    evaluate("activity:" + word);
    tab = tab_of(host, page);
    check(tab.at(word) == Json(true), "tabs.list reads " + word + " from the page", tab);
    const auto refused = sleep();
    check(code(refused) == "busy" && refused.at("error").at("retryable") == Json(true) &&
              refused.at("error").at("message").as_string().find(word) != std::string::npos &&
              !asleep(),
          "a tab that is " + word + " stays awake, and the refusal says why", refused);
  }
  evaluate("activity:");
  tab = tab_of(host, page);
  check(tab.at("edited") == Json(false), "and is read again once it is over", tab);
  evaluate("typed");
  const auto typed = reader.wait_for([&](const Json& event) {
    return is(event, "tab.changed") && event.at("tab").at("page") == Json(page) &&
           event.at("tab").at("edited") == Json(true);
  });
  check(typed.is_object(), "typing is a tab.changed at once");
  check(code(sleep()) == "busy", "a tab that was typed in stays awake");
  evaluate("activity:");

  // 2. What the session knows by itself is not asked of the engine.
  const auto asked = sleeps();
  std::thread call([&] {
    Client agent(service, Client::host(owner));
    agent.call("agent.call", Json{{"page", page},
                                  {"tool", "evaluate"},
                                  {"arguments", Json{{"expression", "slow:700"}}}});
  });
  std::this_thread::sleep_for(200ms);
  check(code(sleep()) == "busy", "a tab an agent's call runs on stays awake");
  call.join();
  host.call("tabs.release", Json{{"page", page}});
  {
    auto hello = Client::host(owner);
    hello["capabilities"] = Json::array{Json("prompts")};
    Client prompting(service, std::move(hello));
    evaluate("dialog:confirm:Sure?");
    std::string prompt;
    const auto opened = reader.wait_for([&](const Json& event) {
      return is(event, "prompt.opened") && event.at("prompt").at("page") == Json(page);
    });
    if (opened.is_object()) prompt = opened.at("prompt").at("id").as_string();
    check(!prompt.empty() && code(sleep()) == "busy", "a tab with an open question stays awake",
          opened);
    prompting.call("prompt.answer", Json{{"prompt", prompt}, {"accept", true}});
    check(
        reader.wait_for([&](const Json& event) { return is(event, "prompt.closed"); }).is_object(),
        "and once it is answered the question is over");
  }
  check(sleeps() == asked, "none of these reached the engine");
  {
    Client agent(service, Client::agent(owner));
    check(code(agent.call("tabs.sleep", Json{{"page", page}})) == "forbidden",
          "putting a tab to sleep is a host's operation");
  }
  Client stranger(service, Client::host("sleep-stranger"));
  check(code(stranger.call("tabs.sleep", Json{{"page", page}})) == "unknown_page",
        "another owner's tab is unknown_page");

  // 3. A sleep keeps the tab, and what only names the tab does not wake it.
  const auto before = tab_of(host, page);
  auto slept = sleep();
  require(ok(slept), "an idle tab goes to sleep: " + slept.dump());
  const auto same = [&](const Json& now) {
    bool equal = now.at("sleeping") == Json(true) && !now.contains("crashed");
    for (const auto* key : {"page", "url", "title", "control", "generation", "profile"})
      equal = equal && now.at(key) == before.at(key);
    return equal;
  };
  check(same(slept.at("result")), "it answers with the tab, asleep and otherwise the same", slept);
  const auto told = reader.wait_for([&](const Json& event) {
    return is(event, "tab.changed") && event.at("tab").at("page") == Json(page) &&
           event.at("tab").at("sleeping") == Json(true);
  });
  check(told.is_object() && told.at("tab").at("title") == before.at("title"),
        "tab.changed says it sleeps, with its title", told);
  const auto loads = [&] { return page_commands(service, "waitLoadState", page).size(); };
  const auto count = sleeps();
  check(ok(sleep()) && sleeps() == count, "a sleeping tab put to sleep again just answers");
  host.result("tabs.certificate", Json{{"page", page}});
  host.result("tabs.stop", Json{{"page", page}});
  host.result("tabs.take", Json{{"page", page}});
  host.result("tabs.release", Json{{"page", page}});
  check(asleep() && recoveries().empty(),
        "listing, stopping, taking, releasing and its certificate don't wake it");

  // 4. Whatever needs the page wakes it, by loading the page that slept.
  host.result("view.screenshot", Json{{"page", page}, {"format", "png"}, {"to", "inline"}});
  check(!asleep() && recoveries().size() == 1 && !recoveries().back().contains("url") &&
            tab_of(host, page).at("url") == Json("https://sleep.test/a"),
        "a screenshot wakes it to its own page", tab_of(host, page));
  check(loads() == 1, "and waits for it to load");
  require(ok(sleep()), "asleep again");
  evaluate("1");
  check(!asleep() && recoveries().size() == 2 && !recoveries().back().contains("url"),
        "an agent's call wakes it first");
  check(loads() == 2, "and waits for it to load too");
  evaluate("1");
  check(loads() == 2, "a call on a tab that was awake waits for nothing");
  require(ok(sleep()), "asleep before a navigation");
  check(ok(host.call("tabs.navigate", Json{{"page", page}, {"url", "https://sleep.test/b"}})) &&
            !asleep() && recoveries().size() == 3 &&
            recoveries().back().at("url") == Json("https://sleep.test/b"),
        "a navigation takes it straight to its target");
  host.call("tabs.release", Json{{"page", page}});
  require(ok(sleep()), "asleep before an agent's navigation");
  check(ok(host.call("agent.call", Json{{"page", page},
                                        {"tool", "navigate"},
                                        {"arguments", Json{{"url", "https://sleep.test/c"}}}})) &&
            recoveries().size() == 4 &&
            recoveries().back().at("url") == Json("https://sleep.test/c"),
        "and so does an agent's");
  host.call("tabs.release", Json{{"page", page}});

  // 5. A use that comes while the engine decides waits for the answer.
  evaluate("sleep:slowly");
  Client other(service, Client::host(owner));
  bool slowly = false;
  std::thread sleeping_now([&] { slowly = ok(other.call("tabs.sleep", Json{{"page", page}})); });
  std::this_thread::sleep_for(150ms);
  const auto reached = recoveries().size();
  evaluate("2");
  sleeping_now.join();
  check(slowly && recoveries().size() == reached + 1 && !asleep(),
        "a call made meanwhile waits, then wakes the tab");

  // 6. A wake whose load fails says so and tries again the next time.
  require(ok(sleep()), "asleep before a failed wake");
  check(
      code(host.call("tabs.navigate", Json{{"page", page}, {"url", "https://unresolved.test/"}})) ==
          "navigation_failed",
      "waking to a page that can't load is navigation_failed");
  check(eventually([&] { return tab_of(host, page).contains("loadError"); }) && asleep(),
        "the tab still sleeps, with a loadError", tab_of(host, page));
  check(ok(host.call("tabs.navigate", Json{{"page", page}, {"url", "https://sleep.test/d"}})) &&
            !asleep() && !tab_of(host, page).contains("loadError"),
        "and the next navigation wakes it");
  host.call("tabs.release", Json{{"page", page}});
  // 7. The rules an app chooses go to the engine as they are, but for the session's own.
  const auto slept_before = sleeps();
  for (const auto& wrong :
       {Json{{"soundMs", -1}}, Json{{"leaveMs", "1"}}, Json{{"wakeMs", 0.5}},
        Json{{"ignore", "pdf"}}, Json{{"ignore", Json::array{Json("typing")}}}}) {
    auto params = wrong;
    params["page"] = page;
    check(code(host.call("tabs.sleep", params)) == "invalid_request",
          "a sleep takes no such rule: " + wrong.dump());
  }
  check(sleeps() == slept_before && !asleep(), "and none of those reached the engine");
  require(ok(host.call("tabs.sleep", Json{{"page", page},
                                          {"soundMs", 0},
                                          {"leaveMs", 250},
                                          {"wakeMs", 0},
                                          {"ignore", Json::array{Json("pdf"), Json("paused")}}})),
          "a sleep by an app's own rules");
  const auto chosen = page_commands(service, "host", page).back();
  check(chosen.at("soundMs") == Json(0) && chosen.at("leaveMs") == Json(250) &&
            chosen.at("ignore") == Json(Json::array{Json("pdf"), Json("paused")}) &&
            !chosen.contains("wakeMs") && !chosen.contains("answerMs"),
        "the engine gets them, and nothing the app left out", chosen);
  const auto waits = page_commands(service, "waitLoadState", page).size();
  evaluate("1");
  check(!asleep() && page_commands(service, "waitLoadState", page).size() == waits,
        "with wakeMs 0 a call that wakes the tab does not wait for its load");
  // The engine takes no command of more than five minutes.
  require(
      ok(host.call("tabs.sleep", Json{{"page", page}, {"leaveMs", INT_MAX}, {"wakeMs", INT_MAX}})),
      "a sleep by the longest times");
  const auto longest = page_commands(service, "host", page).back();
  check(longest.at("leaveMs") == Json(290000) && longest.at("timeoutMs") == Json(300000),
        "the engine gets the longest it takes", longest);
  evaluate("1");
  check(page_commands(service, "waitLoadState", page).back().at("timeoutMs") == Json(300000),
        "and so does the wait for the load");

  require(ok(sleep()), "asleep before it closes");
  check(ok(host.call("tabs.close", Json{{"page", page}})), "a sleeping tab closes");
}

void muting(Service& service) {
  const std::string owner = "muter";
  Client host(service, Client::host(owner));
  bool offered = false;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    offered = offered || name == Json("tabs.mute");
  check(offered, "hello lists tabs.mute");
  Reader reader(service, owner);
  const int page = page_of(host.result("tabs.open", Json{{"url", "https://mute.test/a"}}));
  check(tab_of(host, page).at("muted") == Json(false), "a new tab sounds", tab_of(host, page));
  const auto mute = [&](Client& client, Json muted) {
    return client.call("tabs.mute", Json{{"page", page}, {"muted", std::move(muted)}});
  };
  const auto muted = mute(host, Json(true));
  check(ok(muted) && muted.at("result").at("muted") == Json(true), "a host mutes a tab", muted);
  const auto sent = page_commands(service, "host", page).back();
  check(sent.at("action") == Json("mute") && sent.at("muted") == Json(true), "the engine is told",
        sent);
  check(tab_of(host, page).at("muted") == Json(true), "and the tab lists it");
  require(eventually([&] { return tab_of(host, page).at("loading") == Json(false); }),
          "the muted page has loaded");
  const auto generation = tab_of(host, page).at("generation");
  require(eventually([&] { return ok(host.call("tabs.sleep", Json{{"page", page}})); }),
          "the muted tab sleeps");
  check(ok(mute(host, Json(false))) && ok(mute(host, Json(true))) &&
            tab_of(host, page).at("sleeping") == Json(true) &&
            tab_of(host, page).at("muted") == Json(true),
        "a sleeping tab is muted without waking it", tab_of(host, page));
  check(tab_of(host, page).at("generation") == generation, "muting takes no tab");
  const auto silenced = [&] { return tab_of(host, page).at("muted") == Json(true); };
  require(ok(host.call("tabs.navigate", Json{{"page", page}, {"url", "https://mute.test/b"}})),
          "the muted tab goes on");
  check(silenced(), "it stays muted on the next page");
  check(ok(mute(host, Json(false))) && !silenced(), "and sounds again when asked");
  check(code(mute(host, Json("yes"))) == "invalid_request", "muted is true or false");
  Client stranger(service, Client::host("mute-stranger"));
  check(code(mute(stranger, Json(true))) == "unknown_page", "another owner's tab is unknown_page");
  host.call("tabs.close", Json{{"page", page}});
}

// A call on its own connection, while the test goes on.
class Later {
 public:
  Later(const Service& service, const std::string& owner, const std::string& op, Json params)
      : reply_(std::async(std::launch::async, [&service, owner, op, params] {
          try {
            return Client(service, Client::host(owner)).call(op, params, 40s);
          } catch (const std::exception&) {
            return Json{};
          }
        })) {}
  // The reply, once; null when it has not come by |timeout|.
  Json within(Clock::duration timeout = 5s) {
    if (!reply_.valid() || reply_.wait_for(timeout) != std::future_status::ready) return Json{};
    return reply_.get();
  }

 private:
  std::future<Json> reply_;
};

// A tab whose wake or recovery hangs on its server still stops and still
// navigates at once, as a tab that never slept does.
void hanging_wakes(Service& service) {
  const std::string owner = "hanging";
  Client host(service, Client::host(owner));
  const auto recoveries = [&](int page) { return page_commands(service, "recoverPage", page); };
  const auto stops = [&](int page) {
    std::size_t count = 0;
    for (const auto& command : page_commands(service, "host", page))
      count += command.at("action") == Json("stop");
    return count;
  };
  const auto on = [](int page, Json params) {
    params["page"] = page;
    return params;
  };
  const auto evaluate = [&](int page, const std::string& expression) {
    host.call("agent.call", Json{{"page", page},
                                 {"tool", "evaluate"},
                                 {"arguments", Json{{"expression", expression}}}});
    host.call("tabs.release", Json{{"page", page}});
  };
  const auto sleep = [&](int page) {
    const auto reply = host.call("tabs.sleep", Json{{"page", page}});
    require(ok(reply), "the tab goes to sleep: " + reply.dump());
  };
  // A tab at |url| that sleeps, and whose next plain wake hangs.
  const auto sleeper = [&](const std::string& url) {
    const int page = page_of(host.result("tabs.open", Json{{"url", url}}));
    evaluate(page, "recovery:hangs");
    sleep(page);
    return page;
  };
  const auto reached = [&](int page, std::size_t count) {
    require(eventually([&] { return recoveries(page).size() == count; }),
            "the engine has recovery " + std::to_string(count));
  };
  const auto stop = [&](int page) {
    const auto asked = Clock::now();
    const auto reply = host.call("tabs.stop", Json{{"page", page}});
    host.call("tabs.release", Json{{"page", page}});
    return ok(reply) && Clock::now() - asked < 2s;
  };
  const auto stopped = [](const Json& reply) {
    return reply.is_object() && code(reply) == "navigation_failed" &&
           reply.at("error").at("message").as_string().find("stopped") != std::string::npos;
  };
  const auto idle = [](const Json& tab) {
    return tab.at("loading") == Json(false) && !tab.contains("loadError");
  };
  const auto asleep = [&](int page) {
    const auto tab = tab_of(host, page);
    return tab.at("sleeping") == Json(true) && idle(tab);
  };
  const auto awake_at = [&](int page, const std::string& url) {
    const auto tab = tab_of(host, page);
    return tab.at("sleeping") == Json(false) && !tab.contains("crashed") &&
           tab.at("url") == Json(url) && idle(tab);
  };
  const Json png{{"format", "png"}, {"to", "inline"}};

  // 1. Stop ends the wake for the call that made it and one that waits for
  //    it. The tab sleeps on, and the next call wakes it.
  {
    const int page = sleeper("https://wake.test/a");
    Later first(service, owner, "view.screenshot", on(page, png));
    reached(page, 1);
    Later second(service, owner, "view.zoom", Json{{"view", page}});
    std::this_thread::sleep_for(200ms);
    check(stop(page) && stops(page) == 1, "tabs.stop on a waking tab stops the engine's load");
    const auto refused = first.within();
    check(stopped(refused), "the call that woke it is told the load was stopped", refused);
    const auto waited = second.within();
    check(stopped(waited) && recoveries(page).size() == 1,
          "and so is one that waited for it, which starts no wake of its own", waited);
    check(eventually([&] { return asleep(page); }), "the tab sleeps on, with no loadError",
          tab_of(host, page));
    check(stop(page) && stops(page) == 1, "a second stop finds nothing to stop");
    check(ok(host.call("view.screenshot", on(page, png))) && recoveries(page).size() == 2 &&
              awake_at(page, "https://wake.test/a"),
          "the next call wakes it", tab_of(host, page));
    host.call("tabs.close", Json{{"page", page}});
  }

  // 2. A navigation takes the wake over: it answers at once, and the call
  //    that woke the tab goes on with the page it finds.
  {
    const int page = sleeper("https://wake.test/b");
    Later first(service, owner, "view.screenshot", on(page, png));
    reached(page, 1);
    Later away(service, owner, "tabs.navigate", on(page, Json{{"url", "https://wake.test/c"}}));
    const auto went = away.within();
    check(ok(went) && recoveries(page).size() == 2 &&
              recoveries(page).back().at("url") == Json("https://wake.test/c"),
          "a navigation on a waking tab does not wait for the wake", went);
    const auto shot = first.within();
    check(ok(shot), "the call whose wake it took over succeeds", shot);
    check(eventually([&] { return awake_at(page, "https://wake.test/c"); }),
          "the tab is awake where it was sent", tab_of(host, page));

    // Nothing is counted as waking any more, so it can sleep again. Then two
    // navigations: the later one wins, and both answer.
    host.call("tabs.release", Json{{"page", page}});
    sleep(page);
    Later hung(service, owner, "tabs.navigate", on(page, Json{{"url", "https://hangs.test/"}}));
    reached(page, 3);
    Later last(service, owner, "tabs.navigate", on(page, Json{{"url", "https://wake.test/d"}}));
    const auto arrived = last.within(), overtaken = hung.within();
    check(ok(arrived) && ok(overtaken) &&
              eventually([&] { return awake_at(page, "https://wake.test/d"); }),
          "a navigation overtakes another one's wake too",
          Json{{"arrived", arrived}, {"overtaken", overtaken}, {"tab", tab_of(host, page)}});
    host.call("tabs.close", Json{{"page", page}});
  }

  // 3. A navigation that wakes the tab stops like any other, and the tab
  //    stays at the page that slept.
  {
    const int page = sleeper("https://wake.test/e");
    Later hung(service, owner, "tabs.navigate", on(page, Json{{"url", "https://hangs.test/"}}));
    reached(page, 1);
    check(stop(page), "stop answers while a navigation wakes the tab");
    const auto refused = hung.within();
    check(stopped(refused) && eventually([&] { return asleep(page); }) &&
              tab_of(host, page).at("url") == Json("https://wake.test/e"),
          "the navigation is told so, and the tab sleeps on where it was", refused);
    host.call("tabs.close", Json{{"page", page}});
  }

  // 4. A crashed tab whose recovery hangs.
  {
    const int page = page_of(host.result("tabs.open", Json{{"url", "https://wake.test/f"}}));
    evaluate(page, "crash");
    const auto crashed = [&] {
      const auto tab = tab_of(host, page);
      return tab.contains("crashed") && idle(tab);
    };
    require(eventually(crashed), "the tab crashed");
    Later hung(service, owner, "tabs.navigate", on(page, Json{{"url", "https://hangs.test/"}}));
    reached(page, 1);
    check(stop(page) && stops(page) == 1, "tabs.stop stops a crashed tab's recovery");
    const auto refused = hung.within();
    check(stopped(refused) && eventually(crashed),
          "its navigation is told so, and the tab is still crashed", refused);
    check(stop(page) && stops(page) == 1, "with no recovery under way, stop sends nothing");
    check(ok(host.call("tabs.navigate", on(page, Json{{"url", "https://wake.test/g"}}))) &&
              awake_at(page, "https://wake.test/g"),
          "the next navigation recovers it", tab_of(host, page));
    host.call("tabs.close", Json{{"page", page}});
  }

  // 5. An agent's calls: its navigation is stopped, and its other calls go on
  //    after a person's navigation.
  {
    const int page = sleeper("https://wake.test/h");
    const auto agent = [&](const std::string& tool, Json arguments) {
      return Json{{"page", page}, {"tool", tool}, {"arguments", std::move(arguments)}};
    };
    Later hung(service, owner, "agent.call",
               agent("navigate", Json{{"url", "https://hangs.test/"}}));
    reached(page, 1);
    check(stop(page), "stop answers while an agent's navigation wakes the tab");
    const auto refused = hung.within();
    check(stopped(refused) && eventually([&] { return asleep(page); }),
          "the agent is told so, and the tab sleeps on", refused);
    Later reading(service, owner, "agent.call", agent("evaluate", Json{{"expression", "1"}}));
    reached(page, 2);
    Later away(service, owner, "tabs.navigate", on(page, Json{{"url", "https://wake.test/i"}}));
    const auto went = away.within(), read = reading.within();
    check(ok(went) && ok(read) && awake_at(page, "https://wake.test/i"),
          "a person's navigation takes over an agent's wake, and both answer",
          Json{{"went", went}, {"read", read}});
    host.call("tabs.close", Json{{"page", page}});
  }

  // 6. A tab closed as it wakes ends the calls that wait for it.
  {
    const int page = sleeper("https://wake.test/j");
    Later first(service, owner, "view.screenshot", on(page, png));
    reached(page, 1);
    Later second(service, owner, "view.zoom", Json{{"view", page}});
    std::this_thread::sleep_for(200ms);
    check(ok(host.call("tabs.close", Json{{"page", page}})) && !tab_of(host, page).is_object(),
          "a waking tab closes");
    const auto refused = first.within(), waited = second.within();
    check(refused.is_object() && !ok(refused) && waited.is_object() && !ok(waited),
          "and its calls are refused", Json{{"first", refused}, {"second", waited}});
  }

  // 7. A stop at any moment of a wake's start. One that reached the engine
  //    came after the wake it stops, so no call is left waiting; one that
  //    found nothing under way leaves the wake to the next stop.
  {
    const int page = page_of(host.result("tabs.open", Json{{"url", "https://wake.test/k"}}));
    int left_waiting = 0, still_awake = 0;
    for (int round = 0; round < 40; ++round) {
      evaluate(page, "recovery:hangs");
      sleep(page);
      const auto asked = recoveries(page).size(), sent = stops(page);
      Later shot(service, owner, "view.screenshot", on(page, png));
      std::this_thread::sleep_for(std::chrono::microseconds(25 * round));
      stop(page);
      auto reply = Json{};
      if (stops(page) == sent) {
        eventually([&] {
          reply = shot.within(0ms);
          return reply.is_object() || recoveries(page).size() > asked;
        });
        if (!reply.is_object()) stop(page);
      }
      if (!reply.is_object()) reply = shot.within();
      left_waiting += !stopped(reply);
      still_awake += !eventually([&] { return asleep(page); });
      host.result("tabs.navigate", on(page, Json{{"url", "https://wake.test/k"}}));
      host.call("tabs.release", Json{{"page", page}});
    }
    check(left_waiting == 0 && still_awake == 0,
          "a stop that races a wake's start never leaves a call waiting",
          Json{{"left waiting", left_waiting}, {"still awake", still_awake}});
    host.call("tabs.close", Json{{"page", page}});
  }
}

void crashes_on_older_engine() {
  ::setenv("SUITECUT_FAKE_OLD_ENGINE", "1", 1);
  Service service(binary, engine, "older-engine");
  const auto started = service.start();
  ::unsetenv("SUITECUT_FAKE_OLD_ENGINE");
  require(ok(started), "start a service on an older engine");
  Client host(service, Client::host("older"));
  std::set<std::string> capabilities;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    capabilities.insert(name.as_string());
  check(capabilities.contains("crash") && !capabilities.contains("loadError"),
        "an engine that reports no load errors gets no loadError in hello");
  check(!capabilities.contains("tab.certificate") && !capabilities.contains("certificate.accept"),
        "nor certificates");
  check(!capabilities.contains("tabs.sleep"), "nor sleeping tabs");
  check(!capabilities.contains("tabs.mute"), "nor muted ones");
  const int page = page_of(host.result("tabs.open", Json{{"url", "https://old.test/a"}}));
  const auto crash = [&] {
    host.call("tabs.release", Json{{"page", page}});
    host.call(
        "agent.call",
        Json{{"page", page}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "crash"}}}});
    host.call("tabs.release", Json{{"page", page}});
    return eventually([&] {
      const auto tab = tab_of(host, page);
      return tab.contains("crashed");
    });
  };
  require(crash(), "the older engine's crash is reported");
  const auto frames = page_commands(service, "navigateFrame", page).size();
  check(ok(host.call("tabs.navigate", Json{{"page", page}, {"url", "https://old.test/b"}})),
        "navigating a crashed tab on an older engine answers");
  const auto recoveries = page_commands(service, "recoverPage", page);
  check(recoveries.size() == 1 && !recoveries.back().contains("url") &&
            page_commands(service, "navigateFrame", page).size() == frames + 1 &&
            page_commands(service, "navigateFrame", page).back().at("url") ==
                Json("https://old.test/b"),
        "an older engine's recovery reloads, then the navigation runs");
  require(crash(), "crashed again");
  const auto backs = page_commands(service, "historyBack", page).size();
  check(ok(host.call("tabs.navigate", Json{{"page", page}, {"history", "back"}})) &&
            page_commands(service, "historyBack", page).size() == backs + 1 &&
            !page_commands(service, "recoverPage", page).back().contains("history"),
        "an older engine's back recovers by a reload, then goes back");
  host.call("tabs.release", Json{{"page", page}});
  const auto failed =
      host.call("tabs.navigate", Json{{"page", page}, {"url", "https://unresolved.test/"}});
  check(ok(failed) && !tab_of(host, page).contains("loadError"),
        "an older engine reports no loadError");
  check(code(host.call("tabs.certificate", Json{{"page", page}})) == "unsupported",
        "tabs.certificate on an older engine is unsupported");
  check(code(host.call("tabs.sleep", Json{{"page", page}})) == "unsupported" &&
            !tab_of(host, page).contains("sleeping") && !tab_of(host, page).contains("edited"),
        "tabs.sleep on an older engine is unsupported, and its tabs say nothing of it");
  host.call("tabs.close", Json{{"page", page}});
}

// A person's prompts. They are held only for a host that shows prompts, go only
// to a host, and are answered by the default policy when it leaves.
void person_prompts(Service& service) {
  const std::string owner = "people";
  Client host(service, Client::host(owner));
  Reader reader(service, owner);
  std::set<std::string> capabilities;
  for (const auto& name : host.hello().at("result").at("capabilities").as_array())
    capabilities.insert(name.as_string());
  check(capabilities.contains("prompts.person"), "with host events, hello lists prompts.person");
  const int page = page_of(host.result("tabs.open", Json{{"url", "https://people.test/"}}));
  const auto evaluate = [&](int on, const std::string& expression) {
    return host.call(
        "agent.call",
        Json{{"page", on}, {"tool", "evaluate"}, {"arguments", Json{{"expression", expression}}}});
  };
  const auto person_holds = [&](int on, bool enabled) {
    for (const auto& command : commands_named(service, "host"))
      if (command.at("pageId") == Json(on) && command.at("action") == Json("prompts") &&
          command.at("enabled") == Json(enabled))
        return true;
    return false;
  };
  const auto opened_kind = [&](const char* kind, Clock::duration timeout = 5s) {
    return reader.wait_for(
        [&](const Json& event) {
          return is(event, "prompt.opened") && event.at("prompt").at("kind") == Json(kind) &&
                 event.at("prompt").at("page") == Json(page);
        },
        timeout);
  };
  const auto closed_of = [&](const std::string& id, Clock::duration timeout = 5s) {
    return reader.wait_for(
        [&](const Json& event) {
          return is(event, "prompt.closed") && event.at("prompt") == Json(id);
        },
        timeout);
  };
  const auto last_answer = [&] {
    const auto host_commands = commands_named(service, "host");
    for (auto it = host_commands.rbegin(); it != host_commands.rend(); ++it)
      if (it->at("action") == Json("answer")) return *it;
    return Json{};
  };

  // With nobody to ask, nothing is held.
  evaluate(page, "file:open");
  check(!opened_kind("file", 600ms).is_object() && !person_holds(page, true),
        "no host with prompts: no file prompt");
  // An agent that lists prompts answers dialogs, not a person's prompts.
  {
    auto params = Client::agent(owner);
    params["capabilities"] = Json::array{Json("prompts")};
    Client agent_prompts(service, params);
    require(ok(agent_prompts.hello()), "an agent that answers prompts says hello");
    check(eventually([&] {
            for (const auto& held : commands_named(service, "dialog"))
              if (held.at("pageId") == Json(page) && held.at("enabled") == Json(true)) return true;
            return false;
          }),
          "an agent with prompts holds dialogs");
    check(!person_holds(page, true), "an agent with prompts holds none of a person's prompts");
  }
  auto params = Client::host(owner);
  params["capabilities"] = Json::array{Json("prompts")};
  auto prompting = std::make_unique<Client>(service, params);
  require(ok(prompting->hello()), "a host that shows prompts says hello");
  check(eventually([&] { return person_holds(page, true); }),
        "a host with prompts holds a person's prompts");
  Client agent(service, Client::agent(owner));

  // File choosers.
  char scratch[] = "/tmp/sc-person-XXXXXX";
  require(::mkdtemp(scratch) != nullptr, "a scratch directory");
  const std::string dir = scratch, file = dir + "/notes.txt";
  std::ofstream(file) << "notes";
  evaluate(page, "file:open");
  auto opened = opened_kind("file");
  require(opened.is_object(), "a page's file chooser is prompt.opened");
  auto id = opened.at("prompt").at("id").as_string();
  check(id.starts_with("file:") && opened.at("prompt").at("mode") == Json("open") &&
            opened.at("prompt").at("accept") == Json(Json::array{Json(".txt")}) &&
            !opened.at("prompt").contains("deadlineMs") && !opened.at("prompt").contains("state"),
        "prompt.opened describes the file chooser, with no deadline");
  check(code(agent.call("prompt.answer",
                        Json{{"prompt", id}, {"paths", Json::array{Json(file)}}})) == "forbidden",
        "an agent may not answer a person's prompt");
  const auto refused =
      host.call("prompt.answer", Json{{"prompt", id}, {"paths", Json::array{Json("notes.txt")}}});
  check(code(refused) == "invalid_path" &&
            refused.at("error").at("message").as_string().find("notes.txt") != std::string::npos,
        "a relative path is invalid_path, naming it");
  check(code(host.call("prompt.answer",
                       Json{{"prompt", id}, {"paths", Json::array{Json(dir + "/missing.txt")}}})) ==
            "invalid_path",
        "a missing file is invalid_path");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"paths", Json::array{Json(dir)}}})) ==
            "invalid_path",
        "a directory is invalid_path for a file");
  check(code(host.call("prompt.answer",
                       Json{{"prompt", id}, {"paths", Json::array{Json(file), Json(file)}}})) ==
            "invalid_request",
        "a single chooser takes one path");
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"paths", Json::array{Json(file)}}})),
        "a readable file answers it");
  check(last_answer().at("answer").at("paths") == Json(Json::array{Json(file)}),
        "the paths reach the engine");
  auto closed = closed_of(id);
  check(closed.is_object() && closed.at("outcome") == Json("accepted"),
        "an answered chooser is prompt.closed, accepted");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"cancel", true}})) == "prompt_gone",
        "a second answer is prompt_gone");
  evaluate(page, "file:openFolder");
  id = opened_kind("file").at("prompt").at("id").as_string();
  check(code(host.call("prompt.answer",
                       Json{{"prompt", id}, {"paths", Json::array{Json(file)}}})) == "invalid_path",
        "a file does not answer a folder chooser");
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"paths", Json::array{Json(dir)}}})),
        "a directory answers it");
  evaluate(page, "file:save");
  id = opened_kind("file").at("prompt").at("id").as_string();
  check(
      code(host.call("prompt.answer",
                     Json{{"prompt", id}, {"paths", Json::array{Json("/no/such/dir/out.txt")}}})) ==
          "invalid_path",
      "saving outside a writable directory is invalid_path");
  check(ok(host.call("prompt.answer",
                     Json{{"prompt", id}, {"paths", Json::array{Json(dir + "/new.txt")}}})),
        "a new file in a writable directory answers a save chooser");
  evaluate(page, "file:openMultiple");
  id = opened_kind("file").at("prompt").at("id").as_string();
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"cancel", true}})) &&
            last_answer().at("answer") == Json(Json{{"cancel", true}}),
        "cancel answers a chooser");
  check(closed_of(id).at("outcome") == Json("dismissed"), "a cancelled chooser is dismissed");
  // A navigation drops a held chooser.
  evaluate(page, "file:open");
  id = opened_kind("file").at("prompt").at("id").as_string();
  host.call("tabs.navigate", Json{{"page", page}, {"url", "https://people.test/next"}});
  check(closed_of(id).at("outcome") == Json("closed"), "a navigation closes a held chooser");
  host.call("tabs.release", Json{{"page", page}});

  // Permissions.
  evaluate(page, "permission:geolocation");
  opened = opened_kind("permission");
  require(opened.is_object(), "a permission request is prompt.opened");
  id = opened.at("prompt").at("id").as_string();
  check(opened.at("prompt").at("permissions") == Json(Json::array{Json("geolocation")}) &&
            opened.at("prompt").at("origin") == Json("https://fake.test"),
        "prompt.opened names the permission and origin");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"accept", "yes"}})) ==
            "invalid_request",
        "accept is a boolean");
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"accept", false}})) &&
            last_answer().at("answer") == Json(Json{{"accept", false}}),
        "a denial reaches the engine");
  check(closed_of(id).at("outcome") == Json("dismissed"), "a denied permission is dismissed");

  // Client certificates.
  evaluate(page, "certificate");
  opened = opened_kind("certificate");
  require(opened.is_object(), "a certificate request is prompt.opened");
  id = opened.at("prompt").at("id").as_string();
  const auto& certificate = opened.at("prompt").at("certificates").at(0);
  check(certificate.at("index") == Json(0) && certificate.at("subject") == Json("Person") &&
            certificate.at("issuer") == Json("Fake CA") && certificate.contains("expires"),
        "prompt.opened lists the certificates");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"index", 3}})) == "invalid_request",
        "an index must be listed");
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"index", 0}})) &&
            last_answer().at("answer").at("index") == Json(0),
        "a chosen certificate reaches the engine");

  // HTTP authentication. On the agent's tab its own credentials answer, with
  // no prompt; on the person's tab, the person is asked.
  check(control(tab_of(host, page)) == "agent", "the agent holds the tab");
  evaluate(page, "auth:agent");
  check(eventually([&] {
          return last_answer().is_object() &&
                 last_answer().at("answer") == Json(Json{{"policy", true}});
        }),
        "on the agent's tab its credentials answer");
  check(!opened_kind("auth", 600ms).is_object(), "and nobody is asked");
  evaluate(page, "auth");
  opened = opened_kind("auth");
  check(opened.is_object() && !opened.at("prompt").contains("agentCredentials"),
        "on the agent's tab without its credentials, the person is asked");
  id = opened.at("prompt").at("id").as_string();
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"cancel", true}})),
        "the person can cancel a login");
  const std::string secret = "pw-k3y-9817-not-logged";
  host.call("tabs.navigate", Json{{"page", page}, {"url", "https://people.test/auth-agent"}});
  check(control(tab_of(host, page)) == "human", "the person holds the tab");
  opened = opened_kind("auth");
  require(opened.is_object(),
          "on the person's tab the agent's credentials do not answer: the person is asked");
  id = opened.at("prompt").at("id").as_string();
  check(opened.at("prompt").at("realm") == Json("Fake") &&
            opened.at("prompt").at("scheme") == Json("basic") &&
            opened.at("prompt").at("url") == Json("https://people.test/auth-agent"),
        "prompt.opened describes the challenge");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"username", "ann"}})) ==
            "invalid_request",
        "a login has a password");
  const auto answered =
      host.call("prompt.answer", Json{{"prompt", id}, {"username", "ann"}, {"password", secret}});
  check(ok(answered), "a login answers it");
  check(last_answer().at("answer").at("username") == Json("ann") &&
            last_answer().at("answer").at("password") == Json("<redacted>"),
        "the login reached the engine (the fake engine logs no password)");
  closed = closed_of(id);
  check(closed.is_object() && closed.at("outcome") == Json("accepted"),
        "an answered login is accepted");

  // Downloads: on the agent's tab, the agent's policy; on the person's tab,
  // the person says where.
  host.call("tabs.release", Json{{"page", page}});
  evaluate(page, "download");
  check(!opened_kind("download", 600ms).is_object(), "a download on the agent's tab asks nobody");
  host.call("tabs.navigate", Json{{"page", page}, {"url", "https://people.test/download"}});
  opened = opened_kind("download");
  require(opened.is_object(), "a download on the person's tab asks where");
  id = opened.at("prompt").at("id").as_string();
  check(id.starts_with("download:") &&
            opened.at("prompt").at("suggestedName") == Json("report.pdf") &&
            opened.at("prompt").at("mimeType") == Json("application/pdf") &&
            opened.at("prompt").at("totalBytes") == Json(3),
        "prompt.opened describes the download");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"path", "report.pdf"}})) ==
            "invalid_path",
        "a relative download path is invalid_path");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"path", dir}})) == "invalid_path",
        "a directory is no download path");
  const auto saved = dir + "/report.pdf";
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"path", saved}})), "a path answers it");
  closed = closed_of(id);
  check(closed.is_object() && closed.at("outcome") == Json("accepted") &&
            closed.at("path") == Json(saved),
        "the download's prompt closes once it is saved there");
  std::string contents;
  std::getline(std::ifstream(saved), contents);
  check(contents == "pdf", "the file is where the person chose");
  host.call("tabs.navigate", Json{{"page", page}, {"url", "https://people.test/download"}});
  id = opened_kind("download").at("prompt").at("id").as_string();
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"cancel", true}})),
        "cancel answers a download");
  check(closed_of(id).at("outcome") == Json("dismissed") &&
            commands_named(service, "download").back().at("action") == Json("cancel"),
        "a cancelled download is dismissed, and cancelled in the engine");
  // A download given a path that is still downloading can still be cancelled.
  host.call("tabs.navigate", Json{{"page", page}, {"url", "https://people.test/download-slow"}});
  id = opened_kind("download").at("prompt").at("id").as_string();
  const auto slow = dir + "/slow.pdf";
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"path", slow}})),
        "a path answers a download still in progress");
  check(ok(host.call("prompt.answer", Json{{"prompt", id}, {"cancel", true}})),
        "cancel stops a download given a path while it is still downloading");
  closed = closed_of(id);
  check(closed.is_object() && closed.at("outcome") == Json("dismissed") &&
            !std::filesystem::exists(slow),
        "it closes dismissed and nothing is saved");
  check(code(host.call("prompt.answer", Json{{"prompt", id}, {"cancel", true}})) == "prompt_gone",
        "a second cancel is prompt_gone");

  // The password went to the engine and nowhere else: no event, reply,
  // status or file of the service carries it.
  bool leaked = answered.dump().find(secret) != std::string::npos ||
                host.result("session.status").dump().find(secret) != std::string::npos ||
                service.control("status").dump().find(secret) != std::string::npos;
  for (const auto& event : reader.seen())
    leaked = leaked || event.dump().find(secret) != std::string::npos;
  const auto root = std::filesystem::path(service.profile()).parent_path();
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
    if (!entry.is_regular_file()) continue;
    std::ifstream in(entry.path(), std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    leaked = leaked || text.str().find(secret) != std::string::npos;
  }
  check(!leaked, "an answered password is in no event, reply, status or file of the service");

  // The last host with prompts leaves: what is held is dismissed, and the
  // engine answers by the default policy again.
  host.call("tabs.release", Json{{"page", page}});
  evaluate(page, "permission:notifications");
  const auto left = opened_kind("permission").at("prompt").at("id").as_string();
  prompting.reset();
  check(closed_of(left).at("outcome") == Json("dismissed"),
        "a host leaving dismisses a person's prompts");
  check(eventually([&] { return person_holds(page, false); }),
        "and the engine answers them by policy again");
  host.call("tabs.close", Json{{"page", page}});
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
}

void close_and_protocol0_off() {
  Service service(binary, engine, "only-one", {"--protocol-0", "off"});
  require(ok(service.start()), "start a protocol 1 only service");
  {
    Connection connection(service.socket());
    const auto refused = connection.call(Json{{"owner", "a"}, {"tabs", Json{{"op", "list"}}}});
    check(!refused.contains("v") && code(refused) == "protocol_unsupported",
          "with protocol 0 off, an unversioned message is protocol_unsupported");
  }
  check(service.control("status").at("result").at("running") == Json(true),
        "the CLI's status still works");
  Client host(service, Client::host("closer"));
  check(host.result("session.status").at("protocols") == Json(Json::array{Json(1)}),
        "status lists protocol 1 only");
  Client agent(service, Client::agent("closer"));
  check(code(agent.call("session.close")) == "forbidden", "an agent may not close the session");
  // Nor with protocol 0's close envelope on its protocol 1 connection, which
  // the socket layer must not answer before the protocol sees it.
  for (const auto* tool : {"_session_close", "_session_status"}) {
    const auto refused = agent.raw().call(Json{{"request", Json{{"tool", tool}}}});
    check(refused.contains("v") && code(refused) == "invalid_request",
          std::string("a protocol 1 connection's ") + tool + " envelope is refused");
  }
  check(service.control("status").at("result").at("running") == Json(true),
        "the agent did not close the session");
  check(host.result("session.close").at("closed") == Json(true), "the host closes the session");
  check(eventually([&] { return !std::filesystem::exists(service.socket()); }, 10s),
        "the session withdraws its socket");
  service.mark_stopped();
}

void grants_required() {
  Service service(binary, engine, "strict", {"--grants", "required", "--tools", "core"});
  require(ok(service.start()), "start a service that requires grants");
  Client host(service, Client::host("strict-owner"));
  check(
      ok(host.hello()) && host.hello().at("result").at("tools") == Json(Json::array{Json("core")}),
      "a host needs no grant, and gets the service's tools");
  Client agent(service, Client::agent("strict-owner"));
  check(code(agent.hello()) == "not_granted", "an agent without a grant is refused");
  const auto token = host.result("session.grant").at("grant").as_string();
  Client granted(service, Client::agent("strict-owner", token));
  check(ok(granted.hello()), "an agent with a grant is let in");
}

// An agent's files: every file its calls name must be in the session's files
// root (relative paths are taken there), with no .., no symbolic link and no
// existing file replaced; a host's calls name files anywhere, as before.
void files_root(Service& shared) {
  {
    Client agent(shared, Client::agent("default-files"));
    const auto files = agent.hello().at("result").at("files").as_string();
    check(files.ends_with("/protocol.files") && std::filesystem::is_directory(files),
          "a session's files root is NAME.files beside its socket by default", agent.hello());
  }
  char made[] = "/tmp/sc-files-XXXXXX";
  require(::mkdtemp(made) != nullptr, "scratch directory");
  const std::string scratch = made, given = scratch + "/agent-files";
  {
    Service service(binary, engine, "files",
                    {"--tools", "core,network,media", "--files-root", given});
    require(ok(service.start()), "start a service with a files root");
    // /tmp is a link on macOS: the root is kept resolved.
    const auto root = std::filesystem::canonical(given).string();
    const auto write = [](const std::string& path) { std::ofstream(path) << "bytes"; };
    write(root + "/inside.txt");
    write(scratch + "/outside.txt");
    require(::symlink((scratch + "/outside.txt").c_str(), (root + "/link.txt").c_str()) == 0,
            "a link to a file outside");
    require(::symlink(scratch.c_str(), (root + "/out").c_str()) == 0,
            "a link to a directory outside");

    const std::string owner = "files-owner";
    Client host(service, Client::host(owner));
    Client agent(service, Client::agent(owner));
    check(agent.hello().at("result").at("files") == Json(root),
          "an agent's hello names its files root", agent.hello());
    check(!host.hello().at("result").contains("files"), "a host's does not");
    const auto token = host.result("session.grant").at("grant").as_string();
    Client granted(service, Client::agent(owner, token));
    check(granted.hello().at("result").at("files") == Json(root),
          "nor does a granted agent's hello leave it out", granted.hello());
    const int page = page_of(agent.result("tabs.open"));
    const auto call = [&](Client& client, const char* tool, Json arguments) {
      return client.call("agent.call",
                         Json{{"page", page}, {"tool", tool}, {"arguments", std::move(arguments)}});
    };
    const Json input{{"kind", "css"}, {"value", "input"}};
    const auto upload = [&](Client& client, const std::string& path) {
      return call(client, "upload", Json{{"target", input}, {"files", Json::array{Json(path)}}});
    };
    const auto uploaded = [&] {
      const auto forms = commands_named(service, "form");
      return forms.empty() ? Json() : forms.back().at("files").at(0).at("path");
    };
    for (const auto& [path, why] : std::vector<std::pair<std::string, std::string>>{
             {scratch + "/outside.txt", "an absolute path outside the root"},
             {"/etc/hosts", "a system file"},
             {"../outside.txt", "a relative path that climbs out"},
             {root + "/../outside.txt", "an absolute path through .."},
             {"link.txt", "a link in the root to a file outside"},
             {"out/outside.txt", "a file under a linked directory"},
             {"missing.txt", "a file that is not there"}}) {
      const auto reply = upload(agent, path);
      check(code(reply) == "path_refused", "an agent's upload of " + why + " is path_refused",
            reply);
    }
    check(commands_named(service, "form").empty(), "and none of them reached the engine");
    check(ok(upload(agent, "inside.txt")) && uploaded() == Json(root + "/inside.txt"),
          "a file in the root uploads, by its resolved path", uploaded());
    check(ok(upload(agent, root + "/inside.txt")) && uploaded() == Json(root + "/inside.txt"),
          "and by its absolute path");
    check(
        ok(upload(host, scratch + "/outside.txt")) && uploaded() == Json(scratch + "/outside.txt"),
        "a host's upload names any file, as given", uploaded());

    const auto download = [&](Client& client, const char* action, const std::string& path) {
      return call(client, "download",
                  Json{{"fields", Json{{"action", action}, {"downloadId", "d1"}, {"path", path}}}});
    };
    check(code(download(agent, "saveAs", scratch + "/saved.pdf")) == "path_refused" &&
              !std::filesystem::exists(scratch + "/saved.pdf"),
          "an agent's download is not saved outside the root");
    check(code(download(agent, "saveAs", "inside.txt")) == "path_refused",
          "nor over a file that is there");
    check(code(download(agent, "saveAs", "out/saved.pdf")) == "path_refused",
          "nor through a linked directory");
    check(code(download(agent, "setDirectory", scratch)) == "path_refused",
          "nor does its download directory leave the root");
    check(
        ok(download(agent, "saveAs", "saved.pdf")) && std::filesystem::exists(root + "/saved.pdf"),
        "a new file in the root is saved");
    check(ok(download(host, "saveAs", scratch + "/host.pdf")) &&
              std::filesystem::exists(scratch + "/host.pdf"),
          "a host saves anywhere");

    const auto recording =
        call(agent, "recording",
             Json{{"fields",
                   Json{{"action", "start"}, {"path", "clip.webm"}, {"ffmpegPath", "/bin/sh"}}}});
    check(code(recording) == "path_refused", "an agent names no program to run", recording);
    check(
        code(call(agent, "recording",
                  Json{{"fields", Json{{"action", "start"}, {"path", scratch + "/clip.webm"}}}})) ==
            "path_refused",
        "nor a recording outside the root");
    check(code(call(agent, "image_compare", Json{{"expectedPath", scratch + "/outside.txt"}})) ==
              "path_refused",
          "nor an image outside the root");

    const auto shot = [&](Client& client, const std::string& path) {
      return client.call("view.screenshot", Json{{"page", page}, {"to", Json{{"file", path}}}});
    };
    check(code(shot(agent, scratch + "/shot.png")) == "path_refused" &&
              !std::filesystem::exists(scratch + "/shot.png"),
          "an agent's screenshot is not written outside the root");
    check(code(shot(agent, "inside.txt")) == "path_refused", "nor over a file that is there");
    check(ok(shot(agent, "shot.png")) && std::filesystem::exists(root + "/shot.png"),
          "a new screenshot in the root is written");
    check(code(shot(agent, "shot.png")) == "path_refused", "once: it is not replaced");
    check(ok(shot(host, scratch + "/shot.png")) && ok(shot(host, scratch + "/shot.png")),
          "a host writes and replaces anywhere");

    const auto ran = call(
        agent, "code",
        script(
            {step("upload", Json{{"target", input}, {"files", Json::array{Json("/etc/hosts")}}})}));
    check(ok(ran) && ran.at("result").at("result").at("ok") == Json(false) &&
              ran.at("result").at("result").at("error").as_string().find(
                  "Not in the files root (" + root + "): /etc/hosts") != std::string::npos,
          "a script's calls are an agent's, held to the root too", ran);
    check(uploaded() == Json(scratch + "/outside.txt"), "and its upload never reached the engine");
  }
  std::filesystem::remove_all(scratch);
}

// Raw protocol tools (any DevTools, engine or BiDi command) go to hosts, and to an agent
// only through a grant that names devtools. Protocol 0 has no grants and never has them.
void raw_tools() {
  Service service(binary, engine, "raw", {"--tools", "all"});
  require(ok(service.start()), "start a service with every tool");
  const std::string owner = "raw-owner";
  Client host(service, Client::host(owner));
  require(ok(host.hello()), "the host joins");
  const auto names = [](Client& client) {
    std::set<std::string> out;
    const auto catalog = client.result("agent.catalog");
    for (const auto& tool : catalog.at("tools").as_array()) out.insert(tool.at("name").as_string());
    return out;
  };
  const auto raw = [](const std::set<std::string>& tools) {
    for (const char* name : {"devtools", "submit", "result", "cancel", "command", "batch", "bidi"})
      if (tools.contains(name)) return true;
    return false;
  };
  const auto every = names(host);
  check(every.contains("devtools") && every.contains("command") && every.contains("click"),
        "a host has every tool of the session", [&] {
          Json::array listed;
          for (const auto& tool : every) listed.push_back(tool);
          return Json(listed);
        }());

  Client plain(service, Client::agent(owner));
  require(ok(plain.hello()), "an agent joins without a grant");
  const auto ungranted = names(plain);
  check(!raw(ungranted) && ungranted.contains("click") && ungranted.contains("navigate"),
        "an agent without a grant has the session's tools except the raw ones");
  const int page = page_of(plain.result("tabs.open"));
  check(
      code(plain.call("agent.call", Json{{"page", page},
                                         {"tool", "devtools"},
                                         {"arguments", Json{{"method", "Browser.getVersion"}}}})) ==
          "forbidden",
      "and a raw call from it is forbidden");

  const auto grant = [&](Json::array tools) {
    return host.result("session.grant", Json{{"tools", std::move(tools)}}).at("grant").as_string();
  };
  Client wide(service, Client::agent(owner, grant({Json("all")})));
  require(ok(wide.hello()), "an agent joins with a grant of all");
  const auto all = names(wide);
  check(!raw(all) && all.contains("click") && all.contains("evaluate"),
        "a grant of all gives every tool except the raw ones");
  Client deep(service, Client::agent(owner, grant({Json("all"), Json("devtools")})));
  require(ok(deep.hello()), "an agent joins with a grant naming devtools");
  const auto named = names(deep);
  check(named.contains("devtools") && named.contains("submit") && named.contains("command"),
        "a grant that names devtools gives them");

  Connection old(service.socket());
  const auto listed = old.call(Json{{"owner", owner}, {"catalog", true}});
  std::set<std::string> legacy;
  const auto offered = ok(listed) ? listed.at("result").as_array() : Json::array{};
  for (const auto& tool : offered) legacy.insert(tool.at("name").as_string());
  check(!raw(legacy) && legacy.contains("click"), "protocol 0 lists no raw tool");
  for (const char* tool : {"devtools", "submit", "command", "batch"})
    check(code(old.call(Json{
              {"owner", owner}, {"page", page}, {"request", Json{{"tool", tool}}}})) == "forbidden",
          std::string("protocol 0 is refused ") + tool);
  check(code(old.call(Json{
            {"owner", owner},
            {"page", page},
            {"request", Json{{"tool", "navigate"},
                             {"arguments", Json{{"url", "https://raw.test/"}}}}}})) != "forbidden",
        "protocol 0 keeps the session's other tools");
}

void engine_exit() {
  Service service(binary, engine, "exiting");
  require(ok(service.start()), "start");
  Client host(service, Client::host("dying"));
  Client reader(service, Client::host("dying"));
  auto cursor =
      reader.result("events.next", Json{{"cursor", 0}, {"timeoutMs", 0}}).at("cursor").as_int();
  const int page = page_of(host.result("tabs.open"));
  cursor = reader.result("events.next", Json{{"cursor", cursor}, {"timeoutMs", 2000}})
               .at("cursor")
               .as_int();
  host.call(
      "agent.call",
      Json{{"page", page}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "exit"}}}});
  bool exited = false;
  try {
    for (int round = 0; round < 5 && !exited; ++round) {
      const auto next = reader.call("events.next", Json{{"cursor", cursor}, {"timeoutMs", 2000}});
      if (!ok(next)) break;
      for (const auto& event : next.at("result").at("events").as_array())
        exited = exited || event.at("type") == Json("engine.exited");
      cursor = next.at("result").at("cursor").as_int();
    }
  } catch (...) {
    // The worker may withdraw before the reader asks again.
  }
  check(exited, "a reader is told engine.exited");
  check(eventually([&] { return !std::filesystem::exists(service.socket()); }, 10s),
        "the session withdraws once its engine has gone");
  service.mark_stopped();
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: session_protocol_test SERVICE FAKE_ENGINE\n";
    return 2;
  }
  binary = argv[1];
  engine = argv[2];
  try {
    const auto version = run({binary, "--version", "--json"});
    const auto described = Json::parse(version.second);
    check(described.at("name") == Json("suitecut-session") &&
              described.at("protocols").at("session") == Json(Json::array{Json(0), Json(1)}),
          "--version --json names the service and its protocols");
    std::cerr << "-- detects_protocol0\n";
    detects_protocol0();
    {
      Service service(binary, engine, "protocol");
      require(ok(service.start()), "start");
      std::cerr << "-- handshake\n";
      handshake(service);
      std::cerr << "-- control_rules\n";
      control_rules(service);
      std::cerr << "-- shared_control\n";
      shared_control(service);
      std::cerr << "-- grants\n";
      grants(service);
      std::cerr << "-- code_mode\n";
      code_mode(service);
      std::cerr << "-- events\n";
      events(service);
      std::cerr << "-- reader_resync\n";
      reader_resync(service);
      std::cerr << "-- views_and_input\n";
      views_and_input(service);
#ifdef __APPLE__
      std::cerr << "-- view_options\n";
      view_options(service);
      std::cerr << "-- remote_layer\n";
      remote_layer(service);
#endif
      std::cerr << "-- host_events\n";
      host_events(service);
      std::cerr << "-- crashes_and_load_errors\n";
      crashes_and_load_errors(service);
      std::cerr << "-- certificates\n";
      certificates(service);
      std::cerr << "-- sleeping\n";
      sleeping(service);
      muting(service);
      std::cerr << "-- hanging_wakes\n";
      hanging_wakes(service);
      std::cerr << "-- native_input\n";
      native_input(service);
      std::cerr << "-- person_prompts\n";
      person_prompts(service);
      std::cerr << "-- files_root\n";
      files_root(service);
    }
    std::cerr << "-- crashes_on_older_engine\n";
    crashes_on_older_engine();
    std::cerr << "-- close_and_protocol0_off\n";
    close_and_protocol0_off();
    std::cerr << "-- grants_required\n";
    grants_required();
    std::cerr << "-- raw_tools\n";
    raw_tools();
    std::cerr << "-- tabs_steps\n";
    tabs_steps();
    std::cerr << "-- code_off\n";
    code_off();
    std::cerr << "-- engine_exit\n";
    engine_exit();
  } catch (const std::exception& error) {
    std::cerr << "ERROR: " << error.what() << " (after: " << last_check << ")\n";
    return 1;
  }
  if (failures) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "session_protocol_test: all checks passed\n";
  return 0;
}
