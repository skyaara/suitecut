#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Measures and checks a shared session's input the way an embedding app sends it.

It says hello as a host, serves a local test page, opens it in a tab with a
view attached (a Mach port it checks in and drains, as a window would), and
then, per check:

  input     pointer moves at 120 Hz and in a burst, as requests (one reply per
            event), as notifications (no reply) and as input.batch. The page
            records when each move arrived; this reports latency from sending
            to the event's timestamp and to the page's handler, p50 and p99,
            and how long the burst took to reach the page.
  wheel     fractional trackpad deltas (do they add up?) and how long one
            100 px step takes to land (smooth-scroll animation or not).
  zoom      view.zoom in, a factor and reset, and the page's layout width.
  find      find.start, next, previous and stop, with the view.find events.
  menus     a context menu and a <select> popup as view.menu events, answered
            with menu.answer.

Checks a session cannot do (an older one without the capability) are skipped.

With --sink layer the tab is a remote-layer tab (tabs.open sink remote-layer,
view.attach with a screenRect) instead of a Mach view; nothing shows it, which
these checks don't need.

usage: native_input_bench.py --session NAME --session-dir DIR
           [--checks input,wheel,zoom,find,menus] [--sink mach|layer] [--json]

The session must allow http (`--allow-schemes http,https,data`).
"""
import argparse
import ctypes
import http.server
import json
import socket
import statistics
import struct
import sys
import threading
import time

PAGE = """<!doctype html><meta charset=utf-8><title>input bench</title>
<style>html,body{margin:0;font:16px sans-serif}
#s{position:absolute;left:20px;top:20px;width:200px;height:30px}
#t{position:absolute;left:20px;top:70px;width:300px;height:30px}
#f{position:absolute;left:400px;top:20px;width:600px}
#tall{height:6000px}</style>
<select id=s><option>alpha<option>beta<optgroup label=More><option>gamma<option disabled>delta</optgroup></select>
<input id=t value="hello world">
<p id=f>needle one, needle two, Needle three, needle four, needle five.</p>
<div id=tall></div>
<script>
const moves = []; let changes = 0, inputs = 0, dirty = true;
s.addEventListener('change', () => { changes++; dirty = true; });
s.addEventListener('input', () => { inputs++; dirty = true; });
addEventListener('pointermove', e => {
  const now = performance.timeOrigin + performance.now();
  for (const c of e.getCoalescedEvents ? e.getCoalescedEvents() : [e])
    moves.push([c.clientX, c.clientY, performance.timeOrigin + c.timeStamp, now]);
  dirty = true;
});
const scrolls = [], wheels = [];
addEventListener('wheel', e => wheels.push([e.deltaX, e.deltaY, e.deltaMode, e.cancelable]), {passive: true});
addEventListener('scroll', () => { scrolls.push([performance.timeOrigin + performance.now(), scrollY]); dirty = true; });
function report() {
  fetch('/report', {method: 'POST', body: JSON.stringify({
    moves, scrolls, wheels, scrollY, innerWidth, dpr: devicePixelRatio, select: s.value, changes, inputs,
    selection: [t.selectionStart, t.selectionEnd], active: document.activeElement.id})});
}
setInterval(report, 100);
</script>"""


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Handler)
        self.report = None
        self.reports = 0
        self.changed = threading.Condition()


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        body = PAGE.encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        data = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        self.send_response(204)
        self.end_headers()
        with self.server.changed:
            self.server.report = json.loads(data)
            self.server.reports += 1
            self.server.changed.notify_all()


def page_state(server, after=None, timeout=5.0):
    """The page's next report after |after| reports (default: the next one)."""
    deadline = time.time() + timeout
    with server.changed:
        start = server.reports if after is None else after
        while server.reports <= start:
            left = deadline - time.time()
            if left <= 0:
                raise RuntimeError("the page sent no report")
            server.changed.wait(left)
        return server.report


