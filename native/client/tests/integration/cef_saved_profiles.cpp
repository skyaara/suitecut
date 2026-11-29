// SPDX-License-Identifier: MIT
// Saved profiles against the real engine: a context created with `profile`
// keeps cookies (persistent and session) and localStorage across a relaunch
// of the same persistent profile; one context at a time has it, and one
// opened again after the first closed has its data; pages open in it;
// the default profile, another saved profile and an off-the-record context
// see none of it, and a cookie added to the default profile stays there; the folder is 0700; and the engine refuses bad names, a
// folder that is a link, and saved profiles on a launch with no persistent
// profile.
//
// This is the case cpp.saved-profiles of tests/cef, which CI runs on Linux
// and macOS. Its manifest entry asks for the 28 checks every volume gives;
// two more run only where the volume ignores case.
//
// usage: suitecut-native-cef_saved_profiles ENGINE OUT_DIR
// Writes OUT_DIR/results.json; OUT_DIR/run holds the profiles and stays
// only when a check fails.
#include "suitecut/browser.hpp"
#include "posix_fixture.hpp"
#include <arpa/inet.h>
#include <sys/stat.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>
using suitecut::Json;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {
// One page on 127.0.0.1, so localStorage has an http origin.
class Server {
 public:
  Server() {
    socket_ = suitecut_test::socket();
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (socket_ < 0 || bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) ||
        listen(socket_, 16))
      throw std::runtime_error("Cannot start the page server");
    socklen_t size = sizeof(address);
    if (getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &size))
      throw std::runtime_error("Cannot read the page server's port");
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] { Serve(); });
  }
  ~Server() {
    stopped_ = true;
    if (thread_.joinable()) thread_.join();
    if (socket_ >= 0) ::close(socket_);
  }
  std::string Url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/"; }

 private:
  void Serve() {
    while (!stopped_) {
      const int client = suitecut_test::accept(socket_);
      if (client < 0) continue;
      char request[4096];
      (void)recv(client, request, sizeof(request), 0);
      const std::string body = "<!doctype html><title>saved profile</title>";
      const auto response =
          "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\nContent-Length: " +
          std::to_string(body.size()) + "\r\n\r\n" + body;
      (void)send(client, response.data(), response.size(), 0);
      ::close(client);
    }
  }
  int socket_ = -1;
  unsigned port_ = 0;
  std::atomic_bool stopped_{false};
  std::thread thread_;
};

