// SPDX-License-Identifier: MIT
#pragma once
// A loopback HTTP server for a browser check: each request goes to one function, on a thread of
// its own, so that an answer can take its time. POSIX only.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

class HttpFixture {
 public:
  struct Reply {
    int status = 200;
    std::string type = "text/html; charset=utf-8", body, headers = {};
  };
  using Handler = std::function<Reply(const std::string& method, const std::string& path)>;
  explicit HttpFixture(Handler handler) : handler_(std::move(handler)) {
    listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    auto* raw = reinterpret_cast<sockaddr*>(&address);
    if (listener_ < 0 || ::bind(listener_, raw, size) || ::listen(listener_, 64) ||
        ::getsockname(listener_, raw, &size)) {
      if (listener_ >= 0) ::close(listener_);
      throw std::runtime_error("Cannot start the loopback fixture");
    }
    port_ = ntohs(address.sin_port);
    accepting_ = std::thread([this] { accept(); });
  }
  HttpFixture(const HttpFixture&) = delete;
  HttpFixture& operator=(const HttpFixture&) = delete;
  ~HttpFixture() {
    stopping_ = true;
    ::shutdown(listener_, SHUT_RDWR);
    ::close(listener_);
    accepting_.join();
    {
      std::lock_guard lock(mutex_);
      for (const int client : clients_) ::shutdown(client, SHUT_RDWR);
    }
    for (auto& worker : workers_) worker.join();
  }
  std::string origin() const { return "http://127.0.0.1:" + std::to_string(port_); }

 private:
  void accept() {
    while (!stopping_) {
      const int client = ::accept(listener_, nullptr, nullptr);
      if (client < 0) return;
#ifdef SO_NOSIGPIPE
      const int on = 1;
      ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
      std::lock_guard lock(mutex_);
      clients_.push_back(client);
      workers_.emplace_back([this, client] { serve(client); });
    }
  }
  void serve(int client) {
    std::string request;
    char buffer[4096];
    std::size_t head = std::string::npos, body = 0;
    while (head == std::string::npos || request.size() < head + 4 + body) {
      const auto n = ::recv(client, buffer, sizeof buffer, 0);
      if (n <= 0) break;
      request.append(buffer, static_cast<std::size_t>(n));
      if (head == std::string::npos && (head = request.find("\r\n\r\n")) != std::string::npos) {
        auto lower = request.substr(0, head);
        for (auto& c : lower) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        if (const auto at = lower.find("content-length:"); at != std::string::npos)
          body = std::strtoul(lower.c_str() + at + 15, nullptr, 10);
      }
    }
    if (head != std::string::npos) {
      const auto space = request.find(' ');
      const auto end = request.find(' ', space + 1);
      const auto reply =
          handler_(request.substr(0, space), request.substr(space + 1, end - space - 1));
      const auto out = "HTTP/1.1 " + std::to_string(reply.status) +
                       " X\r\nContent-Type: " + reply.type +
                       "\r\nContent-Length: " + std::to_string(reply.body.size()) +
                       "\r\nConnection: close\r\n" + reply.headers + "\r\n" + reply.body;
      for (std::size_t at = 0; at < out.size();) {
        const auto n = ::send(client, out.data() + at, out.size() - at, MSG_NOSIGNAL);
        if (n <= 0) break;
        at += static_cast<std::size_t>(n);
      }
    }
    std::lock_guard lock(mutex_);
    std::erase(clients_, client);
    ::close(client);
  }
  Handler handler_;
  int listener_ = -1, port_ = 0;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::vector<int> clients_;
  std::vector<std::thread> workers_;
  std::thread accepting_;
};
