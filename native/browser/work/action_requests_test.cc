// SPDX-License-Identifier: MIT
#include "work/action_requests.h"

#include <cassert>

using suitecut::ActionRequests;

int main() {
  const std::string site = "https://a.test";
  const auto request = [](const char* method, const char* url, const char* type,
                          const char* loader = "doc") {
    return ActionRequests::Request{method, url, type, loader, false, 0, "", false, false};
  };
  ActionRequests requests;
  // Nothing is kept until someone watches.
  requests.Started("1", request("POST", "https://a.test/x", "Fetch"), site, 0, 0);
  assert(requests.List().empty() && !requests.Pending() && !requests.Current(0));

  const int watch = requests.Watch(0, {"doc"}, {"GET https://a.test/poll?since=1"});
  assert(requests.Current(watch) && !requests.Current(watch + 1));
  // Pictures and the page's own polling are not waited for; a call and a script are.
  requests.Started("p", request("GET", "https://a.test/i.png", "Image"), site, 0, 1);
  requests.Started("q", request("GET", "https://a.test/poll?since=2", "Fetch"), site, 0, 1);
  assert(!requests.Pending());
  requests.Started("2", request("POST", "https://a.test/api", "Fetch"), site, 0, 1);
  requests.Started("3", request("GET", "https://cdn.test/a.js", "Script"), site, 0, 1);
  requests.Answered("2", 201, "application/json");
  // Its body was never read: it is answered all the same.
  requests.Ended("2", "net::ERR_ABORTED");
  assert(requests.Pending());
  requests.Ended("3", "net::ERR_FAILED");
  assert(!requests.Pending());
  // A stream is answered once it has begun.
  requests.Started("4", request("GET", "https://a.test/live", "Fetch"), site, 0, 1);
  assert(requests.Pending());
  requests.Answered("4", 200, "text/event-stream");
  assert(!requests.Pending());
  // A form's POST that is sent on: both, each with its own status. The page's next document is
  // waited for, a frame's is not.
  auto post = request("POST", "https://a.test/login", "Document", "next");
  auto home = request("GET", "https://a.test/home", "Document", "next");
  requests.Started("n", home, site, 0, 1);
  assert(!requests.Pending());
  requests.Ended("n", "");
  post.page = home.page = true;
  requests.Started("m", post, site, 0, 1);
  assert(requests.Pending());
  requests.Started("m", home, site, 302, 1);
  requests.Answered("m", 200, "text/html");
  assert(requests.Pending());
  requests.Ended("m", "");
  assert(!requests.Pending());
  // Of the document that came, only calls to its own origin.
  requests.Started("5", request("GET", "https://a.test/me", "XHR", "next"), site, 0, 1);
  assert(requests.Pending());
  requests.Moved("5", "s\n5");
  requests.Ended("5", "");
  assert(requests.Pending());
  requests.Ended("s\n5", "");
  requests.Started("6", request("GET", "https://a.test.evil/me", "XHR", "next"), site, 0, 1);
  requests.Started("7", request("GET", "https://a.test/b.js", "Script", "next"), site, 0, 1);
  assert(!requests.Pending());
  const auto list = requests.List();
  assert(list.size() == 11 && list[2].status == 201 && list[2].error.empty() &&
         list[3].error == "net::ERR_FAILED");
  assert(list[6].method == "POST" && list[6].status == 302 && list[6].done);
  assert(list[7].method == "GET" && list[7].status == 200 && list[7].done);
  // A new watch forgets the last; one nobody ends stops.
  const int next = requests.Watch(10, {"doc"}, {});
  assert(!requests.Current(watch) && requests.Current(next) && requests.List().empty());
  requests.Started("8", request("GET", "https://a.test/z", "Fetch"), site, 0, 200000);
  assert(!requests.Current(next) && requests.List().empty());
}
