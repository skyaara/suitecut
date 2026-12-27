// SPDX-License-Identifier: MIT
// The certificate a page was loaded with, for a host that shows it, and a
// loopback server's refused certificate, which the host may accept
// (context/local_certificates.h). Host events only.
#include "page/source.h"

#include "include/cef_navigation_entry.h"
#include "include/cef_ssl_info.h"
#include "include/cef_ssl_status.h"
#include "include/cef_x509_certificate.h"

namespace suitecut::browser {
namespace {
// Milliseconds since the Unix epoch; CefBaseTime counts microseconds since 1601.
double UnixMs(const CefBaseTime& time) {
  return static_cast<double>((time.val - 11644473600000000LL) / 1000);
}

std::string Fingerprint(const CefRefPtr<CefX509Certificate>& certificate) {
  const auto der = certificate ? certificate->GetDEREncoded() : nullptr;
  if (!der || !der->GetSize()) return "";
  std::vector<uint8_t> bytes(der->GetSize());
  if (der->GetData(bytes.data(), bytes.size(), 0) != bytes.size()) return "";
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  if (!EVP_Digest(bytes.data(), bytes.size(), digest, &size, EVP_sha256(), nullptr)) return "";
  static constexpr char kHex[] = "0123456789abcdef";
  std::string hex;
  for (unsigned i = 0; i < size; ++i) {
    hex += kHex[digest[i] >> 4];
    hex += kHex[digest[i] & 15];
  }
  return hex;
}

Dict Principal(const CefRefPtr<CefX509CertPrincipal>& principal) {
  auto fields = CefDictionaryValue::Create();
  std::vector<CefString> organizations;
  if (principal) principal->GetOrganizationNames(organizations);
  fields->SetString("name", principal ? principal->GetDisplayName() : CefString());
  fields->SetString("commonName", principal ? principal->GetCommonName() : CefString());
  fields->SetString("organization", organizations.empty() ? CefString() : organizations.front());
  return fields;
}

// Null when there is no certificate, or none that can be read.
Dict CertificateFields(const CefRefPtr<CefX509Certificate>& certificate, bool trusted) {
  const auto sha256 = Fingerprint(certificate);
  if (sha256.empty()) return nullptr;
  auto fields = CefDictionaryValue::Create();
  fields->SetDictionary("subject", Principal(certificate->GetSubject()));
  fields->SetDictionary("issuer", Principal(certificate->GetIssuer()));
  fields->SetDouble("validFrom", UnixMs(certificate->GetValidStart()));
  fields->SetDouble("expires", UnixMs(certificate->GetValidExpiry()));
  fields->SetString("sha256", sha256);
  fields->SetBool("trusted", trusted);
  return fields;
}

const char* Protocol(cef_ssl_version_t version) {
  switch (version) {
    case SSL_CONNECTION_VERSION_SSL2:
      return "SSL 2";
    case SSL_CONNECTION_VERSION_SSL3:
      return "SSL 3";
    case SSL_CONNECTION_VERSION_TLS1:
      return "TLS 1.0";
    case SSL_CONNECTION_VERSION_TLS1_1:
      return "TLS 1.1";
    case SSL_CONNECTION_VERSION_TLS1_2:
      return "TLS 1.2";
    case SSL_CONNECTION_VERSION_TLS1_3:
      return "TLS 1.3";
    case SSL_CONNECTION_VERSION_QUIC:
      return "QUIC";
    default:
      return "";
  }
}

struct Address {
  std::string scheme, host, port;
};
Address AddressOf(const CefString& url) {
  CefURLParts parts;
  if (!CefParseURL(url, parts)) return {};
  return {CefString(&parts.scheme).ToString(), CefString(&parts.host).ToString(),
          CefString(&parts.port).ToString()};
}

class CurrentEntry : public CefNavigationEntryVisitor {
 public:
  explicit CurrentEntry(std::function<void(CefRefPtr<CefNavigationEntry>)> visit)
      : visit_(std::move(visit)) {}
  bool Visit(CefRefPtr<CefNavigationEntry> entry, bool current, int, int) override {
    if (current) visit_(entry);
    return !current;
  }