class Session:
    def __init__(self, path, owner):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(path)
        self.next = 1
        self.hello = self.call("hello", {"protocols": [1], "owner": owner, "role": "host"})

    def send(self, message):
        body = json.dumps(message, separators=(",", ":")).encode()
        self.sock.sendall(struct.pack("<I", len(body)) + body)

    def receive(self):
        def exact(n):
            out = b""
            while len(out) < n:
                chunk = self.sock.recv(n - len(out))
                if not chunk:
                    raise RuntimeError("the session closed the connection")
                out += chunk
            return out
        (size,) = struct.unpack("<I", exact(4))
        return json.loads(exact(size))

    def call(self, op, params=None):
        id = self.next
        self.next += 1
        self.send({"v": 1, "id": id, "op": op, "params": params or {}})
        reply = self.receive()
        if reply.get("id") != id:
            raise RuntimeError(f"{op}: a reply out of order: {reply}")
        return reply

    def result(self, op, params=None):
        reply = self.call(op, params)
        if not reply.get("ok"):
            raise RuntimeError(f"{op}: {reply.get('error')}")
        return reply["result"]

    def notify(self, op, params):
        self.send({"v": 1, "op": op, "params": params})


class Events(threading.Thread):
    def __init__(self, path, owner):
        super().__init__(daemon=True)
        self.session = Session(path, owner)
        self.seen = []
        self.changed = threading.Condition()
        self.cursor = self.session.result("events.next", {"cursor": 0, "timeoutMs": 0})["cursor"]
        self.start()

    def run(self):
        while True:
            try:
                reply = self.session.result("events.next", {"cursor": self.cursor, "timeoutMs": 1000})
            except Exception:
                return
            self.cursor = reply["cursor"]
            with self.changed:
                self.seen.extend(reply["events"])
                self.changed.notify_all()

    def mark(self):
        with self.changed:
            return len(self.seen)

    def wait(self, match, after, timeout=5.0):
        deadline = time.time() + timeout
        with self.changed:
            while True:
                for event in self.seen[after:]:
                    if match(event):
                        return event
                left = deadline - time.time()
                if left <= 0:
                    return None
                self.changed.wait(left)


class Receiver(threading.Thread):
    """A Mach port checked in under a bootstrap name; frames are taken and dropped."""

    def __init__(self, name):
        super().__init__(daemon=True)
        self.libc = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
        bootstrap = ctypes.c_uint.in_dll(self.libc, "bootstrap_port")
        self.port = ctypes.c_uint(0)
        if self.libc.bootstrap_check_in(bootstrap, name.encode(), ctypes.byref(self.port)) != 0:
            raise RuntimeError("bootstrap_check_in failed")
        self.name = name
        self.frames = 0
        self.start()

    def run(self):
        buffer = ctypes.create_string_buffer(1024)
        task = ctypes.c_uint.in_dll(self.libc, "mach_task_self_")
        while True:
            # MACH_RCV_MSG | MACH_RCV_TIMEOUT, 1 s.
            rc = self.libc.mach_msg(buffer, 0x2 | 0x100, 0, 1024, self.port, 1000, 0)
            if rc != 0:
                continue
            self.frames += 1
            # The surface's send right: the port descriptor's name after the
            # header (24 bytes) and the body count (4).
            (right,) = struct.unpack_from("<I", buffer.raw, 28)
            self.libc.mach_port_deallocate(task, right)


def percentile(values, p):
    if not values:
        return None
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(round(p / 100 * (len(ordered) - 1))))]


def summary(values):
    return {"p50": round(percentile(values, 50), 3), "p99": round(percentile(values, 99), 3),
            "n": len(values)} if values else None


