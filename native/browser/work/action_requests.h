// SPDX-License-Identifier: MIT
#pragma once

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace suitecut {

// The requests a page starts from a moment on, for a caller that acts on the page and then wants to
// know what the action set off: which requests changed something on a server, which failed, and
// which are still without their answer. Nothing is recorded until someone watches, and a watch
// nobody ends stops by itself after the longest a command can last.
//
// Waited for are the page's next document, the calls and scripts of the documents that were there
// when the watch began, and of a document that came since the calls to its own origin: what a
// page's own script asked for decides what it shows next, while pictures, beacons and streams do
// not. A request like one that was already under way is the page's own business (it polls) and is
// not waited for either.
class ActionRequests {
 public:
  static constexpr double kLongestMs = 120000;
  struct Request {
    std::string method, url, type, loader;
    bool page = false;  // the main frame's next document
    int status = 0;
    std::string error;
    bool done = false, waited = false;
  };

  // `loaders` are the documents there now, `active` the requests under way ("METHOD url").
  int Watch(double now, std::set<std::string> loaders, std::set<std::string> active) {
    requests_.clear();
    order_.clear();
    loaders_ = std::move(loaders);
    active_.clear();
    for (const auto& request : active) active_.insert(Place(request));
    until_ = now + kLongestMs;
    return ++watch_;
  }
  bool Current(int watch) const { return watch == watch_ && until_ > 0; }
  void End() {
    until_ = 0;
    requests_.clear();
    order_.clear();
  }

  // `origin` is the main document's as it is now. `redirect` is the status of the answer that sent
  // the request on, when this is a request of the same key going to its next address.
  void Started(const std::string& key, Request request, const std::string& origin, int redirect,
               double now) {
    if (until_ <= 0) return;
    if (now >= until_) {
      End();
      return;
    }
    if (const auto known = requests_.find(key); known != requests_.end()) {
      // The request that was sent on has its answer; the next address is a request of its own.
      known->second.status = redirect;
      known->second.done = true;
      auto kept = requests_.extract(known);
      kept.key() = key + "\n" + std::to_string(order_.size());
      for (auto& entry : order_)
        if (entry == key) entry = kept.key();
      requests_.insert(std::move(kept));
    }
    const bool call = request.type == "XHR" || request.type == "Fetch";
    request.waited =
        request.page ||
        (!active_.contains(Place(request.method + " " + request.url)) &&
         (loaders_.contains(request.loader)
              ? call || request.type == "Script"
              : call && !origin.empty() && request.url.starts_with(origin) &&
                    (request.url.size() == origin.size() || request.url[origin.size()] == '/')));
    order_.push_back(key);
    requests_.emplace(key, std::move(request));
  }
  void Answered(const std::string& key, int status, std::string_view mime) {
    const auto found = requests_.find(key);
    if (found == requests_.end()) return;
    found->second.status = status;
    if (mime == "text/event-stream") found->second.done = true;  // it stays open by design
  }
  void Ended(const std::string& key, const std::string& error) {
    const auto found = requests_.find(key);
    if (found == requests_.end()) return;
    found->second.done = true;
    // A fetch whose body the page does not read ends as aborted once it has its answer.
    if (error != "net::ERR_ABORTED" || !found->second.status) found->second.error = error;
  }
  void Moved(const std::string& from, const std::string& to) {
    auto found = requests_.extract(from);
    if (found.empty() || requests_.contains(to)) return;
    found.key() = to;
    requests_.insert(std::move(found));
    for (auto& entry : order_)
      if (entry == from) entry = to;
  }

  bool Pending() const {
    for (const auto& [key, request] : requests_)
      if (request.waited && !request.done) return true;
    return false;
  }
  // In the order they started.
  std::vector<Request> List() const {
    std::vector<Request> out;
    for (const auto& key : order_)
      if (const auto found = requests_.find(key); found != requests_.end())
        out.push_back(found->second);
    return out;
  }

 private:
  static std::string Place(const std::string& request) {
    return request.substr(0, request.find_first_of("?#"));
  }
  int watch_ = 0;
  double until_ = 0;
  std::map<std::string, Request> requests_;
  std::vector<std::string> order_;
  std::set<std::string> loaders_, active_;
};

}  // namespace suitecut
