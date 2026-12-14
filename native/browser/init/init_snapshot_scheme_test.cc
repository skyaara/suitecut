// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "init/init_snapshot_scheme.h"
#include "include/cef_api_hash.h"
#include <cassert>
#include <cstdio>
#include <set>

// The private scheme's key gate: what a request must carry to be answered.
namespace {
CefRefPtr<CefRequest> Request(const std::string& method, const std::string* body,
                              size_t elements = 1) {
  auto request = CefRequest::Create();
  request->SetURL(kSuiteCutInitSnapshotURL);
  request->SetMethod(method);
  if (body) {
    auto post = CefPostData::Create();
    for (size_t index = 0; index < elements; ++index) {
      auto element = CefPostDataElement::Create();
      element->SetToBytes(body->size(), body->data());
      post->AddElement(element);
    }
    request->SetPostData(post);
  }
  return request;
}
}  // namespace

int main() {
  assert(cef_api_hash(CEF_API_VERSION, 0));
  int groups = 0;
  std::set<std::string> keys;
  for (int index = 0; index < 64; ++index) {
    const auto key = SuiteCutInitNewKey();
    assert(key.size() == kSuiteCutInitKeyBytes * 2);
    assert(key.find_first_not_of("0123456789abcdef") == std::string::npos);
    keys.insert(key);
  }
  assert(keys.size() == 64);
  ++groups;

  const auto key = SuiteCutInitNewKey();
  assert(SuiteCutInitKeyMatches(key, key));
  assert(!SuiteCutInitKeyMatches(key, key.substr(1)));
  assert(!SuiteCutInitKeyMatches(key, ""));
  assert(!SuiteCutInitKeyMatches("", ""));
  auto flipped = key;
  flipped.back() = flipped.back() == '0' ? '1' : '0';
  assert(!SuiteCutInitKeyMatches(key, flipped));
  ++groups;

  // Only a POST whose whole body is one key-sized byte element is read.
  assert(SuiteCutInitPresentedKey(Request("POST", &key)) == key);
  assert(SuiteCutInitPresentedKey(Request("GET", nullptr)).empty());
  assert(SuiteCutInitPresentedKey(Request("POST", nullptr)).empty());
  const std::string empty;
  assert(SuiteCutInitPresentedKey(Request("POST", &empty)).empty());
  const std::string longer = key + "0";
  assert(SuiteCutInitPresentedKey(Request("POST", &longer)).empty());
  assert(SuiteCutInitPresentedKey(Request("POST", &key, 2)).empty());
  assert(SuiteCutInitPresentedKey(nullptr).empty());
  ++groups;

  std::printf("Native init scheme key gate: %d controlled groups PASS\n", groups);
}
