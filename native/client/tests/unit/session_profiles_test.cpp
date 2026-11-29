// SPDX-License-Identifier: MIT
// Saved profiles and cookie import in the session service: which storage an
// owner's tabs use (default, a saved profile, incognito), the hello that
// binds it and every way that can be wrong, owners sharing one saved
// profile's context, popups keeping their opener's
// profile, incognito storage going with its last tab, and a person's cookie
// import with bad, duplicate, large and partly refused input, an engine
// that can't keep saved profiles, and one that dies mid-import. It runs the
// service against the session fake engine; nothing here is a browser.
//
// usage: session_profiles_test SERVICE FAKE_ENGINE
#include <fstream>
#include <set>
#include <sstream>

#include "session_harness.hpp"

using namespace session_test;

namespace {
std::string binary, engine;

class Client {
 public:
  Client(const Service& service, Json hello_params) : connection_(service.socket()) {
    hello_ = connection_.call(
        Json{{"v", 1}, {"id", next_++}, {"op", "hello"}, {"params", std::move(hello_params)}});
  }
  static Json host(const std::string& owner, Json extra = Json::object{}) {
    Json params{{"protocols", Json::array{Json(1)}}, {"owner", owner}, {"role", "host"}};
    for (const auto& [key, value] : extra.as_object()) params[key] = value;
    return params;
  }
  static Json agent(const std::string& owner, Json extra = Json::object{}) {
    Json params{{"protocols", Json::array{Json(1)}}, {"owner", owner}, {"role", "agent"}};
    for (const auto& [key, value] : extra.as_object()) params[key] = value;
    return params;
  }
  const Json& hello() const { return hello_; }
  Json call(const std::string& op, Json params = Json::object{}, Clock::duration timeout = 60s) {
    const auto id = next_++;
    auto reply = connection_.call(
        Json{{"v", 1}, {"id", id}, {"op", op}, {"params", std::move(params)}}, timeout);
    require(reply.is_object(), op + " got a reply");
    return reply;
  }
  Json result(const std::string& op, Json params = Json::object{}) {
    const auto reply = call(op, std::move(params));
    require(ok(reply), op + " is ok: " + reply.dump());
    return reply.at("result");
  }

