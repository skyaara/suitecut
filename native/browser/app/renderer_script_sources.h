// SPDX-License-Identifier: MIT
#pragma once
#include <array>
namespace suitecut {
struct NativeRendererScriptSource {
  const char* name;
  const char* source;
};
// The suitecut-init requests below run in the page's main world before any
// author script. Each source evaluates to a function that the renderer calls
// with the context key from extra_info, so the key is in no script source.
// The scheme answers only a POST whose body is that key (see
// init/init_snapshot_scheme.h); a page's own request gets 403.
inline constexpr NativeRendererScriptSource kNativeIdentityScript{
    "suitecut:initial-document-identity",
    "(function(key){const r=new "
    "XMLHttpRequest();r.open('POST','suitecut-init://registry/"
    "settings-bootstrap',false);r.send(key);if(r.status!==200)throw Error('Native initial identity "
    "unavailable');return r.responseText==='true';})"};
inline constexpr NativeRendererScriptSource kNativeEvidenceScript{
    "suitecut:initial-document-evidence",
    "({url:location.href,state:document.readyState,length:history.length})"};
// The pre-author debugger pause can fill this function-local slot from
// the browser-owned snapshot. No global binding or web request is needed in
// restricted documents. var is deliberately hoisted before the first pause.
// Uncaptured documents retain the existing synchronous transport.
inline constexpr NativeRendererScriptSource kNativeSnapshotScript{
    "suitecut:init-snapshot",
    "(function(key){var nativeSnapshot;if(typeof nativeSnapshot==='string')return "
    "nativeSnapshot;const request=new "
    "XMLHttpRequest();request.open('POST','suitecut-init://registry/"
    "snapshot',false);request.send(key);if(request.status!==200)throw Error('Native init snapshot "
    "request failed: '+request.status);return request.responseText;})"};
// Local children select the native snapshot registry shared with their
// parent. Keep a distinct fallback identity: they must not acquire a pristine
// main-world factory or issue synchronous loads while the parent is paused.
inline constexpr NativeRendererScriptSource kNativeLocalChildSnapshotScript{
    "suitecut:init-snapshot-local-child", "void 0"};
template <class Frame>
const NativeRendererScriptSource& NativeSnapshotScriptForFrame(const Frame& frame) {
  const auto parent = frame->GetParent();
  const auto parent_context = parent ? parent->GetV8Context() : nullptr;
  return parent_context && parent_context->IsValid() ? kNativeLocalChildSnapshotScript
                                                     : kNativeSnapshotScript;
}
inline constexpr NativeRendererScriptSource kNativeCredentialScript{
    "suitecut:credential-readiness",
    "(function(key){const r=new "
    "XMLHttpRequest();r.open('POST','suitecut-init://registry/"
    "credentials-ready',false);r.send(key);if(r.status!==200)throw Error('Native credential "
    "readiness failed: '+r.status);})"};
inline constexpr NativeRendererScriptSource kNativeEmptyScript{"suitecut:initial-empty-context",
                                                               "void 0"};
inline constexpr std::array<NativeRendererScriptSource, 6> kNativeRendererScriptSources{
    kNativeIdentityScript,           kNativeEvidenceScript,   kNativeSnapshotScript,
    kNativeLocalChildSnapshotScript, kNativeCredentialScript, kNativeEmptyScript};
}  // namespace suitecut
