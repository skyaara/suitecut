#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Record everything the engine's network code is told, in order, and what it says.

Serves small pages on several local sites that make requests of every kind (redirected, refused,
preflighted, called off, left behind by a page or a frame, made by workers, held by a route) with
random delays, and writes what reached NetworkControls (native/browser/network/network_controls.h)
as one event per line, a blank line between recordings. network_order_test replays the recordings
and checks the orders it explores against them. Record again when the CEF pin changes:

  python3 scripts/record-network-events.py --cli CONTROL --engine ENGINE \\
      --output native/browser/tests/network-events
"""
import argparse
import concurrent.futures
import http.server
import json
import os
from pathlib import Path
import random
import re
import shlex
import signal
import socket
import struct
import subprocess
import tempfile
import threading
import time
import urllib.parse

LINE = re.compile(r'^native network page=(\d+) (\S+) session=(\S*): (.*)$')

# What a page runs. {a}, {b} and {c} are sites; get(url) starts a request and forgets it.
SCENARIOS = {
    'plain': '''for (let i = 0; i < 6; ++i) { get('{a}/ok?' + i); await nap(20); }
                await get('{a}/missing'); await get('{a}/empty'); await get('{a}/slow?60');''',
    'cached': '''await get('{a}/cached'); await get('{a}/cached'); get('{a}/cached'); get('{a}/cached');
                 await get('{a}/etag'); await get('{a}/etag');''',
    'redirects': '''for (let i = 0; i < 4; ++i) { get('{a}/hop?n=' + (i % 4)); await nap(15); }
                    await get('{a}/hop?n=3&to=b'); await get('{a}/hop-cached'); await get('{a}/hop-cached');
                    await get('{a}/hop?n=30'); await get('{a}/hop-dead');''',
    'images': '''for (const u of ['hop?n=2', 'ok', 'missing', 'reset', 'slow?80']) {
                   const e = new Image(); e.src = '{b}/' + u; document.body.append(e); await nap(10); }
                 const e = new Image(); e.src = '{a}/slow?200'; await nap(20); e.src = '';''',
    'fails': '''get('{a}/reset'); get('{a}/half'); get('http://127.0.0.1:1/'); get('{b}/no-cors');
                get('http://nowhere.invalid/'); await nap(50); get('{a}/reset?2');''',
    'aborted': '''for (let i = 0; i < 6; ++i) {
                    const c = new AbortController();
                    get(['{a}/slow?100', '{a}/hop?n=3&slow=30', '{b}/slow?100'][i % 3], {signal: c.signal});
                    await nap(90); c.abort(); }''',
    'posts': '''get('{a}/ok', {method: 'POST', body: 'text'});
                get('{a}/ok', {method: 'POST', body: new Uint8Array([0, 255, 3])});
                const f = new FormData(); f.append('f', new Blob(['x'.repeat(70000)])); get('{a}/ok', {method: 'POST', body: f});
                await get('{a}/hop?n=1&code=307', {method: 'POST', body: 'again'});
                navigator.sendBeacon('{a}/ok?beacon', 'bye');''',
    'preflights': '''const h = {headers: {'X-Mine': '1'}};
                     get('{b}/cors', h); get('{b}/cors?2', h); await nap(20);
                     get('{b}/no-cors', h); get('{b}/cors?reset-options', h);
                     await get('{b}/cors', {method: 'PUT', body: 'p', ...h}); await get('{b}/hop-cors', h);''',
    'page-leaves': '''get('{a}/slow?900'); get('{b}/slow?900'); get('{a}/hop?n=3&slow=200'); await nap(40);
                      if (!once()) return; location.href = '{a}/leaf?left';''',
    'page-leaves-site': '''get('{a}/slow?900'); get('{b}/slow?900'); get('{a}/hop?n=3&slow=200'); await nap(40);
                           if (!once()) return; location.href = '{c}/leaf?left';''',
    'page-returns': '''if (!once()) return; get('{a}/slow?300'); await nap(40); location.href = '{c}/leaf?back=1';''',
    'page-redirected': '''if (!once()) return; await nap(30); location.href = '{a}/hop?n=2&to=c&page=1';''',
    'page-calls-off': '''const go = u => { location.href = u; };
                         go('{b}/leaf?1'); await nap(30); go('{a}/none'); await nap(30);
                         go('{c}/slow?300'); await nap(20); window.stop(); await nap(20); go('{a}/none');''',
    'frames': '''const f = frame('{a}/busy'); await nap(60); frame('{b}/busy'); await nap(60);
                 frame('{a}/hop?n=2&to=b&page=1'); f.src = '{b}/busy?2'; await nap(60); f.src = '{a}/busy?3';''',
    'frame-leaves': '''for (let i = 0; i < 4; ++i) { const f = frame('{b}/busy?' + i); await nap(150);
                         f.src = ['{a}/busy', '{b}/busy', '{c}/busy', '{a}/none'][i]; await nap(60); }''',
    'frame-same-leaves': '''for (let i = 0; i < 4; ++i) { const f = frame('{a}/busy?' + i); await nap(150);
                              f.src = ['{a}/busy', '{b}/busy', '{c}/busy', '{a}/none'][i]; await nap(60); }''',
    'frame-removed': '''for (let i = 0; i < 6; ++i) { const f = frame(['{a}', '{b}'][i % 2] + '/busy?' + i);
                          await nap(120); f.remove(); }''',
    'frame-redirects': '''for (let i = 0; i < 5; ++i) {
                            const f = frame('{a}/hop?slow=20&page=1&n=3&to=' + 'abc'[i % 3]); await nap(80);
                            if (i % 2) f.src = '{b}/hop?slow=20&page=1&n=2&to=a'; }''',
    'frame-crashes': '''frame('{b}/busy'); frame('{b}/leaf'); await nap(4000);''',
    'worker': '''const w = new Worker('{a}/worker.js?hop'); await nap(150); new Worker('{a}/missing.js');
                 new Worker('{a}/worker.js?2'); await nap(100); w.terminate();''',
    'worker-short': '''for (let i = 0; i < 5; ++i) { const w = new Worker('{a}/worker.js?' + i); await nap(70); w.terminate(); }''',
    'worker-in-frame': '''const f = frame('{b}/with-worker'); await nap(300); f.src = '{a}/with-worker'; await nap(250); f.remove();''',
    'shared-worker': '''new SharedWorker('{a}/shared.js'); await nap(200); get('{a}/ok');''',
    'service-worker': '''await navigator.serviceWorker.register('{a}/sw.js'); await navigator.serviceWorker.ready;
                         await nap(30); await get('{a}/ok?from-sw'); await get('{a}/slow?30'); get('{a}/made-up');
                         frame('{a}/busy');''',
    'streams': '''const r = await fetch('{a}/drip'); r.body.getReader().read(); await nap(100);
                  const c = new AbortController(); fetch('{a}/drip', {signal: c.signal}).catch(() => 0); await nap(150); c.abort();
                  const s = new EventSource('{a}/events'); await nap(150); s.close();''',
    'preloads': '''document.head.insertAdjacentHTML('beforeend', '<link rel="preload" as="script" href="{a}/ok.js"><link rel="stylesheet" href="{a}/style.css">');
                   await nap(20); const s = document.createElement('script'); s.src = '{a}/ok.js'; document.head.append(s);
                   get('data:text/plain,hi'); get(URL.createObjectURL(new Blob(['x'])));''',
    'download': '''location.href = '{a}/file'; await nap(60); location.href = '{b}/file';''',
    'auth': '''get('{a}/auth?1'); await nap(30); frame('{b}/auth?2'); await nap(60); get('{a}/hop?n=2&to-auth');
               await get('{a}/auth?3', {method: 'POST', body: 'x'}); get('{b}/auth?4'); await get('{a}/auth?wrong');''',
    'auth-page': '''if (!once()) return; get('{a}/slow?200'); await nap(20); location.href = '{b}/hop?n=1&page=1&to-auth';''',
    'popup': '''const w = open('{b}/busy'); await nap(200); w?.close();''',
    'early-hints': '''get('{a}/hints'); get('{a}/hop-hints');''',
    'client-hints': '''frame('{b}/critical'); frame('{a}/critical');''',
    'many': '''const kinds = ['ok', 'hop?n=2', 'slow?40', 'missing', 'reset', 'hop?n=1&to=b', 'cached', 'empty'];
               for (let i = 0; i < 30; ++i) { const c = new AbortController();
                 get('{a}/' + kinds[Math.floor(Math.random() * kinds.length)], {signal: c.signal});
                 if (Math.random() < 0.3) setTimeout(() => c.abort(), Math.random() * 60);
                 if (Math.random() < 0.15) { const f = frame(['{a}', '{b}', '{c}'][i % 3] + '/busy?' + i);
                   setTimeout(() => Math.random() < 0.5 ? f.remove() : f.src = '{b}/busy?m', Math.random() * 200); }
                 await nap(12); }''',
}
# What a host does with the requests: nothing, a route on every one that it lets go, answers,
# refuses or passes on, or one that it sets and removes while the page is busy.
HOSTS = ['none', 'none', 'continue', 'mixed', 'slow', 'removes']
# These need a host that can log in.
LOGIN = {'auth', 'auth-page'}


class Handler(http.server.BaseHTTPRequestHandler):
    rng = random.Random(0)
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass

    def answer(self, status, body=b'', kind='text/plain', **headers):
        self.send_response(status)
        self.send_header('Content-Type', kind)
        # Which answer this is: the headers the host is shown have to be of the right one.
        self.send_header('X-Answer', self.path)
        if status not in (204, 304):
            self.send_header('Content-Length', str(len(body)))
        for name, value in headers.items():
            self.send_header(name.replace('_', '-'), value)
        self.end_headers()
        if status not in (204, 304):
            self.wfile.write(body)

    def handle_one_request(self):
        try:
            super().handle_one_request()
        except (BrokenPipeError, ConnectionResetError):
            self.close_connection = True

    def reset(self):
        self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
        self.connection.close()
        self.close_connection = True

    def do_POST(self):
        self.rfile.read(int(self.headers.get('Content-Length') or 0))
        self.do_GET()

    do_PUT = do_POST

    def do_OPTIONS(self):
        time.sleep(self.rng.choice([0, 0.002, 0.03]))
        if 'reset-options' in self.path:
            return self.reset()
        if 'no-cors' in self.path:
            return self.answer(403)
        self.answer(204, Access_Control_Allow_Origin=self.headers.get('Origin', '*'),
                    Access_Control_Allow_Headers='x-mine', Access_Control_Allow_Methods='PUT',
                    Access_Control_Max_Age='0')

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        query = urllib.parse.parse_qs(url.query, keep_blank_values=True)
        one = lambda name, default='': query.get(name, [default])[0]
        port = self.server.server_address[1]
        site = lambda name: f'http://{name}.localhost:{port}'
        path = url.path
        time.sleep(self.rng.choice([0, 0, 0.001, 0.004, 0.015, 0.05]))
        cors = {} if path == '/no-cors' else {
            'Access_Control_Allow_Origin': self.headers.get('Origin', '*')}
        fill = lambda text: text.replace('{a}', site('a')).replace('{b}', site('b')).replace('{c}', site('c'))
        if path == '/top':
            script = fill(SCENARIOS[one('s')])
            seed, pace = int(one('seed')), float(one('pace'))
            body = f'''<!doctype html><title>top</title><body><script>
              let state = {seed} >>> 0;
              Math.random = () => {{ state = (state * 1664525 + 1013904223) >>> 0; return state / 2 ** 32; }};
              const nap = ms => new Promise(r => setTimeout(r, Math.random() * ms * 2 * {pace}));
              const get = (url, options) => fetch(url, options).then(r => r.text(), () => 0).catch(() => 0);
              const frame = src => {{ const f = document.createElement('iframe'); f.src = src; document.body.append(f); return f; }};
              const once = () => performance.getEntriesByType('navigation')[0].type !== 'back_forward';
              (async () => {{ {script} }})();</script>'''
            return self.answer(200, body.encode(), 'text/html')
        if path == '/leaf':
            back = '<script>setTimeout(() => history.back(), 150)</script>' if 'back' in query else ''
            return self.answer(200, f'<!doctype html><title>leaf</title><p>leaf{back}'.encode(), 'text/html')
        if path == '/busy':
            return self.answer(200, fill('''<!doctype html><title>busy</title><body><script>
              fetch('/slow?500').catch(() => 0); fetch('/hop?n=2&slow=60').catch(() => 0);
              fetch('{b}/slow?400').catch(() => 0); fetch('/ok').catch(() => 0);
              </script><img src="/slow?300"><img src="/ok">''').encode(), 'text/html')
        if path == '/with-worker':
            return self.answer(200, b'<!doctype html><script>new Worker("/worker.js?in-frame")</script>',
                               'text/html')
        if path.endswith('worker.js') or path == '/shared.js':
            if 'hop' in query:
                return self.answer(302, Location='/worker.js?after-hop')
            return self.answer(200, fill('''fetch('/ok?worker').catch(() => 0); fetch('/slow?300').catch(() => 0);
              fetch('/hop?n=2&slow=20').catch(() => 0); fetch('{b}/cors', {headers: {'X-Mine': 1}}).catch(() => 0);
              ''').encode(), 'text/javascript')
        if path == '/sw.js':
            return self.answer(200, b'''self.addEventListener('install', e => e.waitUntil(skipWaiting()));
              self.addEventListener('activate', e => e.waitUntil(clients.claim()));
              self.addEventListener('fetch', e => { if (e.request.url.includes('made-up'))
                e.respondWith(new Response('made up')); else if (e.request.url.includes('ok')) e.respondWith(fetch(e.request)); });''',
                               'text/javascript')
        if path == '/slow':
            time.sleep(int(re.sub(r'\D', '', url.query.split('&')[0]) or 0) / 1000)
        if path == '/hop':
            time.sleep(int(one('slow', '0')) / 1000)
            left = int(one('n', '0'))
            if left > 0:
                if left == 1 and 'to-auth' in query:
                    return self.answer(302, Location='/auth?hop', **cors)
                query['n'] = [str(left - 1)]
                to = site(one('to')) if left == 1 and 'to' in query else ''
                return self.answer(int(one('code', '302')), Location=to + '/hop?' +
                                   urllib.parse.urlencode(query, doseq=True), **cors)
            if 'page' in query:
                return self.answer(200, b'<!doctype html><title>landed</title><script>fetch("/ok?landed")</script>',
                                   'text/html', **cors)
        if path == '/hop-cached':
            return self.answer(301, Location='/cached', Cache_Control='max-age=600', **cors)
        if path == '/hop-dead':
            return self.answer(302, Location='/reset', **cors)
        if path == '/hop-cors':
            return self.answer(302, Location='/cors', **cors)
        if path in ('/missing', '/missing.js'):
            return self.answer(404, b'no', **cors)
        if path == '/empty':
            return self.answer(204, **cors)
        if path == '/none':
            return self.answer(204)
        if path == '/reset':
            return self.reset()
        if path == '/half':
            self.send_response(200)
            self.send_header('Content-Length', '1000')
            self.end_headers()
            self.wfile.write(b'half')
            self.wfile.flush()
            return self.reset()
        if path == '/cached':
            return self.answer(200, b'kept', Cache_Control='max-age=600', **cors)
        if path == '/etag':
            if self.headers.get('If-None-Match'):
                return self.answer(304, ETag='"1"', Cache_Control='no-cache')
            return self.answer(200, b'tagged', ETag='"1"', Cache_Control='no-cache', **cors)
        if path in ('/drip', '/events'):
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream' if path == '/events' else 'text/plain')
            self.send_header('Connection', 'close')
            self.end_headers()
            for _ in range(20):
                self.wfile.write(b'data: x\n\n')
                self.wfile.flush()
                time.sleep(0.03)
            self.close_connection = True
            return None
        if path == '/file':
            return self.answer(200, b'file' * 1000, 'application/octet-stream',
                               Content_Disposition='attachment; filename="f.bin"')
        if path == '/auth' and ('wrong' in query or not self.headers.get('Authorization')):
            return self.answer(401, b'who', WWW_Authenticate='Basic realm="r"', **cors)
        if path in ('/hints', '/hop-hints'):
            self.wfile.write(b'HTTP/1.1 103 Early Hints\r\nLink: </style.css>; rel=preload; as=style\r\n\r\n')
            if path == '/hop-hints':
                return self.answer(302, Location='/hints')
        if path == '/critical':
            return self.answer(200, b'<!doctype html><title>hints</title>', 'text/html',
                               Accept_CH='Sec-CH-UA-Platform-Version', Critical_CH='Sec-CH-UA-Platform-Version',
                               Vary='Sec-CH-UA-Platform-Version')
        kind = {'.js': 'text/javascript', '.css': 'text/css'}.get(Path(path).suffix, 'text/plain')
        return self.answer(200, b'/* ok */', kind, **cors)


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 256

    def handle_error(self, request, client_address):
        pass


class Host:
    """The control program with its raw commands, one JSON line each way."""

    def __init__(self, args, directory):
        self.log = Path(directory, 'engine.log')
        wrapper = Path(directory, 'engine')
        wrapper.write_text('#!/bin/sh\nexport SUITECUT_NATIVE_PROTOCOL_DIAGNOSTICS=1\n'
                           f'echo $$ >{shlex.quote(directory)}/pid\n'
                           f'exec {shlex.quote(str(args.engine.resolve()))} "$@" 2>>{shlex.quote(str(self.log))}\n')
        wrapper.chmod(0o700)
        self.errors = Path(directory, 'control.log').open('w+')
        self.process = subprocess.Popen(
            [str(args.cli.resolve()), '--backend', 'cef', '--browser', str(wrapper), '--tools', 'all',
             '--events', '--timeout-ms', '15000'],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.errors, text=True)

    def call(self, tool, **arguments):
        self.process.stdin.write(json.dumps({'tool': tool, 'arguments': arguments}) + '\n')
        self.process.stdin.flush()
        line = self.process.stdout.readline()
        if not line:
            code = self.process.wait()
            self.errors.seek(0)
            raise SystemExit(f'The control program ended with {code}: {self.errors.read()[-2000:]}')
        return json.loads(line)

    def network(self, **fields):
        return self.call('submit', family='network', fields=fields, timeoutMs=10000)

    def close(self):
        self.process.stdin.close()
        try:
            self.process.wait(20)
        except subprocess.TimeoutExpired:
            self.process.kill()


def packets(value):
    """Every engine event in an answer of the events tool, whatever it is wrapped in."""
    if isinstance(value, dict):
        if isinstance(value.get('event'), str) and 'route' in value:
            yield value
        else:
            for inner in value.values():
                yield from packets(inner)
    elif isinstance(value, list):
        for inner in value:
            yield from packets(inner)


def crash_a_frame(directory):
    pid = Path(directory, 'pid').read_text().strip()
    table = subprocess.run(['ps', '-A', '-o', 'pid=,ppid=,command='], text=True,
                           capture_output=True).stdout.splitlines()
    rows = [line.split(None, 2) for line in table]
    renderers = sorted(int(row[0]) for row in rows if row[1] == pid and '--type=renderer' in row[2])
    for renderer in renderers[1:]:  # The oldest is the page's own.
        os.kill(renderer, signal.SIGKILL)


def record(args, port, name, host_kind, seed):
    """Runs one scenario in an engine of its own; returns what its network code logged."""
    rng = random.Random(seed)
    with tempfile.TemporaryDirectory(prefix='sc-network-') as directory:
        os.chmod(directory, 0o700)
        host = Host(args, directory)
        try:
            host.call('navigate', url='about:blank')
            if name in LOGIN:
                host.call('submit', family='context', fields={
                    'action': 'setHTTPCredentials', 'params': {'contextId': 1, 'credentials': {'username': 'u', 'password': 'p'}}})
            if host_kind != 'none':
                host.network(action='registerRoute', registrationId='all', url='**', times=0)
            query = urllib.parse.urlencode({'s': name, 'seed': seed, 'pace': rng.choice([0.3, 1, 1, 2])})
            host.call('submit', family='navigate', fields={'url': f'http://a.localhost:{port}/top?{query}'})
            held, crashed, removed = [], False, False
            started = time.time()
            quiet = time.time()
            while time.time() - started < 12 and time.time() - quiet < 1.6:
                answer = host.call('events', maxEvents=200, waitMs=15)
                now = time.time()
                for event in packets(answer):
                    quiet = now
                    if event['event'] == 'route':
                        delay = {'slow': rng.choice([0, 0.05, 0.2]), 'mixed': rng.choice([0, 0, 0.02]),
                                 'removes': rng.choice([0, 0.05])}.get(host_kind, 0)
                        held.append((now + delay, event['route']))
                for due, route in list(held):
                    if now < due:
                        continue
                    held.remove((due, route))
                    owner = {key: route[key] for key in ('callbackScope', 'callbackToken') if key in route}
                    what = rng.choice(['continue', 'continue', 'fallback', 'abort', 'fulfill']) \
                        if host_kind == 'mixed' else 'continue'
                    more = {'abort': {'errorReason': 'Failed'},
                            'fulfill': {'status': 200, 'body': 'bW9ja2Vk'}}.get(what, {})
                    host.network(action=what, routeId=route['id'], **owner, **more)
                if name == 'frame-crashes' and not crashed and now - started > 0.6:
                    crash_a_frame(directory)
                    crashed = True
                if host_kind == 'removes' and not removed and now - started > 0.25:
                    host.network(action='removeRoute', registrationId='all')
                    removed = True
                if name in ('page-returns', 'frame-crashes') and now - started < 2.5:
                    quiet = now
                if host.log.exists() and host.log.stat().st_mtime > quiet:
                    quiet = host.log.stat().st_mtime
        finally:
            host.close()
        return host.log.read_text(errors='replace').splitlines()


def lean(what, data):
    """Only what the class reads of an event, or what the test checks of an answer."""
    pick = lambda of, *names: {name: of[name] for name in names if name in of}
    headers = lambda of: {key: value for key, value in of.items() if key.lower() in (
        'x-answer', 'origin', 'access-control-request-headers', 'access-control-request-method')}

    def message(of):
        out = pick(of, 'url', 'method', 'status', 'hasPostData')
        entries = of.get('postDataEntries', [])
        if entries and not all('bytes' in entry for entry in entries):
            pass  # It has to be read from Chromium.
        elif 'postData' in of:
            out['postData'] = 'x'
        elif entries:
            out['postDataEntries'] = [{'bytes': 'AA=='}]
        return {**out, 'headers': headers(of.get('headers', {}))}
    if what == 'says':
        request = data.get('request', {})
        return {**pick(data, 'event', 'errorText'), **pick(request, 'id', 'url', 'session')}
    if what == 'sends':
        return {**pick(data, 'number', 'method'), **pick(data.get('params', {}), 'requestId')}
    if not what.startswith(('Network.', 'Fetch.')):
        return data
    out = pick(data, 'requestId', 'networkId', 'frameId', 'loaderId', 'type', 'resourceType',
               'hasExtraInfo', 'redirectHasExtraInfo', 'errorText')
    for name in ('request', 'response', 'redirectResponse'):
        if name in data:
            out[name] = message(data[name])
    if 'headers' in data:
        out['headers'] = headers(data['headers'])
    if 'authChallenge' in data:
        out['authChallenge'] = pick(data['authChallenge'], 'source')
    if data.get('initiator', {}).get('type') == 'preflight':
        out['initiator'] = pick(data['initiator'], 'type', 'requestId')
    return out


def recordings(lines):
    """One recording for each page of an engine, with short names in place of its ids."""
    pages, clocks = {}, {}
    for line in lines:
        match = LINE.match(line)
        if not match:
            continue
        rows, names = pages.setdefault(match[1], ([], {}))
        data = json.loads(match[4])
        if 'now' in data:
            # Milliseconds since the class was made, which is at 1000.
            now = float(data['now'])
            data['now'] = str(int(now - clocks.setdefault(match[1], now)) + 1000)
        short = lambda found: names.setdefault(found[0], f'n{len(names) + 1}')
        text = json.dumps(lean(match[2], data), separators=(',', ':'))
        row = f'{match[2]} {match[3] or "-"} {text}'
        row = re.sub(r'localhost:\d+', 'localhost', row)
        row = re.sub(r'\b[0-9A-F]{32}\b|(?<=")\d+\.\d+(?=")', short, row)
        if not (row.startswith('Network.dataReceived') and rows and rows[-1] == row):
            rows.append(row)
    return ['\n'.join(rows) for rows, _ in pages.values()]


ORDERED = ('Network.requestWillBeSent', 'Network.requestWillBeSentExtraInfo',
           'Network.responseReceivedExtraInfo', 'Network.responseReceived', 'Network.loadingFinished',
           'Network.loadingFailed', 'Fetch.requestPaused', 'Fetch.authRequired')


def orders(recording):
    """The order in which each of its requests was reported, and by which of its sessions."""
    found, held = {}, {}
    for row in recording.split('\n'):
        what, session, text = row.split(' ', 2)
        if what not in ORDERED:
            continue
        data = json.loads(text)
        request = data.get('requestId')
        if what == 'Fetch.requestPaused':
            request = held[request] = data.get('networkId')
        elif what == 'Fetch.authRequired':
            request = held.get(request)
        sessions, order = found.setdefault(request, ([], []))
        if session not in sessions:
            sessions.append(session)
        order.append((what, sessions.index(session), 'redirectResponse' in data,
                      data.get('hasExtraInfo'), data.get('redirectHasExtraInfo')))
    return {tuple(order) for _, order in found.values()}


def write(folder, kept):
    """The smallest recording of each scenario, and as few more as have every order there was."""
    folder.mkdir(parents=True, exist_ok=True)
    chosen = {name: [min(found, key=len)] for name, found in kept.items() if found}
    left = {recording: (name, orders(recording)) for name, found in kept.items() for recording in found}
    seen = set().union(*(orders(recordings[0]) for recordings in chosen.values()))
    while True:
        left = {recording: (name, has - seen) for recording, (name, has) in left.items() if has - seen}
        if not left:
            break
        best = max(left, key=lambda recording: len(left[recording][1]) / len(recording))
        name, has = left[best]
        chosen[name].append(best)
        seen |= has
    for name, recordings in chosen.items():
        (folder / f'{name}.txt').write_text('\n\n'.join(recordings) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--cli', type=Path)
    parser.add_argument('--engine', type=Path)
    parser.add_argument('--output', type=Path, help='The folder of recordings that the test replays')
    parser.add_argument('--from-raw', type=Path, help='Only write --output again, from an earlier --raw')
    parser.add_argument('--raw', type=Path, help='Keep the unreduced engine output here')
    parser.add_argument('--runs', type=int, default=6, help='Runs of each scenario')
    parser.add_argument('--jobs', type=int, default=4, help='Engines to run at once')
    parser.add_argument('--seed', type=int, default=1)
    parser.add_argument('--only', nargs='*', choices=sorted(SCENARIOS))
    args = parser.parse_args()
    if args.from_raw:
        kept = {}
        for path in sorted(args.from_raw.glob('*.log')):
            name, _, _ = path.stem.rsplit('-', 2)
            kept.setdefault(name, []).extend(recordings(path.read_text(errors='replace').splitlines()))
        return write(args.output, kept)
    if not args.cli or not args.engine:
        parser.error('--cli and --engine are needed to record')
    kept = {}
    rng = random.Random(args.seed)
    Handler.rng = random.Random(args.seed + 1)
    server = Server(('127.0.0.1', 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = server.server_address[1]
    jobs = [(name, HOSTS[(run + args.seed) % len(HOSTS)], rng.randrange(1 << 30), run)
            for run in range(args.runs) for name in SCENARIOS if not args.only or name in args.only]
    if args.raw:
        args.raw.mkdir(parents=True, exist_ok=True)
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for job, lines in zip(jobs, pool.map(lambda job: record(args, port, *job[:3]), jobs)):
            name, host, seed, run = job
            if args.raw:
                (args.raw / f'{name}-{run}-{host}.log').write_text('\n'.join(lines))
            kept.setdefault(name, []).extend(recordings(lines))
            print(f'{name} {host}: {sum(bool(LINE.match(line)) for line in lines)} events', flush=True)
    server.shutdown()
    if args.output:
        write(args.output, kept)


if __name__ == '__main__':
    main()
