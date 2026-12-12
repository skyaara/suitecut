// SPDX-License-Identifier: MIT
// Shared by the tracking-contract case (cef_tracking_contract.cpp): a loopback
// site that keeps a receipt of every request it answers, so a check can ask
// the server what the browser really sent instead of trusting the engine's own
// account of it. The same server is reached as two sites, 127.0.0.1 and
// localhost, so a frame of one inside a page of the other is a real
// cross-site, out-of-process frame.
#pragma once
#include "posix_fixture.hpp"
#include "suitecut/browser.hpp"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace tracking_contract {
using suitecut::Json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// What the server saw of one request.
struct Receipt {
  std::string method, path, host, contract, authorization;
  Clock::time_point arrived;
};

class Site {
 public:
  Site() {
    // localhost is ::1 as well as 127.0.0.1, so the site listens on both with one port and
    // nothing else can answer for it. A port someone else holds on ::1 is given up for
    // another; a host without IPv6 has the first listener only.
    for (int attempt = 0;; ++attempt) {
      listen4();
      bool taken = false;
      listener6_ = listen6(port_, taken);
      if (!taken) break;
      ::close(listener_);
      listener_ = -1;
      if (attempt == 8) throw std::runtime_error("Cannot find a port free on both loopbacks");
    }
    try {
      for (int i = 0; i < 12; ++i) workers_.emplace_back([this] { serve(); });
    } catch (...) {
      close();
      throw;
    }
  }
  ~Site() { close(); }
  // The page's own site and the other one.
  std::string a() const { return "http://127.0.0.1:" + std::to_string(port_); }
  std::string b() const { return "http://localhost:" + std::to_string(port_); }

  // Every receipt whose path starts with `prefix`, oldest first.
  std::vector<Receipt> seen(const std::string& prefix) const {
    std::lock_guard lock(mutex_);
    std::vector<Receipt> out;
    for (const auto& receipt : receipts_)
      if (receipt.path.starts_with(prefix)) out.push_back(receipt);
    return out;
  }
  int count(const std::string& prefix) const { return static_cast<int>(seen(prefix).size()); }
  // Requests for exactly this path and query.
  int exact(const std::string& path) const {
    std::lock_guard lock(mutex_);
    return static_cast<int>(std::count_if(receipts_.begin(), receipts_.end(),
                                          [&](const Receipt& r) { return r.path == path; }));
  }
  // Requests for exactly this path and query that have arrived, answered or not.
  int arrived(const std::string& path) const {
    std::lock_guard lock(mutex_);
    return static_cast<int>(std::count(arrivals_.begin(), arrivals_.end(), path));
  }
  // Requests whose handling threw: ones the site could not parse.
  int errors() const { return errors_.load(); }

