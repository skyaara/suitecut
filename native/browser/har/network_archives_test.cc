// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include "include/cef_api_hash.h"
#include "har/network_archives.h"
using Archives = suitecut::NativeNetworkArchives;
using Dict = Archives::Dict;
Dict ArchiveEvent(const char* kind, const std::string& id) {
  auto event = CefDictionaryValue::Create();
  event->SetString("event", kind);
  auto request = CefDictionaryValue::Create();
  request->SetString("id", id);
  request->SetString("requestId", id);
  request->SetString("session", "actual-cdp-session");
  request->SetString("method", "GET");
  request->SetString("url", "https://native.test/" + id);
  request->SetDictionary("headers", CefDictionaryValue::Create());
  event->SetDictionary("request", request);
  if (std::string(kind) == "requestfinished") {
    auto response = CefDictionaryValue::Create();
    response->SetString("requestId", id);
    response->SetString("session", "actual-cdp-session");
    response->SetInt("status", 200);
    auto headers = CefDictionaryValue::Create();
    headers->SetString("Content-Type", "text/plain");
    response->SetDictionary("headers", headers);
    event->SetDictionary("response", response);
  }
  return event;
}
int main() {
  assert(cef_api_hash(CEF_API_VERSION, 0));
  std::vector<suitecut::NativeHARCapture::BodyReply> callbacks;
  double now = 1;
  Archives archive([&] { return now; }, [](const std::string&) { assert(false); });
  assert(archive.Attach(1, "page:actual-native-id",
                        [&](const std::string& session, const std::string& id, double deadline,
                            suitecut::NativeHARCapture::BodyReply reply) {
                          assert(session == "actual-cdp-session" && !id.empty() &&
                                 deadline == now + 30000);
                          callbacks.push_back(std::move(reply));
                        }));
  assert(!archive.Active(1) && archive.Start(1) && archive.Active(1));
  const auto observe = [&](const char* kind, const std::string& id) {
    assert(archive.Observe(1, "page:actual-native-id", ArchiveEvent(kind, id), 1700000000000));
  };
  observe("request", "one");
  observe("requestfinished", "one");
  assert(callbacks.size() == 1 && archive.recording_pending(1) == 1 && archive.physical(1) == 1);
  callbacks[0](true, {'o', 'n', 'e'}, "");
  assert(archive.Ready(1) && archive.physical(1) == 0);
  assert(archive.Export(1)->GetDictionary("log")->GetList("entries")->GetSize() == 1);
  // A body read that outlives its deadline still ends the recording's wait; its
  // late answer releases only the read.
  observe("request", "two");
  observe("requestfinished", "two");
  now = 30001;
  archive.Tick(now);
  assert(archive.recording_pending(1) == 0 && archive.physical(1) == 1 && archive.Ready(1));
  callbacks[1](true, {'l', 'a', 't', 'e'}, "");
  assert(archive.physical(1) == 0);
  // A stopped recording retains nothing.
  archive.Stop(1);
  assert(!archive.Active(1) && archive.retained_bytes() == 0);
  archive.Clear();
}
