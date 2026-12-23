/* SPDX-License-Identifier: MIT */
/* An app built with the embed.h of 0.1.0 to 0.1.2, linked to today's library:
 * the structs that have grown since are declared here as that header had them,
 * and the init functions must not write past them. embed.h itself is not
 * included, because its declarations would replace these. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct view_options {
  size_t struct_size;
  uint32_t abi_version;
  int32_t page;
  const void* sink;
  int css_width, css_height;
  int replace;
} view_options;
typedef struct pointer_event {
  size_t struct_size;
  uint32_t abi_version;
  int action;
  double x, y;
  int button;
  uint32_t click_count;
} pointer_event;
typedef struct wheel_event {
  size_t struct_size;
  uint32_t abi_version;
  double x, y, delta_x, delta_y;
} wheel_event;

#ifdef __cplusplus
extern "C" {
#endif
void sc_view_options_init(view_options* options);
void sc_pointer_event_init(pointer_event* event);
void sc_wheel_event_init(wheel_event* event);
#ifdef __cplusplus
}
#endif

static int failures = 0;
static void expect(int condition, const char* what) {
  if (condition) return;
  fprintf(stderr, "FAIL: %s\n", what);
  ++failures;
}
/* What follows the struct in the app's memory. */
typedef struct after {
  unsigned char bytes[64];
} after;
static after fresh(void) {
  after canary;
  memset(canary.bytes, 0xA5, sizeof canary.bytes);
  return canary;
}
static int untouched(const after* canary) {
  size_t i;
  for (i = 0; i < sizeof canary->bytes; ++i)
    if (canary->bytes[i] != 0xA5) return 0;
  return 1;
}

int main(void) {
  struct {
    view_options value;
    after rest;
  } view;
  struct {
    pointer_event value;
    after rest;
  } pointer;
  struct {
    wheel_event value;
    after rest;
  } wheel;
  view.rest = pointer.rest = wheel.rest = fresh();
  sc_view_options_init(&view.value);
  sc_pointer_event_init(&pointer.value);
  sc_wheel_event_init(&wheel.value);
  expect(untouched(&view.rest), "sc_view_options_init writes past the struct");
  expect(untouched(&pointer.rest), "sc_pointer_event_init writes past the struct");
  expect(untouched(&wheel.rest), "sc_wheel_event_init writes past the struct");
  expect(view.value.struct_size == sizeof view.value, "the view options' size is the app's");
  expect(pointer.value.struct_size == sizeof pointer.value,
         "the pointer event's size is the app's");
  expect(wheel.value.struct_size == sizeof wheel.value, "the wheel event's size is the app's");
  expect(pointer.value.click_count == 1 && pointer.value.button == 1 && wheel.value.delta_y == 0,
         "the defaults are set");
  if (!failures) puts("embed_first_release_test: all checks passed");
  return failures != 0;
}
