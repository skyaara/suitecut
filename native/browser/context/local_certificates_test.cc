// SPDX-License-Identifier: MIT
#include "local_certificates.h"

#include <cassert>

using suitecut::LocalCertificates;

int main() {
  for (const auto* host :
       {"localhost", "app.localhost", "a.b.localhost", "127.0.0.1", "127.8.9.250", "[::1]", "::1"})
    assert(LocalCertificates::Loopback(host));
  // Names that only look local, and other machines on the network.
  for (const auto* host : {"",
                           "example.com",
                           "localhost.example.com",
                           "notlocalhost",
                           ".localhost",
                           "localhost.",
                           "127.example.com",
                           "127.0.0.1.example.com",
                           "127.0.0",
                           "127.0.0.1.2",
                           "127..0.1",
                           "127.0.0.1.",
                           "128.0.0.1",
                           "10.0.0.1",
                           "192.168.1.2",
                           "0.0.0.0",
                           "[::]",
                           "[::2]",
                           "[::ffff:127.0.0.1]",
                           "1127.0.0.1",
                           "127.0.0.x"})
    assert(!LocalCertificates::Loopback(host));

  assert(LocalCertificates::Origin("localhost", "") == "https://localhost");
  assert(LocalCertificates::Origin("localhost", "443") == "https://localhost");
  assert(LocalCertificates::Origin("[::1]", "8443") == "https://[::1]:8443");

  LocalCertificates certificates;
  const std::string host = "localhost", origin = "https://localhost:3000",
                    other = "https://localhost:4000";
  assert(!certificates.Accepted(2, host, origin, "aa"));
  assert(!certificates.OtherOrigin(2, host, origin));
  certificates.Accept(2, host, origin, "aa");
  assert(certificates.Accepted(2, host, origin, "aa"));
  // Another certificate, port, host or context was not accepted.
  assert(!certificates.Accepted(2, host, origin, "bb"));
  assert(!certificates.Accepted(2, host, other, "aa"));
  assert(!certificates.Accepted(2, "app.localhost", "https://app.localhost:3000", "aa"));
  assert(!certificates.Accepted(3, host, origin, "aa"));
  // Only a second origin on the same host needs Chromium's memory cleared.
  assert(!certificates.OtherOrigin(2, host, origin));
  assert(certificates.OtherOrigin(2, host, other));
  assert(!certificates.OtherOrigin(2, "app.localhost", "https://app.localhost:3000"));
  assert(!certificates.OtherOrigin(3, host, other));
  // A server's new certificate can be accepted beside its old one.
  certificates.Accept(2, host, origin, "bb");
  assert(certificates.Accepted(2, host, origin, "aa"));
  assert(certificates.Accepted(2, host, origin, "bb"));

  certificates.Drop(2);
  assert(!certificates.Accepted(2, host, origin, "aa"));
  assert(!certificates.OtherOrigin(2, host, other));
}
