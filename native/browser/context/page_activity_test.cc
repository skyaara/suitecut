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
  page.Looked({false, false, false}, 1);
  assert(page.Now().edited && !page.Changed());
  page.Document();
  assert(!page.Now().edited && page.Changed());

  // A look holds until the next one.
  page.Looked({true, true, true}, 1);
  assert(page.Now() == (PageActivity::State{true, true, true}));
  assert(page.Known() == PageActivity::State{});
  page.Looked({}, 1);
  assert(page.Now() == PageActivity::State{});

  // CEF says when a capture ends; neither a document nor a look does.
  page.Captures(true);
  page.Document();
  page.Looked({}, 1);
  assert(page.Now().capturing);
  page.Captures(false);
  assert(!page.Now().capturing);

  // Requests that write, until they end; a redirect may make one a read.
  page.Began("", "1", "GET", "main", "A");
  assert(!page.Sending(100, 1));
  page.Began("", "2", "POST", "main", "A");
  page.Began("", "3", "PUT", "main", "A");
  assert(page.Sending(100, 1));
  page.Began("", "2", "GET", "main", "A");
  assert(page.Sending(100, 1));
  page.Ended("", "3");
  assert(!page.Sending(100, 1));
  // An answer that goes on counts, and one the page ignores does not for long.
  page.Began("", "3", "POST", "main", "A");
  page.Answered("", "3", 1000);
  page.Answered("", "other", 5000);
  assert(page.Sending(100, 1099) && !page.Sending(100, 1100));
  page.Answered("", "3", 1100);
  assert(page.Sending(100, 1199));
  page.Ended("", "3");
  assert(!page.Sending(100, 1100));
  // The same id in another session is another request.
  page.Began("worker", "4", "DELETE", "", "");
  page.Ended("", "4");
  assert(page.Sending(100, 1));
  page.SessionEnded("worker");
  assert(!page.Sending(100, 1));

  // What a document left unanswered goes with it, and nothing else does.
  page.Began("", "5", "POST", "child", "B");
  page.FrameShows("other", "", false);
  page.FrameShows("child", "B", false);
  assert(page.Sending(100, 1));
  page.FrameShows("child", "C", false);
  assert(!page.Sending(100, 1));
  page.Began("", "6", "POST", "child", "C");
  page.FrameShows("child", "", false);
  assert(!page.Sending(100, 1));
  page.Began("", "7", "POST", "child", "C");
  page.Began("worker", "8", "POST", "", "");
  page.FrameShows("main", "D", true);
  assert(!page.Sending(100, 1));
  // A new document may send before the browser hears that it is there.
  page.Began("", "9", "POST", "main", "E");
  page.FrameShows("main", "E", true);
  page.Document();
  assert(page.Sending(100, 1));
  page.RendererGone();
  assert(!page.Sending(100, 1));

  // A frame's document that another process serves ends in that one's session.
  page.Began("", "7", "POST", "frame", "seven");
  page.Moved("", "child", "7");
  page.Ended("", "7");
  assert(page.Sending(100, 1));
  page.Ended("child", "7");
  assert(!page.Sending(100, 1));

  // A sound counts for a while after it, however it was heard.
  constexpr double kMinute = 60'000;
  assert(!page.SoundedWithin(kMinute, 1));
  page.Sounded(1000);
  // The app hears of it at once.
  assert(page.Now().audible && page.Changed());
  assert(page.SoundedWithin(kMinute, 999 + kMinute) &&
         !page.SoundedWithin(kMinute, 1000 + kMinute));
  // Nothing says when it ends, so it lasts to the first look that hears none.
  page.Looked({}, 240'000);
  assert(page.SoundedWithin(kMinute, 299'999) && !page.SoundedWithin(kMinute, 300'000));
  page.Looked({}, 400'000);
  assert(!page.SoundedWithin(kMinute, 400'001));
  page.Looked({true, false, false}, 500'000);
  page.Looked({}, 700'000);
  assert(page.SoundedWithin(kMinute, 759'999) && !page.SoundedWithin(kMinute, 760'000));
  // A search for a player that no document holds: at once for a sound, then now and then.
  assert(!page.SearchDue(800'000));
  page.Sounded(800'000);
  assert(page.Sounding() && page.SearchDue(800'000));
  page.Searched(800'000);
  page.Looked({true, false, false}, 800'000);
  assert(!page.SearchDue(800'000 + PageActivity::kSearchMs - 1));
  assert(page.SearchDue(800'000 + PageActivity::kSearchMs));
  page.Sounded(801'000);
  assert(page.SearchDue(801'000));
  page.Looked({}, 801'000);
  assert(!page.Sounding() && !page.SearchDue(900'000));
  page.Sounded(5000);
  page.Document();
  assert(!page.SoundedWithin(kMinute, 5001));

  constexpr double kSettle = 5'000;
  // A title or icon that changes unseen, once the page has settled.
  page.Loading(true, 1000);
  page.Shows("title", "Loading", true, 1000);
  page.Loading(false, 2000);
  page.Shows("title", "Inbox", true, 2000 + kSettle - 1);
  assert(!page.ChangedUnseen(kSettle));
  page.Shows("title", "Inbox", true, 9000);
  assert(!page.ChangedUnseen(kSettle));
  page.Shows("title", "Inbox (1)", false, 9000);
  assert(!page.ChangedUnseen(kSettle));
  page.Shows("title", "Inbox (2)", true, 9000);
  assert(page.ChangedUnseen(kSettle));
  page.Seen();
  assert(!page.ChangedUnseen(kSettle));
  page.Shows("icon", "/new.png", true, 9000);
  assert(page.ChangedUnseen(kSettle));
  page.Document();
  assert(!page.ChangedUnseen(kSettle));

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
