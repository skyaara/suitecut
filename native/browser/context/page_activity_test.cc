// SPDX-License-Identifier: MIT
#include "context/page_activity.h"

#include <cassert>

using suitecut::PageActivity;

int main() {
  PageActivity page;
  assert(!page.Changed());
  assert(page.Now() == PageActivity::State{});

  // Typing lasts until a new document, whatever a look at the page says.
  page.Written();
  assert(page.Now().edited && page.Changed() && !page.Changed());
  page.Looked({false, false, false});
  assert(page.Now().edited && !page.Changed());
  page.Document();
  assert(!page.Now().edited && page.Changed());

  // A look holds until the next one.
  page.Looked({true, true, true});
  assert(page.Now() == (PageActivity::State{true, true, true}));
  assert(page.Known() == PageActivity::State{});
  page.Looked({});
  assert(page.Now() == PageActivity::State{});

  // CEF says when a capture ends; neither a document nor a look does.
  page.Captures(true);
  page.Document();
  page.Looked({});
  assert(page.Now().capturing);
  page.Captures(false);
  assert(!page.Now().capturing);

  // Requests that write, until they end; a redirect may make one a read.
  page.Began("1", "GET");
  assert(!page.Sending());
  page.Began("2", "POST");
  page.Began("3", "PUT");
  assert(page.Sending());
  page.Began("2", "GET");
  assert(page.Sending());
  page.Ended("3");
  assert(!page.Sending());
  page.Began("4", "DELETE");
  page.Document();
  assert(!page.Sending());

  // A new document does not end a trace.
  page.Traced("Tracing.start");
  page.Document();
  assert(page.Tracing());
  page.Traced("Profiler.stop");
  assert(page.Tracing());
  page.Traced("Tracing.end");
  assert(!page.Tracing());

  const auto writes = PageActivity::KeyWrites;
  assert(writes("keyDown", "a", "a", 0));
  assert(writes("keyDown", "A", "A", 8));
  assert(writes("char", "", "a", 0));
  assert(writes("keyDown", "Enter", "\r", 0));
  assert(writes("rawKeyDown", "Backspace", "", 0));
  assert(writes("keyDown", " ", " ", 0));
  assert(!writes("keyUp", "a", "a", 0));
  assert(!writes("keyDown", "Tab", "\t", 0));
  assert(!writes("rawKeyDown", "ArrowDown", "", 0));
  assert(!writes("rawKeyDown", "Shift", "", 8));
  assert(!writes("rawKeyDown", "Meta", "", 4));
  assert(writes("rawKeyDown", "v", "", 4));
  assert(writes("rawKeyDown", "V", "", 2));
  assert(writes("rawKeyDown", "z", "", 4));
  assert(!writes("rawKeyDown", "c", "", 4));
  assert(!writes("rawKeyDown", "a", "", 2));
  assert(!writes("rawKeyDown", "ArrowDown", "", 4));
}
