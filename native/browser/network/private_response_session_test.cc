// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <limits>
#include <cassert>
#include "include/cef_api_hash.h"
#include "network/private_response_session.h"
using Collector = suitecut::NativePrivateResponseSession;
using Dict = Collector::Dict;
std::string JSON(Dict value) {
  auto wrapper = CefValue::Create();
  wrapper->SetDictionary(value->Copy(false));
  return CefWriteJSON(wrapper, JSON_WRITER_DEFAULT).ToString();
}
Dict Parse(const std::string& text) { return CefParseJSON(text, JSON_PARSER_RFC)->GetDictionary(); }
Dict Actual(const std::string& id, const std::string& type = "Other",
            const std::string& frame = "actual-frame",
            const std::string& loader = "actual-loader") {
  auto result = CefDictionaryValue::Create();
  result->SetString("requestId", id);
  result->SetString("type", type);
  result->SetString("frameId", frame);
  result->SetString("loaderId", loader);
  return result;
}
struct Harness {
  struct Sent {
    std::string method;
    Dict params;
    double deadline;
    Collector::Reply callback;
  };
  std::vector<Sent> sent;
  double now = 1;
  int fatal = 0, ready = 0;
  std::unique_ptr<Collector> collector;
  Harness() {
    collector = std::make_unique<Collector>(
        [this](const auto& method, Dict params, double deadline, Collector::Reply done) {
          sent.push_back({method, params->Copy(false), deadline, std::move(done)});
        },
        [this] { return now; }, [] {}, [this](const auto&) { ++fatal; });
  }
  void ACK(size_t index, const std::string& result) {
    auto done = std::move(sent[index].callback);
    done(true, result);
  }
  int ID(size_t index) { return Parse(sent[index].params->GetString("message"))->GetInt("id"); }
  void InnerReply(int id, const std::string& result) {
    auto message = CefDictionaryValue::Create();
    message->SetInt("id", id);
    message->SetDictionary("result", Parse(result));
    Nested(JSON(message));
  }
  void Nested(const std::string& message) {
    auto packet = CefDictionaryValue::Create();
    packet->SetString("targetId", "actual-target");
    packet->SetString("sessionId", "actual-private");
    packet->SetString("message", message);
    assert(collector->Event("Target.receivedMessageFromTarget", packet));
  }
  void Event(const std::string& method, Dict actual) {
    auto message = CefDictionaryValue::Create();
    message->SetString("method", method);
    message->SetDictionary("params", actual->Copy(false));
    Nested(JSON(message));
  }
  void Initialize() {
    assert(collector->Start(100, [this](bool ok, const auto&) {
      if (ok) ++ready;
    }));
    ACK(0, R"({"targetInfo":{"type":"page","targetId":"actual-target"}})");
    auto attached = Parse(
        R"({"sessionId":"actual-private","targetInfo":{"targetId":"actual-target","type":"page"}})");
    assert(collector->Event("Target.attachedToTarget", attached));
    ACK(1, R"({"sessionId":"actual-private"})");
    assert(sent[2].method == "Target.sendMessageToTarget");
    auto inner = Parse(sent[2].params->GetString("message"));
    assert(inner->GetString("method") == "Network.enable");
    auto settings = inner->GetDictionary("params");
    assert(settings->GetBool("enableDurableMessages") &&
           settings->GetInt("maxTotalBufferSize") == std::numeric_limits<int>::max() &&
           settings->GetInt("maxResourceBufferSize") == std::numeric_limits<int>::max());
    ACK(2, "{}");
    assert(collector->physical() == 1 && ready == 0);
    InnerReply(ID(2), "{}");
    assert(collector->ready() && ready == 1 && collector->physical() == 0);
  }
  void Admit(const std::string& id) {
    auto request = Actual(id);
    collector->Primary("Network.requestWillBeSent", request);
    Event("Network.requestWillBeSent", request);
    collector->Primary("Network.loadingFinished", request);
    Event("Network.loadingFinished", request);
  }
  void Detached() {
    auto packet = CefDictionaryValue::Create();
    packet->SetString("sessionId", "actual-private");
    assert(collector->Event("Target.detachedFromTarget", packet));
  }
};
int main() {
  assert(cef_api_hash(CEF_API_VERSION, 0));
  {
    Harness h;
    h.Initialize();
    h.Admit("genuine-id");
    bool result = false;
    assert(h.collector->Read("genuine-id", 50, [&](bool ok, const std::string& json) {
      result = ok && Parse(json)->GetString("body") == "actual bytes";
    }));
    assert(h.collector->physical() == 1);
    h.ACK(3, "{}");
    assert(!result && h.collector->physical() == 1);
    h.InnerReply(h.ID(3), R"({"body":"actual bytes","base64Encoded":false})");
    assert(result && h.collector->physical() == 0);
    // Both actual agent identities are required; matching URL is neither read nor used.
    auto left = Actual("different-frame");
    auto right = Actual("different-frame", "Other", "other-frame");
    h.collector->Primary("Network.requestWillBeSent", left);
    h.Event("Network.requestWillBeSent", right);
    h.collector->Primary("Network.loadingFinished", left);
    h.Event("Network.loadingFinished", right);
    assert(!h.collector->Read("different-frame", 50, [](bool, const auto&) { assert(false); }));
    auto doc = Actual("doc", "Document");
    h.collector->Primary("Network.requestWillBeSent", doc);
    h.Event("Network.requestWillBeSent", doc);
    assert(!h.collector->Read("doc", 50, [](bool, const auto&) { assert(false); }));
    // Shared redirect IDs are explicitly excluded from the first slice.
    h.Admit("redirect");
    auto redirect = Actual("redirect");
    redirect->SetDictionary("redirectResponse", CefDictionaryValue::Create());
    h.collector->Primary("Network.requestWillBeSent", redirect);
    assert(!h.collector->Read("redirect", 50, [](bool, const auto&) { assert(false); }));
    h.Admit("mixed-redirect");
    auto mixed = Actual("mixed-redirect", "Script");
    mixed->SetDictionary("redirectResponse", CefDictionaryValue::Create());
    h.Event("Network.requestWillBeSent", mixed);
    assert(!h.collector->Read("mixed-redirect", 50, [](bool, const auto&) { assert(false); }));
    h.Admit("omitted-repeat");
    auto omitted = Actual("omitted-repeat");
    omitted->Remove("type");
    h.collector->Primary("Network.requestWillBeSent", omitted);
    assert(!h.collector->Read("omitted-repeat", 50, [](bool, const auto&) { assert(false); }));
    // Invalid returned bytes fail honestly instead of producing a replacement.
    h.Admit("invalid");
    bool rejected = false;
    assert(h.collector->Read("invalid", 50, [&](bool ok, const auto&) { rejected = !ok; }));
    h.InnerReply(h.ID(4), R"({"body":"%%%","base64Encoded":true})");
    assert(rejected);
    // Logical expiration retains the actual inner receipt until real channel close.
    h.Admit("held");
    int expired = 0;
    assert(h.collector->Read("held", 5, [&](bool ok, const auto& error) {
      assert(!ok && error == "Private body original deadline exceeded");
      ++expired;
    }));
    h.ACK(5, "{}");
    h.now = 5;
    h.collector->Tick(5);
    assert(expired == 0 && h.collector->physical() == 1 &&
           h.sent.back().method == "Target.detachFromTarget");
    h.ACK(6, "{}");
    assert(expired == 0 && h.collector->physical() == 1);
    h.Detached();
    assert(expired == 1 && h.collector->physical() == 0 && h.collector->records() == 0);
  }
  // No record or concurrent-read cap per collector.
  {
    Harness h;
    h.Initialize();
    for (int i = 0; i < 200; ++i) h.Admit("request" + std::to_string(i));
    assert(h.collector->records() == 200);
    int callbacks = 0;
    for (int i = 0; i < 9; ++i)
      assert(h.collector->Read("request" + std::to_string(i), 50, [&](bool ok, const auto&) {
        assert(!ok);
        ++callbacks;
      }));
    h.collector->Tick(30001);
    assert(h.collector->records() == 0 && h.collector->physical() == 9 && callbacks == 0);
    h.collector->ActualClose();
    assert(callbacks == 9);
  }
  // Records expire in the order they were made, each 30 s after its own start,
  // whether a tick or a later event retires them.
  {
    Harness h;
    h.Initialize();
    h.Admit("first");
    h.now = 10000;
    h.Admit("second");
    h.now = 20000;
    h.Admit("third");
    h.collector->Tick(30000);
    assert(h.collector->records() == 3);
    h.collector->Tick(30001);
    assert(h.collector->records() == 2);
    h.now = 40001;
    h.Admit("fourth");
    assert(h.collector->records() == 2);
    h.collector->Tick(50001);
    assert(h.collector->records() == 1);
    h.collector->ActualClose();
    assert(h.collector->records() == 0);
  }
  {
    Harness h;
    h.Initialize();
    h.Admit("outer-expired");
    int calls = 0;
    assert(h.collector->Read("outer-expired", 5, [&](bool ok, const auto& error) {
      assert(!ok && error == "Private body original deadline exceeded");
      ++calls;
    }));
    h.now = 5;
    h.collector->Tick(5);
    auto outer = std::move(h.sent[3].callback);
    outer(false, "Native network command deadline expired");
    assert(h.collector->physical() == 1 && calls == 0);
    h.ACK(4, "{}");
    assert(h.collector->physical() == 1 && calls == 0);
    h.Detached();
    assert(h.collector->physical() == 0 && calls == 1);
  }
  {
    Harness h;
    h.Initialize();
    h.Admit("outer-late-before-tick");
    int calls = 0;
    assert(h.collector->Read("outer-late-before-tick", 5, [&](bool ok, const auto& error) {
      assert(!ok && error == "Private body original deadline exceeded");
      ++calls;
    }));
    h.now = 5;
    auto outer = std::move(h.sent[3].callback);
    outer(false, "Native network command deadline expired");
    assert(h.collector->physical() == 1 && calls == 0);
    h.InnerReply(h.ID(3), R"({"body":"actual late inner response","base64Encoded":false})");
    assert(calls == 1 && h.collector->physical() == 0);
    h.Detached();
  }
  {
    Harness h;
    bool failure = false;
    assert(h.collector->Start(5, [&](bool ok, const auto&) { failure = !ok; }));
    h.ACK(0, R"({"targetInfo":{"type":"page","targetId":"actual-target"}})");
    h.now = 5;
    auto attach = std::move(h.sent[1].callback);
    attach(false, "Native network command deadline expired");
    assert(failure && h.fatal == 1 && Collector::Sessions() == 1);
    h.collector->ActualClose();
    assert(Collector::Sessions() == 0);
  }
  {
    Harness h;
    assert(h.collector->Start(5, [](bool ok, const auto&) { assert(!ok); }));
    h.ACK(0, R"({"targetInfo":{"type":"page","targetId":"actual-target"}})");
    h.now = 5;
    auto attach = std::move(h.sent[1].callback);
    attach(false, "Native network command deadline expired");
    assert(h.fatal == 1 && Collector::Sessions() == 1);
    auto observed = Parse(
        R"({"sessionId":"actual-private","targetInfo":{"targetId":"actual-target","type":"page"}})");
    assert(h.collector->Event("Target.attachedToTarget", observed));
    assert(h.sent[2].method == "Target.detachFromTarget");
    h.ACK(2, "{}");
    assert(Collector::Sessions() == 1);
    h.Detached();
    assert(Collector::Sessions() == 0);
  }
  {
    Harness h;
    h.Initialize();
    auto request = Actual("terminal-race");
    h.collector->Primary("Network.requestWillBeSent", request);
    h.collector->Primary("Network.loadingFinished", request);
    bool completed = false;
    assert(h.collector->Read("terminal-race", 50, [&](bool ok, const auto&) { completed = ok; }));
    assert(h.collector->waiting() == 1 && h.collector->physical() == 0);
    h.Event("Network.requestWillBeSent", request);
    assert(h.collector->waiting() == 1);
    h.Event("Network.loadingFinished", request);
    assert(h.collector->waiting() == 0 && h.collector->physical() == 1);
    h.ACK(3, "{}");
    assert(!completed);
    h.InnerReply(h.ID(3), R"({"body":"genuine","base64Encoded":false})");
    assert(completed);
  }
  {
    Harness h;
    h.Initialize();
    auto request = Actual("unsent-expiry");
    h.collector->Primary("Network.requestWillBeSent", request);
    h.collector->Primary("Network.loadingFinished", request);
    bool expired = false;
    assert(h.collector->Read("unsent-expiry", 5, [&](bool ok, const auto&) { expired = !ok; }));
    const auto sent = h.sent.size();
    h.now = 5;
    h.collector->Tick(5);
    assert(expired && h.collector->waiting() == 0 && h.collector->physical() == 0 &&
           h.sent.size() == sent && h.collector->ready());
    h.Event("Network.requestWillBeSent", request);
    h.Event("Network.loadingFinished", request);
    assert(h.sent.size() == sent);
  }
  {
    Harness h;
    h.Initialize();
    auto request = Actual("mismatch-while-waiting");
    h.collector->Primary("Network.requestWillBeSent", request);
    h.collector->Primary("Network.loadingFinished", request);
    bool invalid = false;
    assert(h.collector->Read("mismatch-while-waiting", 50,
                             [&](bool ok, const auto&) { invalid = !ok; }));
    const auto sent = h.sent.size();
    h.Event("Network.requestWillBeSent",
            Actual("mismatch-while-waiting", "Other", "different-frame"));
    assert(invalid && h.collector->waiting() == 0 && h.sent.size() == sent);
  }
  {
    std::vector<std::unique_ptr<Harness>> owners;
    for (int i = 0; i < 8; ++i) {
      auto h = std::make_unique<Harness>();
      h->Initialize();
      owners.push_back(std::move(h));
    }
    for (int i = 0; i < 4; ++i)
      for (int n = 0; n < 128; ++n) owners[i]->Admit("global" + std::to_string(n));
    assert(Collector::Records() == 512);
    owners[4]->Admit("over-global");
    assert(owners[4]->collector->records() == 1);
    // No browser-wide record or session cap.
    Harness extra;
    assert(extra.collector->Start(100, [](bool, const auto&) {}));
    assert(Collector::Sessions() == 9);
    owners.clear();
  }
  {
    std::vector<std::unique_ptr<Harness>> owners;
    for (int i = 0; i < 5; ++i) {
      auto h = std::make_unique<Harness>();
      h->Initialize();
      h->Admit("shared-bounded");
      owners.push_back(std::move(h));
    }
    for (int i = 0; i < 4; ++i)
      for (int n = 0; n < 8; ++n)
        assert(owners[i]->collector->Read("shared-bounded", 50, [](bool, const auto&) {}));
    assert(Collector::Physical() == 32);
    assert(owners[4]->collector->Read("shared-bounded", 50, [](bool, const auto&) {}));
    assert(Collector::Physical() == 33);
    owners[0]->collector->ActualClose();
    assert(Collector::Physical() == 25);
    owners.clear();
  }
  {
    Harness h;
    assert(h.collector->Start(5, [&](bool ok, const auto&) {
      assert(!ok);
      h.collector.reset();
    }));
    h.now = 5;
    auto* actual = h.collector.get();
    assert(!actual->Read("expired", 100, [](bool, const auto&) { assert(false); }));
    assert(!h.collector);
  }
  {
    Harness h;
    h.Initialize();
    h.Admit("destroy-in-reply");
    assert(h.collector->Read("destroy-in-reply", 50, [&](bool ok, const auto&) {
      assert(ok);
      h.collector.reset();
    }));
    h.InnerReply(h.ID(3), R"({"body":"real","base64Encoded":false})");
    assert(!h.collector);
  }

  {
    Harness h;
    h.Initialize();
    auto image = Actual("real-image", "Image");
    h.collector->Primary("Network.requestWillBeSent", image);
    h.Event("Network.requestWillBeSent", image);
    h.collector->Primary("Network.loadingFinished", image);
    h.Event("Network.loadingFinished", image);
    bool exact = false;
    assert(h.collector->Read("real-image", 50, [&](bool ok, const auto& json) {
      exact = ok && Parse(json)->GetString("body") == "R0lGODlhAQABAAAAACw=";
    }));
    h.ACK(3, "{}");
    assert(!exact && h.collector->physical() == 1);
    h.InnerReply(h.ID(3), R"({"body":"R0lGODlhAQABAAAAACw=","base64Encoded":true})");
    assert(exact && h.collector->physical() == 0);
  }
  {
    Harness h;
    h.Initialize();
    auto primary = Actual("mismatched-kind", "Image"),
         secondary = Actual("mismatched-kind", "Other");
    h.collector->Primary("Network.requestWillBeSent", primary);
    h.Event("Network.requestWillBeSent", secondary);
    h.collector->Primary("Network.loadingFinished", primary);
    h.Event("Network.loadingFinished", secondary);
    const auto sent = h.sent.size();
    assert(!h.collector->Read("mismatched-kind", 50, [](bool, const auto&) { assert(false); }));
    assert(h.sent.size() == sent);
  }
  {
    Harness h;
    h.Initialize();
    auto image = Actual("late-private-image", "Image");
    h.collector->Primary("Network.requestWillBeSent", image);
    h.collector->Primary("Network.loadingFinished", image);
    bool exact = false;
    assert(h.collector->Read("late-private-image", 50, [&](bool ok, const auto&) { exact = ok; }));
    assert(h.collector->waiting() == 1);
    h.Event("Network.requestWillBeSent", image);
    h.Event("Network.loadingFinished", image);
    assert(h.collector->waiting() == 0 && h.collector->physical() == 1);
    h.InnerReply(h.ID(3), R"({"body":"R0lGODlhAQABAAAAACw=","base64Encoded":true})");
    assert(exact);
  }
  {
    Harness h;
    h.Initialize();
    auto image = Actual("image-type-repeat", "Image");
    h.collector->Primary("Network.requestWillBeSent", image);
    h.Event("Network.requestWillBeSent", image);
    auto changed = Actual("image-type-repeat", "Other");
    h.Event("Network.requestWillBeSent", changed);
    h.collector->Primary("Network.loadingFinished", image);
    h.Event("Network.loadingFinished", image);
    assert(!h.collector->Read("image-type-repeat", 50, [](bool, const auto&) { assert(false); }));
  }
  {
    Harness h;
    h.Initialize();
    for (const std::string type : {"Document", "Script", "Font", "Stylesheet", "XHR", "Fetch"}) {
      auto excluded = Actual("excluded-" + type, type);
      h.collector->Primary("Network.requestWillBeSent", excluded);
      h.Event("Network.requestWillBeSent", excluded);
      h.collector->Primary("Network.loadingFinished", excluded);
      h.Event("Network.loadingFinished", excluded);
      assert(!h.collector->Read("excluded-" + type, 50, [](bool, const auto&) { assert(false); }));
    }
    assert(h.collector->records() == 0);
  }
  assert(Collector::Physical() == 0 && Collector::Sessions() == 0 && Collector::Records() == 0 &&
         Collector::Waiting() == 0);
}
