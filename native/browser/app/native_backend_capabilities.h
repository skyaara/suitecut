// SPDX-License-Identifier: MIT
#pragma once
#include "include/cef_values.h"

namespace suitecut {
inline CefRefPtr<CefDictionaryValue> NativeBackendCapabilities() {
  auto result = CefDictionaryValue::Create();
  result->SetInt("schemaVersion", 1);
  result->SetString("backend", "cef");
  result->SetBool("frameSubscription", true);
#if defined(__APPLE__)
  result->SetBool("surfaceOutput", true);
#else
  result->SetBool("surfaceOutput", false);
#endif
  return result;
}
}  // namespace suitecut
