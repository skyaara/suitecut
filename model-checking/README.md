# Model checking

Chromium tells the engine what a page does through several processes at once. What
one of them says stays in order; between two of them there is no order at all. A
request's headers can arrive before the request, an iframe's new process can speak
before the old one has gone, and a page can be closed in the middle of any of it.
Most of those orders come up once in thousands of page loads, on somebody else's
machine.

The programs here try them all. Each has a small model of Chromium that makes
reports and queues them, delivers the queues in every possible order to **the
engine's own class**, and checks a list of rules after every step.

| Folder                | What is checked                                                      | The engine's code                                                                          | Generated spec             |
| --------------------- | -------------------------------------------------------------------- | ------------------------------------------------------------------------------------------ | -------------------------- |
| [`frames/`](frames)   | Which DevTools session speaks for an iframe that changes its process | [`page/frame_ownership.h`](../native/browser/page/frame_ownership.h)                       | [SPEC.md](frames/SPEC.md)  |
| [`network/`](network) | What the host is told of a request, its headers, routes and logins   | [`network/network_controls.h`](../native/browser/network/network_controls.h) and its parts | [SPEC.md](network/SPEC.md) |

## Is this TLA+?

It is the same idea without the language. TLA+ is a way to write down a system and
its rules, and its checker, TLC, visits every state the description can reach. Here
the description is C++ and what is being checked is the code that ships, so there is
no second version of the engine's logic to keep in step with the first.

|                 | TLA+                             | Here                                                         |
| --------------- | -------------------------------- | ------------------------------------------------------------ |
| The system      | Written in TLA+                  | The engine's class, compiled in                              |
| Its environment | Written in TLA+                  | A small Chromium in C++                                      |
| The rules       | Invariants and temporal formulas | Checks after every step, and at the end when nothing is left |
| The search      | TLC, breadth first               | Breadth first, then random walks where that is too large     |
| Large sizes     | Simulation mode, chosen evenly   | Walks that each lean their own way, and remember new ground  |
| Is it real?     | Up to the author                 | Compared with recordings of real pages                       |