 private:
  // Listens on 127.0.0.1, on a port the system picks.
  void listen4() {
    listener_ = suitecut_test::socket();
    if (listener_ < 0) throw std::runtime_error("Cannot create the site's listener");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof address) ||
        ::listen(listener_, 64) ||
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size)) {
      ::close(listener_);
      listener_ = -1;
      throw std::runtime_error("Cannot bind the loopback site");
    }
    port_ = ntohs(address.sin_port);
  }
  // A listener on [::1]:port, or -1: `taken` when someone else has the port there,
  // otherwise because this host has no IPv6 loopback.
  static int listen6(int port, bool& taken) {
    const int fd = suitecut_test::protect_socket(::socket(AF_INET6, SOCK_STREAM, 0), true);
    if (fd < 0) return -1;
    int only = 1;
    ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &only, sizeof only);
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_addr = in6addr_loopback;
    address.sin6_port = htons(static_cast<in_port_t>(port));
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) || ::listen(fd, 64)) {
      taken = errno == EADDRINUSE;
      ::close(fd);
      return -1;
    }
    return fd;
  }
  // The next connection on either listener; -1 when none came within 100 ms.
  int accept_any() const {
    pollfd ready[2] = {{listener_, POLLIN, 0}, {listener6_, POLLIN, 0}};
    if (::poll(ready, listener6_ < 0 ? 1 : 2, 100) <= 0) return -1;
    for (const auto& listener : ready) {
      if (!(listener.revents & POLLIN)) continue;
      const int fd = suitecut_test::protect_socket(::accept(listener.fd, nullptr, nullptr));
      if (fd >= 0) return fd;
    }
    return -1;
  }
  void close() {
    if (stopping_.exchange(true)) return;
    for (const int listener : {listener_, listener6_})
      if (listener >= 0) ::shutdown(listener, SHUT_RDWR);
    {
      std::lock_guard lock(mutex_);
      for (int client : clients_) ::shutdown(client, SHUT_RDWR);
    }
    for (auto& worker : workers_)
      if (worker.joinable()) worker.join();
    for (const int listener : {listener_, listener6_})
      if (listener >= 0) ::close(listener);
  }
  bool send_all(int fd, const std::string& data) {
    std::size_t at = 0;
    while (at < data.size() && !stopping_) {
      const auto n = ::send(fd, data.data() + at, data.size() - at, MSG_NOSIGNAL);
      if (n <= 0) return false;
      at += static_cast<std::size_t>(n);
    }
    return at == data.size();
  }
  static std::string header(const std::string& request, const std::string& name) {
    std::istringstream lines(request);
    std::string line;
    while (std::getline(lines, line)) {
      auto colon = line.find(':');
      if (colon == std::string::npos) continue;
      auto key = line.substr(0, colon);
      for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (key != name) continue;
      auto value = line.substr(colon + 1);
      while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
        value.erase(value.begin());
      if (!value.empty() && value.back() == '\r') value.pop_back();
      return value;
    }
    return {};
  }
  static std::string query(const std::string& path, const std::string& name) {
    const auto mark = path.find('?');
    if (mark == std::string::npos) return {};
    std::istringstream pairs(path.substr(mark + 1));
    std::string pair;
    while (std::getline(pairs, pair, '&'))
      if (pair.starts_with(name + "=")) return pair.substr(name.size() + 1);
    return {};
  }
  static std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
      if (c == '"' || c == '\\') out += '\\';
      out += c;
    }
    return out + "\"";
  }

  // A document of the site. `who` names it in everything it logs and
  // requests, so a check can tell one frame's record from another's.
  //
  // At load it writes one console.log and one console.warn, asks for an image
  // the site answers 404 (the browser, not the page, logs that failure), and
  // fetches /api/load?who=. Its `act(tag)` does all of that again on demand.
  // It keeps its visibility changes in `vis`, and with ?tick=1 it logs and
  // fetches /api/tick every two seconds, so a page nothing is driving still
  // produces console messages and requests.
  std::string document(const std::string& who, const std::string& frames) const {
    return "<!doctype html><meta charset=utf-8><title>" + who + "</title><body><h1>" + who +
           "</h1><script>"
           "const who=" + quoted(who) + ";"
           "console.log(who+':load-log');console.warn(who+':load-warn');"
           "window.loaded=fetch('/api/load?who='+who).then(r=>r.text());"
           "window.act=async tag=>{console.log(who+':'+tag+'-log');"
           "await new Promise(done=>{const i=new Image();i.onerror=done;i.onload=done;"
           "i.src='/missing/'+who+'-'+tag+'.png'});"
           "return (await fetch('/api/'+tag+'?who='+who)).text()};"
           "window.vis=[];document.addEventListener('visibilitychange',"
           "()=>vis.push(document.visibilityState));"
           "if(location.search.includes('tick=1'))setInterval(()=>{window.n=(window.n||0)+1;"
           "console.log(who+':tick:'+n);fetch('/api/tick?who='+who+'&n='+n)},2000);"
           "</script><img src=\"/missing/" + who + "-load.png\">" + frames + "</body>";
  }

  void handle(int fd) {
    std::string request;
    char buffer[4096];
    for (;;) {
      const auto n = ::recv(fd, buffer, sizeof buffer, 0);
      if (n <= 0) return;
      request.append(buffer, static_cast<std::size_t>(n));
      const auto end = request.find("\r\n\r\n");
      if (end != std::string::npos) {
        const auto length = header(request.substr(0, end), "content-length");
        const auto wanted =
            end + 4 + (length.empty() ? 0 : static_cast<std::size_t>(std::stoul(length)));
        if (request.size() >= wanted) break;
      }
    }
    const auto first = request.find(' '), last = request.find(' ', first + 1);
    if (first == std::string::npos || last == std::string::npos) return;
    Receipt receipt;
    receipt.method = request.substr(0, first);
    receipt.path = request.substr(first + 1, last - first - 1);
    receipt.host = header(request, "host");
    receipt.contract = header(request, "x-contract");
    receipt.authorization = header(request, "authorization");
    receipt.arrived = Clock::now();
    {
      std::lock_guard lock(mutex_);
      arrivals_.push_back(receipt.path);
    }
    const auto& path = receipt.path;
    const auto other = receipt.host.starts_with("localhost") ? a() : b();

    std::string body, type = "text/plain; charset=utf-8", extra, status = "200 OK";
    if (path.starts_with("/main")) {
      // A page with one frame of its own site and one of the other site.
      type = "text/html; charset=utf-8";
      const auto who = query(path, "who").empty() ? std::string("main") : query(path, "who");
      const std::string tick = query(path, "tick") == "1" ? "&tick=1" : "";
      body = document(who, "<iframe id=same src=\"/child?who=" + who + "-same" + tick +
                               "\"></iframe><iframe id=cross src=\"" + other +
                               "/child?who=" + who + "-cross" + tick + "\"></iframe>");
    } else if (path.starts_with("/many")) {
      // A page with ?n= frames of the other site.
      type = "text/html; charset=utf-8";
      const auto who = query(path, "who");
      std::string frames;
      const int count = std::stoi(query(path, "n"));
      for (int i = 0; i < count; ++i)
        frames += "<iframe src=\"" + other + "/child?who=" + who + "-" + std::to_string(i) +
                  "\"></iframe>";
      body = document(who, frames);
    } else if (path.starts_with("/child") || path.starts_with("/plain")) {
      type = "text/html; charset=utf-8";
      body = document(query(path, "who"), "");
    } else if (path.starts_with("/slow")) {
      // Answers after ?ms= milliseconds.
      const auto ms = query(path, "ms");
      // Sleeps in short steps so closing the site never waits for a long one.
      const auto end = Clock::now() + std::chrono::milliseconds(ms.empty() ? 1000 : std::stoi(ms));
      while (Clock::now() < end && !stopping_) std::this_thread::sleep_for(20ms);
      body = "slow";
    } else if (path.starts_with("/api/headers")) {
      type = "application/json";
      body = "{\"contract\":" + quoted(receipt.contract) + ",\"authorization\":" +
             quoted(receipt.authorization) + "}";
    } else if (path.starts_with("/api/")) {
      body = "api:" + path.substr(5);
    } else if (path.starts_with("/redirect")) {
      status = "302 Found";
      extra = "Location: /plain?who=redirected\r\n";
    } else if (path.starts_with("/status/500")) {
      status = "500 Internal Server Error";
      type = "text/html; charset=utf-8";
      body = "<!doctype html><title>broken</title>broken";
    } else if (path.starts_with("/status/404")) {
      status = "404 Not Found";
      type = "text/html; charset=utf-8";
      body = "<!doctype html><title>gone</title>gone";
    } else if (path.starts_with("/auth")) {
      // user:pass
      if (receipt.authorization == "Basic dXNlcjpwYXNz") {
        type = "text/html; charset=utf-8";
        body = document(query(path, "who").empty() ? "auth" : query(path, "who"), "");
      } else {
        status = "401 Unauthorized";
        extra = "WWW-Authenticate: Basic realm=\"contract\"\r\n";
        body = "denied";
      }
    } else if (path.starts_with("/worker.js")) {
      type = "text/javascript";
      body = "console.log('worker:load-log');"
             "fetch('/api/worker').then(r=>r.text()).then(t=>postMessage(t));";
    } else if (path.starts_with("/download")) {
      type = "application/octet-stream";
      extra = "Content-Disposition: attachment; filename=contract.bin\r\n";
      body = "contract download bytes";
    } else if (path.starts_with("/drop")) {
      // A real transport failure: the socket closes with no response.
      record(receipt);
      return;
    } else {
      status = "404 Not Found";
      body = "missing";
    }
    // Recorded before the answer leaves, so a page that has its answer finds the receipt.
    record(receipt);
    std::string head = "HTTP/1.1 " + status + "\r\nConnection: close\r\n";
    head += "Access-Control-Allow-Origin: *\r\nCache-Control: no-store\r\n" + extra;
    head += "Content-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size());
    send_all(fd, head + "\r\n\r\n" + body);
  }
  void record(const Receipt& receipt) {
    std::lock_guard lock(mutex_);
    receipts_.push_back(receipt);
  }
  void serve() {
    while (!stopping_) {
      const int fd = accept_any();
      if (fd < 0) {
        if (stopping_) return;
        continue;
      }
      // Short, so a connection that sends nothing does not hold one of the twelve workers.
      timeval timeout{2, 0};
      ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
      ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
      {
        std::lock_guard lock(mutex_);
        clients_.insert(fd);
      }
      try {
        handle(fd);
      } catch (...) {
        ++errors_;
      }
      {
        std::lock_guard lock(mutex_);
        clients_.erase(fd);
      }
      ::close(fd);
    }
  }
  int listener_ = -1, listener6_ = -1, port_ = 0;
  mutable std::mutex mutex_;
  std::set<int> clients_;
  std::vector<Receipt> receipts_;
  std::vector<std::string> arrivals_;
  std::vector<std::thread> workers_;
  std::atomic<bool> stopping_{false};
  std::atomic<int> errors_{0};
};

struct Report {
  Json json{{"ok", false}, {"checks", Json::array{}}};
  // Prefixed to every check's name: which engine configuration it ran in.
  std::string scope;
  // Set while a case is being written: a failed check is recorded and the
  // run goes on, so one run shows every failure. Never set by the harness.
  bool keep_going = false;
  int failed = 0;
  void check(bool condition, const std::string& what, const Json& detail = nullptr) {
    Json row{{"check", scope + what}, {"ok", condition}};
    if (!condition && !detail.is_null()) row["detail"] = detail;
    json["checks"].as_array().push_back(row);
    if (condition) return;
    ++failed;
    if (!keep_going) throw std::runtime_error("Failed: " + scope + what);
  }
};

// Polls `ready` until it holds or `limit` passes; true if it held.
inline bool until(std::chrono::milliseconds limit, const std::function<bool()>& ready) {
  const auto end = Clock::now() + limit;
  for (;;) {
    if (ready()) return true;
    if (Clock::now() >= end) return false;
    std::this_thread::sleep_for(50ms);
  }
}
}  // namespace tracking_contract