class Bench:
    def __init__(self, args):
        self.args = args
        self.path = f"{args.session_dir}/{args.session}.sock"
        self.owner = f"input-bench-{int(time.time())}"
        self.server = Server()
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}/bench"
        self.host = Session(self.path, self.owner)
        self.capabilities = set(self.host.hello["result"]["capabilities"])
        self.events = Events(self.path, self.owner)
        self.receiver = Receiver(f"com.suitecut.input-bench.{int(time.time() * 1000)}")
        self.layer = args.sink == "layer"
        if self.layer and "view.remoteLayer" not in self.capabilities:
            raise RuntimeError("this session has no remote-layer views")
        self.results = {"capabilities": sorted(self.capabilities), "sink": args.sink}
        self.page = None

    def open(self, menus=False):
        if self.page:
            self.host.call("tabs.close", {"page": self.page})
        reports = self.server.reports
        if self.layer:
            self.page = self.host.result("tabs.open", {"url": self.url,
                                                       "sink": "remote-layer"})["page"]
            attach = {"page": self.page, "sink": "remote-layer",
                      "screenRect": {"x": 100, "y": 100, "width": 1280, "height": 800}}
        else:
            self.page = self.host.result("tabs.open", {"url": self.url})["page"]
            attach = {"page": self.page,
                      "sink": {"kind": "mach-bootstrap", "name": self.receiver.name}}
            if "view.scale" in self.capabilities:
                attach.update({"scale": 1, "fps": 120})
            self.host.result("view.resize", {"view": self.page, "width": 1280, "height": 800})
        if menus:
            attach["menus"] = True
        self.host.result("view.attach", attach)
        page_state(self.server, reports, 15)
        time.sleep(0.3)

    def state(self):
        """The page's state once everything sent so far has reached it."""
        self.host.result("tabs.list")
        reports = self.server.reports
        return page_state(self.server, reports)

    # ---- input ---------------------------------------------------------
    def moves(self, mode, count, interval):
        self.open()
        sent = {}
        blocked = []
        batch = []
        position = lambda i: (20 + i % 1000, 300 + i // 1000)
        start = time.perf_counter()
        for i in range(count):
            if interval:
                target = start + i * interval
                while time.perf_counter() < target:
                    pass
            x, y = position(i)
            params = {"view": self.page, "action": "move", "x": x, "y": y}
            sent[(x, y)] = time.time() * 1000
            began = time.perf_counter()
            if mode == "request":
                self.host.result("input.pointer", params)
            elif mode == "notify":
                self.host.notify("input.pointer", params)
            elif mode == "batch":
                del params["view"]
                batch.append(dict(params, op="input.pointer"))
                if interval or len(batch) == 100 or i == count - 1:
                    self.host.result("input.batch", {"view": self.page, "events": batch})
                    batch = []
            blocked.append((time.perf_counter() - began) * 1000)
        handed = (time.perf_counter() - start) * 1000
        deadline = time.time() + 10
        while True:
            state = self.state()
            arrived = {(m[0], m[1]): m for m in state["moves"]}
            if len([key for key in sent if key in arrived]) >= count or time.time() > deadline:
                break
            time.sleep(0.05)
        stamps = [arrived[k][2] - sent[k] for k in sent if k in arrived]
        handlers = [arrived[k][3] - sent[k] for k in sent if k in arrived]
        last = max((arrived[k][3] for k in sent if k in arrived), default=None)
        first_sent = min(sent.values())
        return {
            "delivered": len(stamps), "sent": count,
            "hostBlockedMsPerEvent": summary(blocked),
            "sendToEventTimestampMs": summary(stamps),
            "sendToHandlerMs": summary(handlers),
            "allHandedOverMs": round(handed, 2),
            "allInPageMs": round(last - first_sent, 2) if last else None,
        }

    def check_input(self):
        modes = ["request"]
        if "input.notify" in self.capabilities:
            modes.append("notify")
        if "input.batch" in self.capabilities:
            modes.append("batch")
        out = {}
        for mode in modes:
            out[mode] = {"paced120Hz": self.moves(mode, 240, 1 / 120),
                         "burst1000": self.moves(mode, 1000, 0)}
        self.results["input"] = out

    # ---- wheel ---------------------------------------------------------
    def check_wheel(self):
        phases = "input.wheel.phase" in self.capabilities
        out = {}
        for precise in ([False, True] if phases else [False]):
            name = "precise" if precise else "plain"
            extra = lambda phase: {"precise": True, "phase": phase} if precise else {}
            self.open()
            # 50 trackpad events of 0.4 px: 20 px in all.
            for i in range(50):
                self.host.result("input.wheel", dict({"view": self.page, "x": 600, "y": 400,
                                                      "deltaX": 0, "deltaY": 0.4},
                                                     **extra("began" if i == 0 else "changed")))
            if precise:
                self.host.result("input.wheel", {"view": self.page, "x": 600, "y": 400,
                                                 "deltaX": 0, "deltaY": 0, **extra("ended")})
            time.sleep(0.6)
            fractional = self.state()["scrollY"]
            # Ten 100 px steps: how long until the page has scrolled each.
            self.open()
            took, events = [], []
            for step in range(1, 11):
                before = len(self.state()["scrolls"])
                sent = time.time() * 1000
                self.host.result("input.wheel", dict({"view": self.page, "x": 600, "y": 400,
                                                      "deltaX": 0, "deltaY": 100},
                                                     **extra("began")))
                if precise:
                    self.host.result("input.wheel", {"view": self.page, "x": 600, "y": 400,
                                                     "deltaX": 0, "deltaY": 0, **extra("ended")})
                time.sleep(0.4)
                state = self.state()
                done = next((t for t, y in state["scrolls"][before:] if y >= step * 100), None)
                if done:
                    took.append(done - sent)
                events.append(len(state["scrolls"]) - before)
            out[name] = {"fractional50x0.4px": {"expectedPx": 20, "scrolledPx": fractional},
                         "step100pxToFullyScrolledMs": summary(took),
                         "scrollEventsPerStep": statistics.mean(events),
                         "scrolledPx": self.state()["scrollY"]}
        self.results["wheel"] = out

    # ---- zoom ----------------------------------------------------------
    def check_zoom(self):
        if "view.zoom" not in self.capabilities:
            self.results["zoom"] = "unsupported"
            return
        self.open()
        out = []
        for params in ({"command": "in"}, {"command": "in"}, {"factor": 1.5}, {"command": "out"},
                       {"command": "reset"}):
            began = time.perf_counter()
            factor = self.host.result("view.zoom", dict(params, view=self.page))["factor"]
            took = (time.perf_counter() - began) * 1000
            time.sleep(0.3)
            out.append({"asked": params, "factor": round(factor, 4), "ms": round(took, 2),
                        "innerWidth": self.state()["innerWidth"]})
        self.results["zoom"] = out

    # ---- find ----------------------------------------------------------
    def check_find(self):
        if "find" not in self.capabilities:
            self.results["find"] = "unsupported"
            return
        self.open()
        out = []
        text = None
        for op, params in (("find.start", {"text": "needle"}), ("find.next", {}),
                           ("find.next", {}), ("find.previous", {}),
                           ("find.start", {"text": "Needle", "matchCase": True})):
            text = params.get("text", text)
            # Results name their search: a late one of the last search is not this one's.
            found = lambda e: (e.get("type") == "view.find" and e.get("view") == self.page and
                               e.get("text") == text)
            mark = self.events.mark()
            began = time.time()
            self.host.result(op, dict(params, view=self.page))
            final = None
            while True:
                event = self.events.wait(found, mark, 3)
                if not event:
                    break
                mark = self.events.seen.index(event) + 1
                if event.get("final"):
                    final = event
                    break
            out.append({"op": op, **params,
                        "matches": final and final["matches"], "active": final and final["active"],
                        "rect": final and final["rect"],
                        "ms": round((time.time() - began) * 1000, 2) if final else None})
        self.host.result("find.stop", {"view": self.page})
        self.results["find"] = out

    # ---- menus ---------------------------------------------------------
    def click(self, x, y, button="left"):
        for action in ("down", "up"):
            self.host.result("input.pointer", {"view": self.page, "action": action, "x": x, "y": y,
                                               "button": button})

    def check_menus(self):
        if "view.menus" not in self.capabilities:
            self.results["menus"] = "unsupported"
            return
        self.open(menus=True)
        menu = lambda e: (e.get("type") == "view.menu" and e.get("view") == self.page and
                          e.get("state") == "opened")
        labels = lambda items: [i.get("label", "—") if i["type"] != "separator" else "—"
                                for i in items]
        out = {}
        # A context menu on the input, with its text selected: from sending
        # the right press to the view.menu event, over a few tries.
        self.click(150, 85)
        times = []
        for attempt in range(5):
            mark = self.events.mark()
            began = time.perf_counter()
            self.click(150, 85, "right")
            opened = self.events.wait(menu, mark)
            if not opened:
                break
            times.append((time.perf_counter() - began) * 1000)
            if attempt < 4:
                self.host.result("menu.answer", {"view": self.page, "menu": opened["menu"]})
                time.sleep(0.2)
        out["contextMs"] = summary(times)
        out["context"] = opened and {"x": opened["x"], "y": opened["y"],
                                     "items": labels(opened["items"]),
                                     "context": opened.get("context")}
        if opened:
            select_all = next((i["id"] for i in opened["items"]
                               if i.get("label", "").lower().replace("-", " ") == "select all"),
                              None)
            if select_all is not None:
                self.host.result("menu.answer", {"view": self.page, "menu": opened["menu"],
                                                 "item": select_all})
                time.sleep(0.3)
                out["contextSelectAll"] = self.state()["selection"]
            else:
                self.host.result("menu.answer", {"view": self.page, "menu": opened["menu"]})
        # A <select>: its popup comes as a menu, and answering picks the option.
        # On a layer tab Chromium opens its native menu, which the engine
        # closes once it has read the select.
        times = []
        for attempt in range(5):
            mark = self.events.mark()
            began = time.perf_counter()
            self.click(120, 35)
            opened = self.events.wait(menu, mark)
            if not opened:
                break
            times.append((time.perf_counter() - began) * 1000)
            if attempt < 4:
                self.host.result("menu.answer", {"view": self.page, "menu": opened["menu"]})
                time.sleep(0.3)
        out["selectMs"] = summary(times)
        out["select"] = opened and {
            "kind": opened["kind"], "ms": round(times[-1], 2),
            "rect": [opened.get(k) for k in ("x", "y", "width", "height")],
            "items": [(i.get("label"), i.get("id"), i.get("enabled"), i.get("checked"))
                      for i in opened["items"]]}
        if opened:
            self.host.result("menu.answer", {"view": self.page, "menu": opened["menu"], "item": 2})
            time.sleep(0.3)
            state = self.state()
            out["selectAnswered"] = {"value": state["select"], "change": state["changes"],
                                     "input": state["inputs"], "focused": state["active"]}
            # The popup is closed: a second click opens it again.
            mark = self.events.mark()
            self.click(120, 35)
            again = self.events.wait(menu, mark)
            out["selectReopens"] = bool(again)
            if again:
                self.host.result("menu.answer", {"view": self.page, "menu": again["menu"]})
        self.results["menus"] = out

    def close(self):
        if self.page:
            self.host.call("tabs.close", {"page": self.page})
        self.results["framesReceived"] = self.receiver.frames


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--session", required=True)
    parser.add_argument("--session-dir", required=True)
    parser.add_argument("--checks", default="input,wheel,zoom,find,menus")
    parser.add_argument("--sink", choices=["mach", "layer"], default="mach")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    bench = Bench(args)
    try:
        for check in args.checks.split(","):
            getattr(bench, "check_" + check)()
    finally:
        bench.close()
    print(json.dumps(bench.results, indent=None if args.json else 2))


if __name__ == "__main__":
    sys.exit(main())
