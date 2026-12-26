// SPDX-License-Identifier: MIT
// Certificates a host accepted for servers on this machine.
//
// A development server's https certificate is usually one the system does not
// trust. The engine refuses it like any other; the host may then accept that
// one certificate, for the origin that showed it, in the context (a profile's)
// that met it. Only loopback origins can be accepted, and nothing here is
// saved: a context's acceptances go with it.
#pragma once
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace suitecut {
class LocalCertificates {
 public:
  // Whether |host|, as a parsed URL spells it (lower case, an IPv4 address as
  // four decimal numbers, an IPv6 one in brackets), is this machine:
  // localhost and its subdomains, 127.0.0.0/8 and ::1.
  static bool Loopback(std::string_view host) {
    if (host == "localhost" || host == "[::1]" || host == "::1") return true;
    constexpr std::string_view kSuffix = ".localhost";
    if (host.size() > kSuffix.size() && host.ends_with(kSuffix)) return true;
    // 127.0.0.0/8: a name like 127.example.com is not in it.
    int parts = 0;
    for (std::string_view rest = host;; ++parts) {
      const auto dot = rest.find('.');
      const auto part = rest.substr(0, dot);
      if (part.empty() || part.size() > 3 ||
          !std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
      if (parts == 0 && part != "127") return false;
      if (dot == std::string_view::npos) return parts == 3;
      rest.remove_prefix(dot + 1);
    }
  }

  // An https origin, with its port only when it is not 443.
  static std::string Origin(const std::string& host, const std::string& port) {
    return "https://" + host + (port.empty() || port == "443" ? "" : ":" + port);
  }

  void Accept(int context, const std::string& host, const std::string& origin,
              const std::string& sha256) {
    accepted_[context][host][origin].insert(sha256);
  }
  bool Accepted(int context, const std::string& host, const std::string& origin,
                const std::string& sha256) const {
    const auto* origins = Host(context, host);
    if (!origins) return false;
    const auto found = origins->find(origin);
    return found != origins->end() && found->second.contains(sha256);
  }
  // Chromium remembers an accepted certificate for its host, whatever the
  // port. True when |host| has one and |origin| is not an origin it was
  // accepted for, so what Chromium remembers must go before that one loads.
  bool OtherOrigin(int context, const std::string& host, const std::string& origin) const {
    const auto* origins = Host(context, host);
    return origins && !origins->contains(origin);
  }
  void Drop(int context) { accepted_.erase(context); }

 private:
  using Origins = std::map<std::string, std::set<std::string>>;
  const Origins* Host(int context, const std::string& host) const {
    const auto found = accepted_.find(context);
    if (found == accepted_.end()) return nullptr;
    const auto origins = found->second.find(host);
    return origins == found->second.end() ? nullptr : &origins->second;
  }
  std::map<int, std::map<std::string, Origins>> accepted_;
};
}  // namespace suitecut