 private:
  std::function<void(CefRefPtr<CefNavigationEntry>)> visit_;
  IMPLEMENT_REFCOUNTING(CurrentEntry);
};
}  // namespace

std::string OriginOf(const CefString& url) {
  const auto address = AddressOf(url);
  if (address.scheme == "https")
    return suitecut::LocalCertificates::Origin(address.host, address.port);
  if (address.scheme != "http") return "";
  return "http://" + address.host +
         (address.port.empty() || address.port == "80" ? "" : ":" + address.port);
}

auto Source::VisitCurrentEntry(std::function<void(CefRefPtr<CefNavigationEntry>)> visit) -> void {
  browser_->GetHost()->GetNavigationEntries(new CurrentEntry(std::move(visit)), true);
}

// Sends the certificate of the document the main frame shows, when it is not
// what was sent last. Read once the document has committed: CEF's visible
// entry can already be the next navigation's, so this reads the committed one
// and only believes it about the origin the frame has.
auto Source::ReportCertificate() -> void {
  if (!HostEventsEnabled() || !browser_ || closing_page_) return;
  if (load_failed_) return SendCertificate("", nullptr, nullptr);
  VisitCurrentEntry(
      [self = CefRefPtr<Source>(this)](CefRefPtr<CefNavigationEntry> entry) {
        if (!self->browser_ || self->closing_page_ || self->load_failed_) return;
        const auto frame = self->browser_->GetMainFrame();
        if (!frame) return;
        const auto origin = OriginOf(frame->GetURL());
        Dict certificate, connection;
        const auto status = entry && entry->IsValid() && origin.starts_with("https:") &&
                                    OriginOf(entry->GetURL()) == origin
                                ? entry->GetSSLStatus()
                                : nullptr;
        if (status && status->IsSecureConnection()) {
          certificate = CertificateFields(status->GetX509Certificate(),
                                          !CefIsCertStatusError(status->GetCertStatus()));
          connection = CefDictionaryValue::Create();
          connection->SetString("protocol", Protocol(status->GetSSLVersion()));
        }
        self->SendCertificate(origin, certificate, certificate ? connection : nullptr);
      });
}

auto Source::SendCertificate(const std::string& origin, Dict certificate, Dict connection) -> void {
  const bool has = certificate != nullptr;
  auto fields = CefDictionaryValue::Create();
  fields->SetString("origin", origin);
  if (certificate)
    fields->SetDictionary("certificate", certificate);
  else
    fields->SetNull("certificate");
  if (connection)
    fields->SetDictionary("connection", connection);
  else
    fields->SetNull("connection");
  auto json = Json(fields);
  if (json == certificate_sent_) return;
  // A new page has none until it says otherwise.
  const bool first = certificate_sent_.empty();
  certificate_sent_ = std::move(json);
  if (!first || has) HostEvent("certificate", fields);
}

// CEF asks about main-frame documents only; a subresource's certificate error
// is refused without asking.
auto Source::OnCertificateError(CefRefPtr<CefBrowser> browser, cef_errorcode_t code,
                                const CefString& url, CefRefPtr<CefSSLInfo> info,
                                CefRefPtr<CefCallback> callback) -> bool {
  if (context_settings_ && context_settings_->ignore_https_errors.value_or(false)) {
    callback->Continue();
    return true;
  }
  if (auto tab = AdoptedTab(browser))
    return tab->OnCertificateError(browser, code, url, info, callback);
  refused_certificate_ = {};
  if (!HostEventsEnabled() || !info) return false;
  const auto address = AddressOf(url);
  const auto fields = CertificateFields(info->GetX509Certificate(), false);
  if (address.scheme != "https" || !fields) return false;
  RefusedCertificate refused;
  refused.url = url.ToString();
  refused.host = address.host;
  refused.origin = suitecut::LocalCertificates::Origin(address.host, address.port);
  refused.sha256 = fields->GetString("sha256").ToString();
  refused.local = suitecut::LocalCertificates::Loopback(address.host);
  refused.certificate = fields;
  if (refused.local &&
      engine_.local_certificates().Accepted(engine_.contexts()->ContextId(page_id_), refused.host,
                                            refused.origin, refused.sha256)) {
    callback->Continue();
    return true;
  }
  refused_certificate_ = std::move(refused);
  return false;
}

// What a loaderror says of the certificate this page was refused for. A load
// that failed for another reason, such as a server that has stopped, ends that
// refusal: there is nothing to accept any more.
auto Source::DescribeRefusedCertificate(ErrorCode code, const std::string& url, Dict fields)
    -> void {
  // Chromium numbers its certificate errors -200 to -299.
  if (code > -200 || code <= -300) refused_certificate_ = {};
  if (!refused_certificate_.certificate || refused_certificate_.url != url) return;
  fields->SetString("origin", refused_certificate_.origin);
  fields->SetDictionary("certificate", refused_certificate_.certificate->Copy(false));
  fields->SetBool("acceptable", refused_certificate_.local);
}

// Chromium allows a certificate for every port of its host once it is
// accepted for one. Before another origin on that host loads, it forgets, and
// the engine is asked about that one too.
auto Source::RecheckLocalCertificate(const CefString& url) -> void {
  if (!HostEventsEnabled()) return;
  const auto address = AddressOf(url);
  if (address.scheme != "https") return;
  const int context = engine_.contexts()->ContextId(page_id_);
  if (!engine_.local_certificates().OtherOrigin(
          context, address.host, suitecut::LocalCertificates::Origin(address.host, address.port)))
    return;
  if (const auto cef = engine_.contexts()->RequestContext(page_id_))
    cef->ClearCertificateExceptions(nullptr);
}

// {"command":"host","action":"certificate","origin":...,"sha256":...}: the
// person accepts the certificate this page was just refused for.
auto Source::AcceptCertificate(int id, Dict message) -> void {
  const auto& refused = refused_certificate_;
  if (!refused.certificate || message->GetString("origin") != refused.origin ||
      message->GetString("sha256") != refused.sha256) {
    Complete(id, false, "This page was not refused that certificate for that origin");
    return;
  }
  if (!refused.local) {
    Complete(id, false, "Only a loopback server's certificate can be accepted");
    return;
  }
  engine_.local_certificates().Accept(engine_.contexts()->ContextId(page_id_), refused.host,
                                      refused.origin, refused.sha256);
  Complete(id, true);
}
}  // namespace suitecut::browser