Json report{{"ok", false}, {"checks", Json::array{}}};
void check(bool condition, const std::string& what) {
  report["checks"].as_array().push_back(Json{{"check", what}, {"ok", condition}});
  if (!condition) throw std::runtime_error("Failed: " + what);
}
template <typename F>
bool refused(F&& call) {
  try {
    call();
  } catch (const std::exception&) {
    return true;
  }
  return false;
}
std::set<std::string> names(const Json& cookies) {
  std::set<std::string> out;
  const auto& list = cookies.is_array() ? cookies : cookies.at("cookies");
  for (const auto& cookie : list.as_array()) out.insert(cookie.at("name").as_string());
  return out;
}
Json default_cookies(suitecut::Browser& browser) {
  auto packet = browser.transport()->call_json(
      Json{{"command", "context"},
           {"action", "cookies"},
           {"params", Json{{"contextId", 1}}}},
      10s);
  return suitecut::response_json(packet);
}
suitecut::Browser launch(const std::string& engine, const std::string& profile) {
  suitecut::LaunchOptions options;
  options.executable = engine;
  options.profile = profile;
  // A persistent profile otherwise asks the system for its Safe Storage key,
  // which can prompt: the login Keychain on macOS, a desktop's keyring on
  // Linux. Chromium's test keychain and its plain store never ask.
#if defined(__APPLE__)
  options.arguments = {"--use-mock-keychain"};
#else
  options.arguments = {"--password-store=basic"};
#endif
  options.width = 640;
  options.height = 480;
  return suitecut::Browser::launch(options);
}
const Json kCookies = Json::array{
    Json{{"name", "kept"},
         {"value", "persistent"},
         {"domain", "saved.test"},
         {"path", "/"},
         {"expires", 4102444800.0},
         {"httpOnly", true},
         {"secure", true},
         {"sameSite", "Lax"}},
    Json{{"name", "session"}, {"value", "until-close"}, {"domain", "saved.test"}, {"path", "/"}}};
}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const auto out = fs::absolute(argv[2]);
  fs::create_directories(out);
  const auto root = out / "run";
  fs::remove_all(root);
  const auto profile = root / "profile";
  fs::create_directories(profile);
  try {
    Server server;
    {
      auto browser = launch(argv[1], profile.string());
      auto work = browser.new_context(Json{{"profile", "Work"}});
      work.add_cookies(kCookies);
      const auto folder = profile / "SuiteCut-Work";
      check(fs::is_directory(folder), "the saved profile has its own folder");
      struct stat info{};
      check(::stat(folder.c_str(), &info) == 0 && (info.st_mode & 0777) == 0700,
            "the profile's folder is 0700");
      check(names(work.cookies()) == std::set<std::string>{"kept", "session"},
            "the context has its cookies");
      // One context per saved profile at a time: a second would take the
      // first's page hookup in their shared Chrome profile.
      check(refused([&] { browser.new_context(Json{{"profile", "Work"}}); }),
            "a second context of an open saved profile is refused");
      work.close();
      // Where the volume ignores case (macOS by default), another spelling
      // is the same folder, so the same Chrome profile: refused, open or not.
      if (fs::exists(profile / "SuiteCut-work")) {
        check(refused([&] { browser.new_context(Json{{"profile", "work"}}); }),
              "a name differing only in case is refused where it is the same folder");
        check(refused([&] { browser.new_context(Json{{"profile", "WORK"}}); }),
              "in any spelling");
      }
      work = browser.new_context(Json{{"profile", "Work"}});
      check(names(work.cookies()) == std::set<std::string>{"kept", "session"},
            "a context opened again on the profile has its cookies");
      auto home = browser.new_context(Json{{"profile", "Home"}});
      check(names(home.cookies()).empty(), "another saved profile has none");
      auto incognito = browser.new_context();
      check(names(incognito.cookies()).empty(), "an off-the-record context has none");
      check(names(default_cookies(browser)).empty(), "the default profile has none");
      auto home_page = home.new_page();
      auto page = work.new_page();
      page.set_timeout(15s);
      page.navigate(server.Url());
      page.evaluate("localStorage.setItem('napdock','kept'),1");
      check(page.evaluate("localStorage.getItem('napdock')") == Json("kept"),
            "localStorage is set in the saved profile");

      for (const auto& bad : {std::string(""), std::string("../Default"), std::string("a/b"),
                              std::string(".."), std::string("dot.ted"), std::string(65, 'x'),
                              std::string("sp ace")})
        check(refused([&] { browser.new_context(Json{{"profile", bad}}); }),
              "the engine refuses the profile name '" + bad + "'");
      check(refused([&] { browser.new_context(Json{{"profile", 7}}); }),
            "the engine refuses a profile that isn't a string");
      const auto elsewhere = root / "elsewhere";
      fs::create_directories(elsewhere);
      fs::create_directory_symlink(elsewhere, profile / "SuiteCut-Linked");
      check(refused([&] { browser.new_context(Json{{"profile", "Linked"}}); }),
            "the engine refuses a profile folder that is a link");
      check(fs::is_empty(elsewhere), "and writes nothing where the link points");
      // The default profile takes cookies of its own, as an import into it adds them.
      browser.add_default_cookies(Json::array{Json{{"name", "default-only"},
                                                   {"value", "1"},
                                                   {"domain", "saved.test"},
                                                   {"path", "/"},
                                                   {"expires", 4102444800.0}}});
      check(names(default_cookies(browser)) == std::set<std::string>{"default-only"},
            "a cookie added to the default profile is there");
      check(names(work.cookies()) == std::set<std::string>{"kept", "session"},
            "and not in the saved profile");
      browser.close();
    }
    check(fs::exists(profile / "SuiteCut-Work" / "Cookies"),
          "the saved profile's cookies are on disk in its folder");
    {
      auto browser = launch(argv[1], profile.string());
      auto work = browser.new_context(Json{{"profile", "Work"}});
      check(names(work.cookies()) == std::set<std::string>{"kept", "session"},
            "after a relaunch the saved profile still has both cookies");
      auto page = work.new_page();
      page.set_timeout(15s);
      page.navigate(server.Url());
      check(page.evaluate("localStorage.getItem('napdock')") == Json("kept"),
            "and its localStorage");
      check(names(default_cookies(browser)) == std::set<std::string>{"default-only"},
            "the default profile has its own cookie and none of the saved profile's");
      auto home = browser.new_context(Json{{"profile", "Home"}});
      check(names(home.cookies()).empty(), "nor does the other saved profile");
      browser.close();
    }
    {
      auto browser = launch(argv[1], "");
      check(refused([&] { browser.new_context(Json{{"profile", "Work"}}); }),
            "an engine with no persistent profile refuses saved profiles");
      check(names(browser.new_context().cookies()).empty(),
            "and still makes off-the-record contexts");
      browser.close();
    }
    report["ok"] = true;
  } catch (const std::exception& error) {
    report["error"] = error.what();
  }
  // The profiles are evidence only of a failure. A passing run leaves its
  // report alone, so tests/cef keeps no browser profile per attempt.
  if (report.at("ok") == Json(true)) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  std::ofstream(out / "results.json") << report.dump() << '\n';
  std::cout << report.dump() << '\n';
  return report.at("ok") == Json(true) ? 0 : 1;
}