The price is that nothing here is a proof for any size, which TLA+ has a prover for.
See [what it does not show](#what-it-does-not-show).

## What is in a folder

| File                                                                       | What it is                                                                |
| -------------------------------------------------------------------------- | ------------------------------------------------------------------------- |
| `frame_ownership_test.cc`, `network_order_test.cc`                         | The model of Chromium, the rules, the search and the text of the spec     |
| `record.py`                                                                | Opens real pages in the engine and writes down what it was told, in order |
| `recordings/`                                                              | Those recordings                                                          |
| `SPEC.md`                                                                  | Written by the checker: the rules, and what the class did                 |
| [`network/plant_bugs.py`](network/plant_bugs.py), for requests only so far | Puts known bugs into the engine's code to see that each is noticed        |

## Why to believe it

A checker with a wrong model finds nothing and looks the same as one that found
nothing. Four things stand against that, and the first three run in CTest:

1. **Recordings of real pages are replayed** through the same class, and it has to say
   what it said in the browser.
2. **The model has to be able to do what real pages did.** Every order in the
   recordings is looked for in the search. One the model cannot show fails the test.
   For requests, one the plain search did not come across is then looked for by name.
3. **The spec has to be current.** It is generated, and a difference fails the test, so
   a change of behaviour is seen in the review of `SPEC.md`.
4. **Planted bugs have to be noticed.** `plant_bugs.py` breaks one line at a time and
   runs the checker. A bug that is missed is a hole in the rules or the model, and has
   twice hidden a real one. CTest only checks that each bug can still be planted.

## How the random walks choose

Where a size is too large to try every order, the checkers walk through it at random.
A walk that picks evenly among what can happen next is much like every other walk:
each queue is drained at about the same rate, so a report that has to wait behind
forty others almost never does. Most walks here are made to differ instead:

- **Each walk leans its own way.** Before it starts, every source of reports draws a
  weight, and so do the moves that can come at any moment. One process is heard
  readily, another late, and one with weight nought only when nothing else can happen.
  Some walks draw their weights again part of the way through.
- **For requests, each walk leaves things out.** Any part of a scene that is optional,
  such as a route, a login, a crash or a second hop, is left out of a walk one time in
  three. What two features do to each other shows more often when a third is not in
  the way.
- **For requests, walks go on from new ground.** A walk that reaches a state no walk
  has been in is kept, and one walk in three starts from where a kept one stopped.
- **One walk in four still chooses evenly**, so nothing the old walks found is lost.

A failure names its walk and seed, and running with the same seed walks the same way.
The iframe checker was given walks with this change. The first run found that the
class forgot the contexts of a frame that sits inside another process's frame when
that process's session closed, which none of the sizes searched in full reaches.

When a rule breaks, the checker prints the steps that lead there. Both take out the
steps that do not matter first:

```text
1 x request 1.0 is over and the host is never told
    page   frame navigates (request 1)
    told   page: request 1.0 asks
         host hears request of 1.0 (id 1)
    ...
```

## Run it

Both are built and run with the [engine's checks](../native/browser/tests/README.md),
as `native-frame-ownership` and `native-network-order`. The first needs only a C++20
compiler. The second uses CEF's values and is built on Linux only.

```sh
ctest --test-dir ENGINE_BUILD --output-on-failure -R 'frame-ownership|network-order|planted-bugs'
```

After a change to the code they check, write the specs anew and read what changed:

```sh
suitecut-frame-ownership-test model-checking/frames/recordings model-checking/frames/SPEC.md --write
suitecut-network-order-test model-checking/network/recordings model-checking/network/SPEC.md --write
```

Then search further than CTest does. It has found bugs that the usual size does not
show, so do it **before** a fix is committed, with several seeds:

```sh
# Iframes: this many frames, this many moves. `behind`: any number of moves, at most that
# many of them not fully heard of.
suitecut-frame-ownership-test explore 2 6 any
suitecut-frame-ownership-test explore 2 1 behind progress

# Iframes: walk where every order is too many. Each seed is a thread.
suitecut-frame-ownership-test explore 2 3 behind any walk 20000 seeds 8
suitecut-frame-ownership-test explore 3 2 behind any walk seconds 300 seeds 8

# Requests: more states a scene, more random walks, or one scene alone.
suitecut-network-order-test explore --limit 25000 --walks 40000 --seed 7
suitecut-network-order-test explore --walks 40000 --seeds 8 --seconds 60
suitecut-network-order-test explore --only "a routed post"

# Requests: are the rules still sharp?
python3 model-checking/network/plant_bugs.py --build ENGINE_BUILD
```

For iframes, `any` allows orders Chromium was not seen to send, `beside` puts two
frames side by side, `check` makes sure that situations taken to be the same are, and
`progress` shows how far it is. A run that never ends means that the class remembers
more and more. `walk` takes a number of walks, `seed N` or `seeds N`, `seconds N` to
stop by the clock, and `even` to choose evenly as a comparison. For requests,
`--seeds` walks again with further seeds, `--seconds` gives each scene's walks that
long, and `--even` and `--walker` turn the ways of choosing off to measure them.

## Record real pages again

Do this when the CEF pin changes, and after a fix that changes what the engine says.
Never edit a recording by hand.

```sh
python3 model-checking/frames/record.py --cli CONTROL --engine ENGINE \
  --output model-checking/frames/recordings
python3 model-checking/network/record.py --cli CONTROL --engine ENGINE \
  --output model-checking/network/recordings
```

`CONTROL` is `suitecut-native-control` and `ENGINE` is `suitecut-browser`. If the test
then says that an order was never tried, extend the model until it can happen. The
recording is what Chromium does; the rules are not what has to give way.

## Check another part of the engine

It pays where reports from more than one process meet in one place. What both
checkers here have, in the order that worked:

1. **One class that decides.** It takes events and gives back decisions, with no
   browser in it. If the logic is spread over callbacks, bring it together first.
2. **Recordings before the model.** Trace what reaches that class on real pages.
   Chromium does things nobody would think to model.
3. **The model.** One queue for each source that keeps its own order, plus the moves
   that can come at any moment: a page that leaves, a process that dies, a timer.
4. **Rules about what the host sees**, such as "every request ends once", rather than
   about the class's insides.
5. **A text of the whole state**, so that two paths to the same situation are followed
   only once. Leave a field out, and orders go unchecked in silence.
6. **Planted bugs**, until each one is noticed.

## What it does not show

- **Sizes.** Small scenes are searched completely, and the specs say which. The larger
  ones are searched up to a limit and then walked at random. A walk finds what it
  happens upon: no failure in a million walks is not every order.
- **What the model leaves out.** It knows what the recordings and Chromium's source
  showed us. Something Chromium has never done there is not in it.
- **The rest of the engine.** The requests that shared and service workers make
  themselves, dialogs, downloads and WebSockets are not checked this way, nor is the
  code around the two classes. The [real-browser suite](../tests/cef/README.md)
  covers that by running it.
- **Chromium's own bugs.**
