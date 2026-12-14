// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/random.h>
#endif
#include "include/cef_browser.h"
#include "include/cef_request_context.h"
#include "include/cef_resource_handler.h"
#include "include/cef_scheme.h"
#include "credentials/credential_ready.h"

inline constexpr const char* kSuiteCutInitScheme = "suitecut-init";
inline constexpr const char* kSuiteCutInitSnapshotURL = "suitecut-init://registry/snapshot";
inline void RegisterSuiteCutInitScheme(CefRawPtr<CefSchemeRegistrar> registrar) {
  registrar->AddCustomScheme(kSuiteCutInitScheme,
                             CEF_SCHEME_OPTION_STANDARD | CEF_SCHEME_OPTION_SECURE |
                                 CEF_SCHEME_OPTION_CORS_ENABLED | CEF_SCHEME_OPTION_CSP_BYPASSING |
                                 CEF_SCHEME_OPTION_FETCH_ENABLED);
}
// The renderer's bootstrap XHR runs in the page's main world, so the request
// context alone cannot tell it from page script. Each context therefore has a
// random key that reaches the renderer only in CEF extra_info, which page
// script cannot read. The bootstrap sends it as a text/plain POST body: that
// needs no CORS preflight, and no page API (Resource Timing, Performance
// observers) exposes request bodies, as it would a URL query.
inline constexpr size_t kSuiteCutInitKeyBytes = 32;
// From the OS CSPRNG. Without one there is no safe key, so the engine stops.
inline std::string SuiteCutInitNewKey() {
  static constexpr char digits[] = "0123456789abcdef";
  unsigned char bytes[kSuiteCutInitKeyBytes];
  if (getentropy(bytes, sizeof(bytes))) {
    std::fputs("suitecut: getentropy failed; cannot create an init scheme key\n", stderr);
    std::abort();
  }
  std::string key;
  key.reserve(kSuiteCutInitKeyBytes * 2);
  for (const auto byte : bytes) {
    key.push_back(digits[byte >> 4]);
    key.push_back(digits[byte & 0xf]);
  }
  return key;
}
inline bool SuiteCutInitKeyMatches(std::string_view expected, std::string_view presented) {
  if (expected.empty() || expected.size() != presented.size()) return false;
  unsigned char difference = 0;
  for (size_t index = 0; index < expected.size(); ++index)
    difference |= static_cast<unsigned char>(expected[index] ^ presented[index]);
  return !difference;
}
// The body of a POST that is exactly one key-sized byte element, else empty.
inline std::string SuiteCutInitPresentedKey(CefRefPtr<CefRequest> request) {
  if (!request || request->GetMethod() != "POST") return {};
  const auto post = request->GetPostData();
  if (!post || post->GetElementCount() != 1) return {};
  CefPostData::ElementVector elements;
  post->GetElements(elements);
  if (elements.size() != 1 || elements.front()->GetType() != PDE_TYPE_BYTES) return {};
  const size_t size = elements.front()->GetBytesCount();
  if (size != kSuiteCutInitKeyBytes * 2) return {};
  std::string bytes(size, '\0');
  elements.front()->GetBytes(size, bytes.data());
  return bytes;
}
// Browser-owned immutable snapshots, published on UI and read on IO. Factories
// bind CefRequestContext identity and the context's key; page-supplied IDs
// never select data.
class SuiteCutInitSnapshotStore : public std::enable_shared_from_this<SuiteCutInitSnapshotStore> {
 public:
  struct Lease {
    std::shared_ptr<const std::string> text;
    std::shared_ptr<SuiteCutInitSnapshotStore> store;
    ~Lease() {
      if (store && text) store->Release(text->size());
    }
  };
  bool Set(int id, CefRefPtr<CefRequestContext> context, std::string text) {
    return SetOwned(id, std::move(context), std::make_shared<const std::string>(std::move(text)));
  }
  bool SetOwned(int id, CefRefPtr<CefRequestContext> context,
                std::shared_ptr<const std::string> text) {
    if (!text) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    const auto old = snapshots_.find(id);
    const size_t previous = old == snapshots_.end() ? 0 : old->second.text->size();
    // The handler streams the text, so no Chromium message bounds its size.
    // Allocate a new map node before changing accounting or accepted bytes.
    auto slot = old;
    if (slot == snapshots_.end())
      slot = snapshots_.emplace(id, Snapshot{nullptr, nullptr, SuiteCutInitNewKey()}).first;
    const auto next = bytes_ - previous + text->size();
    // The key lives as long as the context: renderers keep the one they got.
    slot->second.context = std::move(context);
    slot->second.text = std::move(text);
    bytes_ = next;
    return true;
  }
  void Drop(int id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = snapshots_.find(id);
    if (found != snapshots_.end()) {
      bytes_ -= found->second.text->size();
      snapshots_.erase(found);
    }
  }
  std::shared_ptr<Lease> Get(int id, CefRefPtr<CefRequestContext> actual) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = snapshots_.find(id);
    if (found == snapshots_.end() || !actual || !found->second.context->IsSame(actual))
      return nullptr;
    // Leases share the snapshot's text, so concurrent readers cost no bytes.
    ++leases_;
    lease_bytes_ += found->second.text->size();
    auto lease = std::make_shared<Lease>();
    lease->text = found->second.text;
    lease->store = shared_from_this();
    return lease;
  }
  std::string Key(int id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = snapshots_.find(id);
    return found == snapshots_.end() ? std::string{} : found->second.key;
  }
  bool Authorized(int id, CefRefPtr<CefRequestContext> actual, std::string_view presented) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = snapshots_.find(id);
    return found != snapshots_.end() && actual && found->second.context->IsSame(actual) &&
           SuiteCutInitKeyMatches(found->second.key, presented);
  }
  void Diagnostics(size_t& bytes, size_t& leases, size_t& lease_bytes) const {
    std::lock_guard<std::mutex> lock(mutex_);
    bytes = bytes_;
    leases = leases_;
    lease_bytes = lease_bytes_;
  }

 private:
  void Release(size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    --leases_;
    lease_bytes_ -= bytes;
  }
  struct Snapshot {
    CefRefPtr<CefRequestContext> context;
    std::shared_ptr<const std::string> text;
    std::string key;
  };
  mutable std::mutex mutex_;
  std::map<int, Snapshot> snapshots_;
  size_t bytes_ = 0, leases_ = 0, lease_bytes_ = 0;
};
class SuiteCutInitSnapshotHandler : public CefResourceHandler {
 public:
  explicit SuiteCutInitSnapshotHandler(std::shared_ptr<SuiteCutInitSnapshotStore::Lease> lease)
      : lease_(std::move(lease)) {}
  bool Open(CefRefPtr<CefRequest>, bool& handle_request, CefRefPtr<CefCallback>) override {
    handle_request = true;
    return true;
  }
  void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& length, CefString&) override {
    response->SetStatus(lease_ ? 200 : 403);
    response->SetMimeType("application/json");
    CefResponse::HeaderMap headers;
    headers.emplace("Cache-Control", "no-store");
    headers.emplace("Access-Control-Allow-Origin", "*");
    response->SetHeaderMap(headers);
    length = lease_ ? lease_->text->size() : 0;
  }
  bool Read(void* data, int capacity, int& read, CefRefPtr<CefResourceReadCallback>) override {
    read = lease_ ? static_cast<int>(
                        std::min<size_t>(std::max(capacity, 0), lease_->text->size() - offset_))
                  : 0;
    if (!read) return false;
    std::memcpy(data, lease_->text->data() + offset_, read);
    offset_ += read;
    return true;
  }
  void Cancel() override { lease_.reset(); }

 private:
  std::shared_ptr<SuiteCutInitSnapshotStore::Lease> lease_;
  size_t offset_ = 0;
  IMPLEMENT_REFCOUNTING(SuiteCutInitSnapshotHandler);
};
// A private empty startup document. Identity is checked by the owning factory;
// no author content, external request or per-page user token is involved.
class SuiteCutSettingsDocumentHandler : public CefResourceHandler {
 public:
  bool Open(CefRefPtr<CefRequest>, bool& handled, CefRefPtr<CefCallback>) override {
    handled = true;
    return true;
  }
  void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& length, CefString&) override {
    response->SetStatus(200);
    response->SetMimeType("text/html");
    CefResponse::HeaderMap headers;
    headers.emplace("Cache-Control", "no-store");
    headers.emplace("Content-Security-Policy", "default-src 'none'");
    response->SetHeaderMap(headers);
    length = sizeof(document_) - 1;
  }
  bool Read(void* data, int capacity, int& read, CefRefPtr<CefResourceReadCallback>) override {
    read =
        static_cast<int>(std::min<size_t>(std::max(capacity, 0), sizeof(document_) - 1 - offset_));
    if (!read) return false;
    std::memcpy(data, document_ + offset_, read);
    offset_ += read;
    return true;
  }
  void Cancel() override {}

 private:
  inline static constexpr char document_[] =
      "<!doctype html><html><head></head><body></body></html>";
  size_t offset_ = 0;
  IMPLEMENT_REFCOUNTING(SuiteCutSettingsDocumentHandler);
};
class SuiteCutInitSnapshotFactory : public CefSchemeHandlerFactory {
 public:
  SuiteCutInitSnapshotFactory(std::shared_ptr<SuiteCutInitSnapshotStore> store, int context,
                              std::shared_ptr<suitecut::CredentialReadiness> ready = nullptr)
      : store_(std::move(store)), context_(context), ready_(std::move(ready)) {}
  CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                       const CefString&, CefRefPtr<CefRequest> request) override {
    const auto store = store_.lock();
    if (!store || !browser || !frame || !request) return new SuiteCutInitSnapshotHandler(nullptr);
    const auto url = request->GetURL().ToString();
    const auto actual = browser->GetHost()->GetRequestContext();
    // The startup document is a navigation, so it carries no key; it is empty.
    if (request->GetMethod() == "GET" && url == "suitecut-init://registry/settings-document") {
      if (store->Get(context_, actual)) return new SuiteCutSettingsDocumentHandler();
      return new SuiteCutInitSnapshotHandler(nullptr);
    }
    // Everything else answers only the renderer's own bootstrap.
    if (!store->Authorized(context_, actual, SuiteCutInitPresentedKey(request)))
      return new SuiteCutInitSnapshotHandler(nullptr);
    if (ready_ && url == "suitecut-init://registry/credentials-ready")
      return new suitecut::CredentialReadyHandler(ready_, browser->GetIdentifier(), actual);
    if (ready_ && url == "suitecut-init://registry/settings-bootstrap")
      return new suitecut::CredentialBootstrapHandler(ready_, browser->GetIdentifier(), actual);
    return new SuiteCutInitSnapshotHandler(
        url == kSuiteCutInitSnapshotURL ? store->Get(context_, actual) : nullptr);
  }

 private:
  std::weak_ptr<SuiteCutInitSnapshotStore> store_;
  int context_;
  std::shared_ptr<suitecut::CredentialReadiness> ready_;
  IMPLEMENT_REFCOUNTING(SuiteCutInitSnapshotFactory);
};