 private:
  Connection connection_;
  std::int64_t next_ = 1;
  Json hello_;
};

int page_of(const Json& tab) { return static_cast<int>(tab.at("page").as_int()); }
// Kept in a local: a range-for over a temporary's member dangles in C++20.
Json::array tabs_of(Client& client) { return client.result("tabs.list").at("tabs").as_array(); }
Json tab_of(Client& client, int page) {
  for (const auto& tab : tabs_of(client))
    if (page_of(tab) == page) return tab;
  return Json{};
}
std::size_t tab_count(Client& client) { return tabs_of(client).size(); }
std::string profile_of(const Json& hello) {
  return ok(hello) ? hello.at("result").at("profile").as_string() : "<refused>";
}

// What reached the engine, one request per line.
std::vector<Json> commands(const Service& service) {
  std::vector<Json> out;
  std::ifstream in(service.profile() + "/commands.log");
  for (std::string line; std::getline(in, line);)
    if (!line.empty()) out.push_back(Json::parse(line));
  return out;
}
std::vector<Json> context_actions(const Service& service, const std::string& action) {
  std::vector<Json> out;
  for (const auto& command : commands(service))
    if (command.at("command") == Json("context") && command.at("action") == Json(action))
      out.push_back(command.at("params"));
  return out;
}
// The fake engine's jar: default, saved-NAME or otr-ID.
std::vector<Json> jar(const Service& service, const std::string& name) {
  std::ifstream in(service.profile() + "/jar-" + name + ".json");
  if (!in) return {};
  std::stringstream text;
  text << in.rdbuf();
  const auto parsed = Json::parse(text.str());
  return std::vector<Json>(parsed.as_array().begin(), parsed.as_array().end());
}
Json cookie(const std::string& name, const std::string& value = "v",
            const std::string& domain = ".example.test") {
  return Json{{"name", name},   {"value", value},     {"domain", domain},
              {"path", "/"},    {"httpOnly", true},   {"secure", true},
              {"sameSite", "Lax"}, {"expires", 2000000000.0}};
}

void binding(Service& service) {
  {
    Client plain(service, Client::host("plain"));
    check(profile_of(plain.hello()) == "default", "an owner with no profile uses the default");
    const int page = page_of(plain.result("tabs.open"));
    check(tab_of(plain, page).at("profile") == Json("default"), "its tab says default");
    plain.call("tabs.close", Json{{"page", page}});
  }
  Client work(service, Client::host("worker", Json{{"profile", "Work"}}));
  check(profile_of(work.hello()) == "Work", "hello binds a saved profile");
  const int page = page_of(work.result("tabs.open"));
  check(tab_of(work, page).at("profile") == Json("Work"), "the tab opens in that profile");
  bool created = false;
  for (const auto& params : context_actions(service, "create"))
    created = created || (params.contains("profile") && params.at("profile") == Json("Work"));
  check(created, "the engine is asked for a context of the saved profile");

  // A second connection for the owner: no profile keeps it; the same is fine.
  Client quiet(service, Client::host("worker"));
  check(profile_of(quiet.hello()) == "Work", "a hello naming none keeps the owner's profile");
  Client same(service, Client::host("worker", Json{{"profile", "Work"}}));
  check(ok(same.hello()), "naming the same profile again is fine");
  Client other(service, Client::host("worker", Json{{"profile", "Home"}}));
  check(code(other.hello()) == "profile_in_use",
        "another profile is refused while the owner's tabs are open");
  Client incognito(service, Client::host("worker", Json{{"incognito", true}}));
  check(code(incognito.hello()) == "profile_in_use", "so is incognito");
  Client back(service, Client::host("worker", Json{{"profile", "default"}}));
  check(code(back.hello()) == "profile_in_use", "and so is the default");
  check(tab_of(work, page).at("profile") == Json("Work"), "a refused hello changes nothing");

  // A popup stays in its opener's profile.
  work.call("agent.call",
            Json{{"page", page}, {"tool", "evaluate"}, {"arguments", Json{{"expression", "popup"}}}});
  check(eventually(
            [&] {
              for (const auto& tab : tabs_of(work))
                if (page_of(tab) != page && tab.at("profile") == Json("Work")) return true;
              return false;
            },
            10s),
        "a popup keeps its opener's profile");

  for (const auto& tab : tabs_of(work))
    work.call("tabs.close", Json{{"page", page_of(tab)}});
  check(eventually([&] { return tab_count(work) == 0; }, 10s), "every tab closes");
  Client moved(service, Client::host("worker", Json{{"profile", "Home"}}));
  check(profile_of(moved.hello()) == "Home", "with no tabs open, the owner can change profile");
  const int home = page_of(moved.result("tabs.open"));
  check(tab_of(moved, home).at("profile") == Json("Home"), "and its next tab is there");
  moved.call("tabs.close", Json{{"page", home}});

  // An agent's own helper may choose (it runs the host's code); a granted
  // agent may not, and uses what its host chose.
  Client helper(service, Client::agent("helped", Json{{"profile", "Work"}}));
  check(profile_of(helper.hello()) == "Work", "an agent helper's hello may name the profile");
  Client host(service, Client::host("granting", Json{{"profile", "Client-A"}}));
  const auto token = host.result("session.grant").at("grant").as_string();
  Client granted(service, Client::agent("granting", Json{{"grant", token}, {"profile", "Other"}}));
  check(code(granted.hello()) == "forbidden", "a granted agent can't choose a profile");
  Client follows(service, Client::agent("granting", Json{{"grant", token}}));
  check(profile_of(follows.hello()) == "Client-A", "a granted agent gets its host's profile");
  const int theirs = page_of(follows.result("tabs.open"));
  check(tab_of(follows, theirs).at("profile") == Json("Client-A"), "and opens tabs in it");
  follows.call("tabs.close", Json{{"page", theirs}});
}

// Owners (two projects, or two sessions of one) that chose the same saved
// profile share its one context: the engine allows one at a time, and a
// second would leave the first's new pages unready.
void shared_profiles(Service& service) {
  Client first(service, Client::host("team-a", Json{{"profile", "Team"}}));
  Client second(service, Client::host("team-b", Json{{"profile", "Team"}}));
  require(ok(first.hello()) && ok(second.hello()), "both owners bind the profile");
  const int a = page_of(first.result("tabs.open"));
  const int b = page_of(second.result("tabs.open"));
  check(tab_of(first, a).at("profile") == Json("Team") &&
            tab_of(second, b).at("profile") == Json("Team"),
        "both owners' tabs open in the shared profile");
  const int again = page_of(first.result("tabs.open"));
  check(tab_of(first, again).at("profile") == Json("Team"), "and their next tabs do too");
  std::size_t created = 0;
  for (const auto& params : context_actions(service, "create"))
    if (params.contains("profile") && params.at("profile") == Json("Team")) ++created;
  check(created == 1, "the engine is asked for the profile's context once");

  // An import while its tabs are open goes through the same context.
  const auto taken = first.result(
      "cookies.import", Json{{"profile", "Team"}, {"cookies", Json::array{cookie("team")}}});
  check(taken.at("imported") == Json(1), "an import into the open profile is taken");
  check(jar(service, "saved-Team").size() == 1, "and lands in its jar");
  created = 0;
  for (const auto& params : context_actions(service, "create"))
    if (params.contains("profile") && params.at("profile") == Json("Team")) ++created;
  check(created == 1, "still with the one context");

  // One owner leaving doesn't take the profile from the other.
  for (const auto& tab : tabs_of(first)) first.call("tabs.close", Json{{"page", page_of(tab)}});
  check(eventually([&] { return tab_count(first) == 0; }, 10s), "the first owner's tabs close");
  check(tab_count(second) == 1, "the second owner's tab stays");
  const int later = page_of(second.result("tabs.open"));
  check(tab_of(second, later).at("profile") == Json("Team"),
        "and it still opens tabs in the profile");
  for (const auto& tab : tabs_of(second)) second.call("tabs.close", Json{{"page", page_of(tab)}});
}

void wrong_names(Service& service) {
  const std::vector<std::pair<Json, std::string>> refused{
      {Json{{"profile", ""}}, "an empty name"},
      {Json{{"profile", "a/b"}}, "a slash"},
      {Json{{"profile", ".."}}, "a parent folder"},
      {Json{{"profile", "../Default"}}, "a path out of the folder"},
      {Json{{"profile", "/etc"}}, "an absolute path"},
      {Json{{"profile", "with space"}}, "a space"},
      {Json{{"profile", "dot.ted"}}, "a dot"},
      {Json{{"profile", "colon:name"}}, "a colon"},
      {Json{{"profile", std::string("nul\0x", 5)}}, "a NUL"},
      {Json{{"profile", "\xC3\xA9t\xC3\xA9"}}, "non-ASCII letters"},
      {Json{{"profile", std::string(65, 'a')}}, "65 characters"},
      {Json{{"profile", "DEFAULT"}}, "default in capitals"},
      {Json{{"profile", "Incognito"}}, "incognito in capitals"},
      {Json{{"profile", 5}}, "a number"},
      {Json{{"profile", Json::array{}}}, "a list"},
      {Json{{"profile", nullptr}}, "null"},
      {Json{{"profile", "Work"}, {"incognito", true}}, "a saved profile and incognito"},
      {Json{{"profile", "incognito"}, {"incognito", false}}, "incognito said two ways"},
  };
  int index = 0;
  for (const auto& [extra, what] : refused) {
    Client client(service, Client::host("named-" + std::to_string(index++), extra));
    check(code(client.hello()) == "invalid_profile", "a profile with " + what + " is refused");
  }
  Client flag(service, Client::host("flagged", Json{{"incognito", "yes"}}));
  check(code(flag.hello()) == "invalid_request", "incognito must be true or false");
  Client longest(service, Client::host("longest", Json{{"profile", std::string(64, 'z')}}));
  check(ok(longest.hello()), "64 characters is the longest name");
  Client marks(service, Client::host("marks", Json{{"profile", "a-B_9"}}));
  check(ok(marks.hello()), "letters, digits, - and _ are a name");
  Client spelled(service, Client::host("spelled", Json{{"profile", "incognito"}}));
  check(profile_of(spelled.hello()) == "incognito", "profile incognito is incognito");
  // A refused hello binds nothing: the connection still has to say hello.
  Client again(service, Client::host("named-0", Json{{"profile", ""}}));
  check(code(again.call("tabs.list")) == "hello_required", "a refused hello leaves no binding");
}

void incognito(Service& service) {
  Client client(service, Client::host("private", Json{{"incognito", true}}));
  check(profile_of(client.hello()) == "incognito", "hello binds incognito");
  const auto before = context_actions(service, "create").size();
  const int first = page_of(client.result("tabs.open"));
  const int second = page_of(client.result("tabs.open"));
  check(tab_of(client, first).at("profile") == Json("incognito"), "its tabs are incognito");
  const auto created = context_actions(service, "create");
  check(created.size() == before + 1, "both tabs share one off-the-record context");
  check(!created.back().contains("profile"), "and it names no saved profile");
  const auto closes = [&] { return context_actions(service, "close").size(); };
  const auto closed_before = closes();
  client.call("tabs.close", Json{{"page", first}});
  check(closes() == closed_before, "the context stays while a tab still uses it");
  // A popup of the remaining tab keeps the context open after its opener goes.
  client.call("agent.call", Json{{"page", second},
                                 {"tool", "evaluate"},
                                 {"arguments", Json{{"expression", "popup"}}}});
  check(eventually([&] { return tab_count(client) == 2; }, 10s), "the popup opens");
  int popup = 0;
  for (const auto& tab : tabs_of(client))
    if (page_of(tab) != second) popup = page_of(tab);
  check(tab_of(client, popup).at("profile") == Json("incognito"), "the popup is incognito too");
  client.call("tabs.close", Json{{"page", second}});
  check(closes() == closed_before, "the popup keeps the context open");
  client.call("tabs.close", Json{{"page", popup}});
  check(eventually([&] { return closes() == closed_before + 1; }, 10s),
        "the last incognito tab takes its context with it");
  const int fresh = page_of(client.result("tabs.open"));
  check(context_actions(service, "create").size() == before + 2,
        "the next incognito tab starts a new, empty context");
  check(code(client.call("cookies.import",
                         Json{{"profile", "incognito"}, {"cookies", Json::array{cookie("a")}}})) ==
            "invalid_request",
        "cookies aren't imported into incognito");
  // A page that opens a popup and closes itself in one step: the popup is
  // all that is left in the context, and keeps it.
  const auto contexts_before = context_actions(service, "create").size();
  const auto closes_before = closes();
  client.call("agent.call", Json{{"page", fresh},
                                 {"tool", "evaluate"},
                                 {"arguments", Json{{"expression", "popup-close-self"}}}});
  check(eventually(
            [&] {
              const auto left = tabs_of(client);
              return left.size() == 1 && page_of(left.front()) != fresh;
            },
            10s),
        "a page that opens a popup and closes leaves the popup");
  const int orphan = page_of(tabs_of(client).front());
  const int beside = page_of(client.result("tabs.open"));
  check(closes() == closes_before, "the popup keeps the context its opener left");
  check(tab_of(client, orphan).at("profile") == Json("incognito"), "and is still open in it");
  check(context_actions(service, "create").size() == contexts_before,
        "the owner's next incognito tab joins that context");
  client.call("tabs.close", Json{{"page", beside}});
  client.call("tabs.close", Json{{"page", orphan}});
  check(eventually([&] { return closes() == closes_before + 1; }, 10s),
        "which goes with the popup, its last tab");
}

void import_cookies(Service& service) {
  Client host(service, Client::host("importer"));
  Client agent(service, Client::agent("importer"));
  const auto one = Json::array{cookie("sid", "s3cret-value")};
  check(code(agent.call("cookies.import", Json{{"profile", "default"}, {"cookies", one}})) ==
            "forbidden",
        "an agent can't import cookies");
  check(jar(service, "default").empty(), "and nothing reached the engine");

  check(code(host.call("cookies.import", Json{{"cookies", one}})) == "invalid_request",
        "an import names its profile");
  check(code(host.call("cookies.import", Json{{"profile", "default"}})) == "invalid_request",
        "an import names its cookies");
  check(code(host.call("cookies.import", Json{{"profile", "default"}, {"cookies", "sid=1"}})) ==
            "invalid_request",
        "cookies is a list");
  check(code(host.call("cookies.import",
                       Json{{"profile", "default"}, {"cookies", Json::array{Json(1)}}})) ==
            "invalid_request",
        "each cookie is an object");
  check(code(host.call("cookies.import", Json{{"profile", "../x"}, {"cookies", one}})) ==
            "invalid_profile",
        "a bad profile name is refused");
  check(code(host.call("cookies.import", Json{{"profile", 7}, {"cookies", one}})) ==
            "invalid_profile",
        "so is a profile that isn't a string");

  const auto empty = host.result("cookies.import",
                                 Json{{"profile", "default"}, {"cookies", Json::array{}}});
  check(empty.at("imported") == Json(0) && empty.at("refused") == Json(0),
        "an empty import adds nothing");

  const auto added = host.call("cookies.import", Json{{"profile", "default"}, {"cookies", one}});
  check(ok(added) && added.at("result").at("imported") == Json(1) &&
            added.at("result").at("profile") == Json("default"),
        "a cookie goes into the default profile");
  check(added.dump().find("s3cret-value") == std::string::npos, "the reply never echoes a value");
  check(jar(service, "default").size() == 1, "the engine's default jar has it");

  // A saved profile, used by two owners, is one jar.
  const auto saved = host.result(
      "cookies.import", Json{{"profile", "Shared"}, {"cookies", Json::array{cookie("a"), cookie("b")}}});
  check(saved.at("imported") == Json(2) && saved.at("profile") == Json("Shared"),
        "cookies go into a saved profile");
  check(jar(service, "saved-Shared").size() == 2 && jar(service, "default").size() == 1,
        "into that profile only");
  Client one_owner(service, Client::host("shares-1", Json{{"profile", "Shared"}}));
  Client two_owner(service, Client::host("shares-2", Json{{"profile", "Shared"}}));
  const int p1 = page_of(one_owner.result("tabs.open"));
  const int p2 = page_of(two_owner.result("tabs.open"));
  check(tab_of(one_owner, p1).at("profile") == tab_of(two_owner, p2).at("profile"),
        "two owners can share a saved profile");
  one_owner.call("tabs.close", Json{{"page", p1}});
  two_owner.call("tabs.close", Json{{"page", p2}});

  // Duplicates: one cookie per name, domain and path; the later one wins.
  host.result("cookies.import",
              Json{{"profile", "Dupes"},
                   {"cookies", Json::array{cookie("same", "first"), cookie("same", "second"),
                                           cookie("same", "other", ".elsewhere.test")}}});
  const auto dupes = jar(service, "saved-Dupes");
  check(dupes.size() == 2, "a repeated cookie is kept once per domain");
  bool second_won = false;
  for (const auto& kept : dupes)
    second_won = second_won || (kept.at("domain") == Json(".example.test") &&
                                kept.at("value") == Json("second"));
  check(second_won, "the later duplicate wins");

  // Bad cookies spread across batches cost only themselves.
  Json::array mixed;
  std::set<std::size_t> bad{0, 5, 499, 500, 777, 1199};
  for (std::size_t i = 0; i < 1200; ++i) {
    auto entry = cookie("c" + std::to_string(i));
    if (bad.contains(i)) {
      switch (i % 6) {
        case 0: entry["value"] = "semi;colon"; break;
        case 5: entry["sameSite"] = "Sometimes"; break;
        case 1: entry["path"] = "relative"; break;
        case 2: entry["domain"] = "bad domain"; break;
        case 3: entry["httpOnly"] = "yes"; break;
        default: entry["nonsense"] = true; break;
      }
    }
    mixed.push_back(std::move(entry));
  }
  const auto partial =
      host.result("cookies.import", Json{{"profile", "Mixed"}, {"cookies", Json(mixed)}});
  check(partial.at("imported") == Json(static_cast<std::int64_t>(1200 - bad.size())) &&
            partial.at("refused") == Json(static_cast<std::int64_t>(bad.size())),
        "an import counts what the engine took and refused");
  check(jar(service, "saved-Mixed").size() == 1200 - bad.size(),
        "every good cookie arrived, and none of the bad");

  // Every cookie refused.
  Json::array hopeless;
  for (int i = 0; i < 3; ++i) hopeless.push_back(Json{{"name", "x"}, {"value", "y"}});
  const auto none = host.result("cookies.import",
                                Json{{"profile", "Hopeless"}, {"cookies", Json(hopeless)}});
  check(none.at("imported") == Json(0) && none.at("refused") == Json(3),
        "an import where every cookie is bad adds nothing and says so");

  // An import has no size limit of its own: a large one goes in batches.
  Json::array huge;
  for (int i = 0; i < 20001; ++i) huge.push_back(cookie("bulk" + std::to_string(i)));
  const auto bulk =
      host.result("cookies.import", Json{{"profile", "Huge"}, {"cookies", Json(huge)}});
  check(bulk.at("imported") == Json(20001) && bulk.at("refused") == Json(0),
        "a large import is taken whole");
  check(jar(service, "saved-Huge").size() == 20001, "and every cookie arrives");
}

void no_saved_profiles() {
  Service service(binary, engine, "nosaved");
  std::ofstream(service.profile() + "/no-saved-profiles") << "1";
  require(ok(service.start()), "start");
  Client client(service, Client::host("stuck", Json{{"profile", "Work"}}));
  check(profile_of(client.hello()) == "Work", "the binding itself needs no engine");
  check(code(client.call("tabs.open")) == "profile_unavailable",
        "an engine that can't keep saved profiles refuses the tab, plainly");
  check(tab_count(client) == 0, "and no tab is left behind");
  check(code(client.call("cookies.import",
                         Json{{"profile", "Work"}, {"cookies", Json::array{cookie("a")}}})) ==
            "profile_unavailable",
        "an import into a saved profile is refused the same way");
  check(ok(client.call("cookies.import",
                       Json{{"profile", "default"}, {"cookies", Json::array{cookie("a")}}})),
        "the default profile still takes an import");
  Client plain(service, Client::host("unstuck"));
  const int page = page_of(plain.result("tabs.open"));
  check(page > 0, "tabs in the default profile still open");
}

// A hello naming another profile, arriving while the owner's first tab is
// still opening, is refused as if the tab were open: otherwise the tab would
// land in one profile and the owner in another.
void switch_while_opening() {
  Service service(binary, engine, "opening");
  require(ok(service.start()), "start");
  Client opener(service, Client::host("racer", Json{{"profile", "Work"}}));
  require(ok(opener.hello()), "hello");
  std::ofstream(service.profile() + "/slow-new-page") << "1";
  Json opened;
  std::thread opening([&] { opened = opener.call("tabs.open"); });
  const bool reached = eventually(
      [&] {
        for (const auto& made : context_actions(service, "create"))
          if (made.contains("profile") && made.at("profile") == Json("Work")) return true;
        return false;
      },
      10s);
  Client other(service, Client::host("racer", Json{{"profile", "Home"}}));
  opening.join();
  check(reached, "the tab's profile is being opened");
  check(code(other.hello()) == "profile_in_use",
        "an owner can't change profile while its tab is opening");
  check(ok(opened) && tab_of(opener, page_of(opened.at("result"))).at("profile") == Json("Work"),
        "the tab opens in the profile it was asked in");
  Client later(service, Client::host("racer"));
  check(profile_of(later.hello()) == "Work", "and the owner is still in it");
  std::filesystem::remove(service.profile() + "/slow-new-page");
  opener.call("tabs.close", Json{{"page", page_of(opened.at("result"))}});
  check(eventually([&] { return tab_count(opener) == 0; }, 10s), "the tab closes");
  Client moved(service, Client::host("racer", Json{{"profile", "Home"}}));
  check(profile_of(moved.hello()) == "Home", "with it closed, the owner can change profile");
}

void engine_dies_mid_import() {
  Service service(binary, engine, "dying-import");
  require(ok(service.start()), "start");
  Client host(service, Client::host("doomed"));
  Json::array list;
  for (int i = 0; i < 700; ++i) list.push_back(cookie("ok" + std::to_string(i)));
  list.push_back(Json{{"name", "__engine_exit__"}, {"value", "x"}, {"domain", ".a.test"}, {"path", "/"}});
  for (int i = 0; i < 100; ++i) list.push_back(cookie("after" + std::to_string(i)));
  check(code(host.call("cookies.import", Json{{"profile", "default"}, {"cookies", Json(list)}})) ==
            "engine_exited",
        "an engine that dies mid-import is reported, not counted as refusals");
  check(eventually([&] { return !std::filesystem::exists(service.socket()); }, 10s),
        "and the session withdraws");
  service.mark_stopped();
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: session_profiles_test SERVICE FAKE_ENGINE\n";
    return 2;
  }
  binary = argv[1];
  engine = argv[2];
  try {
    {
      Service service(binary, engine, "profiles");
      require(ok(service.start()), "start");
      std::cerr << "-- binding\n";
      binding(service);
      std::cerr << "-- shared_profiles\n";
      shared_profiles(service);
      std::cerr << "-- wrong_names\n";
      wrong_names(service);
      std::cerr << "-- incognito\n";
      incognito(service);
      std::cerr << "-- import_cookies\n";
      import_cookies(service);
    }
    std::cerr << "-- no_saved_profiles\n";
    no_saved_profiles();
    std::cerr << "-- switch_while_opening\n";
    switch_while_opening();
    std::cerr << "-- engine_dies_mid_import\n";
    engine_dies_mid_import();
  } catch (const std::exception& error) {
    std::cerr << "ERROR: " << error.what() << " (after: " << last_check << ")\n";
    return 1;
  }
  if (failures) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "session_profiles_test: all checks passed\n";
  return 0;
}
