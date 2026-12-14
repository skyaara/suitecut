# Shared native helpers

These authored DOM/ARIA script literals are used by both the CEF runtime and
external CDP/BiDi backends. They contain no CEF headers, platform implementation,
browser process state, or public SDK ABI. Keep includes within this directory.

The `native_aria_*.h` formatters are edited directly; they have no separate generator. Keep the native ARIA and reference tests passing.
