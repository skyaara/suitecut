// SPDX-License-Identifier: MIT
#pragma once
// An https server on 127.0.0.1 whose certificate nothing trusts, as a
// development server's is. Two servers can show one certificate.
#include "posix_fixture.hpp"

#include <arpa/inet.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace suitecut_test {
class TestCertificate {
 public:
  TestCertificate() : key_(EVP_EC_gen("P-256"), EVP_PKEY_free), cert_(X509_new(), X509_free) {
    if (!key_ || !cert_) throw std::runtime_error("Cannot make a certificate");
    X509_set_version(cert_.get(), 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert_.get()), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert_.get()), -3600);
    X509_gmtime_adj(X509_getm_notAfter(cert_.get()), 30L * 24 * 3600);
    X509_set_pubkey(cert_.get(), key_.get());
    auto* name = X509_get_subject_name(cert_.get());
    const auto add = [&](const char* field, const char* text) {
      X509_NAME_add_entry_by_txt(name, field, MBSTRING_ASC,
                                 reinterpret_cast<const unsigned char*>(text), -1, -1, 0);
    };
    add("O", "Suitecut Tests");
    add("CN", "local.test");
    X509_set_issuer_name(cert_.get(), name);
    auto* names =
        X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1");
    if (!names) throw std::runtime_error("Cannot name the certificate");
    X509_add_ext(cert_.get(), names, -1);
    X509_EXTENSION_free(names);
    if (!X509_sign(cert_.get(), key_.get(), EVP_sha256()))
      throw std::runtime_error("Cannot sign the certificate");
  }
  std::string Sha256() const {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned size = 0;
    if (!X509_digest(cert_.get(), EVP_sha256(), digest, &size))
      throw std::runtime_error("Cannot hash the certificate");
    std::string hex;
    for (unsigned i = 0; i < size; ++i) {
      hex += "0123456789abcdef"[digest[i] >> 4];
      hex += "0123456789abcdef"[digest[i] & 15];
    }
    return hex;
  }
  EVP_PKEY* key() const { return key_.get(); }
  X509* cert() const { return cert_.get(); }

 private:
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key_;
  std::unique_ptr<X509, decltype(&X509_free)> cert_;
};

class TlsServer {
 public:
  explicit TlsServer(const TestCertificate& certificate)
      : context_(SSL_CTX_new(TLS_server_method()), SSL_CTX_free) {
    if (!context_ || SSL_CTX_use_certificate(context_.get(), certificate.cert()) != 1 ||
        SSL_CTX_use_PrivateKey(context_.get(), certificate.key()) != 1)
      throw std::runtime_error("Cannot set up TLS");
    socket_ = suitecut_test::socket();
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof address;
    if (socket_ < 0 || ::bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof address) ||
        ::listen(socket_, 16) ||
        ::getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &size))
      throw std::runtime_error("Cannot start the TLS server");
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this] {
      while (!stopped_) {
        const int client = suitecut_test::accept(socket_);
        if (client < 0) continue;
        std::lock_guard lock(mutex_);
        clients_.emplace_back([this, client] { Answer(client); });
      }
    });
  }
  ~TlsServer() {
    stopped_ = true;
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    for (auto& client : clients_)
      if (client.joinable()) client.join();
    if (socket_ >= 0) ::close(socket_);
  }
  std::string Origin(const std::string& host) const {
    return "https://" + host + ":" + std::to_string(port_);
  }
  // Requests whose page was sent: a refused certificate gets none.
  int served() const { return served_; }

 private:
  void Answer(int client) {
    timeval timeout{1, 0};
    ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    std::unique_ptr<SSL, decltype(&SSL_free)> tls(SSL_new(context_.get()), SSL_free);
    SSL_set_fd(tls.get(), client);
    if (SSL_accept(tls.get()) == 1) {
      std::string head;
      char buffer[4096];
      while (!stopped_ && head.find("\r\n\r\n") == std::string::npos) {
        const int n = SSL_read(tls.get(), buffer, sizeof buffer);
        if (n > 0) {
          head.append(buffer, static_cast<std::size_t>(n));
          continue;
        }
        const int error = SSL_get_error(tls.get(), n);
        if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) break;
      }
      if (head.find("\r\n\r\n") != std::string::npos) {
        ++served_;
        const std::string body = "<!doctype html><title>Secure local</title>";
        const auto reply =
            "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nCache-Control: no-store\r\n"
            "Connection: close\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\n\r\n" + body;
        SSL_write(tls.get(), reply.data(), static_cast<int>(reply.size()));
        SSL_shutdown(tls.get());
      }
    }
    ::close(client);
  }
  std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> context_;
  int socket_ = -1;
  unsigned port_ = 0;
  std::atomic_int served_{0};
  std::atomic_bool stopped_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::vector<std::thread> clients_;
};
}  // namespace suitecut_test
