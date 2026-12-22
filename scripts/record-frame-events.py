#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Record the order in which Chromium reports frames moving between sessions.

Serves small pages on several local sites, has iframes move between those sites
with random delays, and writes what the engine received about frames as one
event per line, a blank line between recordings. native/browser/tests/frame_ownership_test.cc replays the
recordings and checks the orders it explores against them. Record again when the
CEF pin changes:

  python3 scripts/record-frame-events.py --cli CONTROL --engine ENGINE \\
      --output native/browser/tests/frame-events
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
import subprocess
import tempfile
import threading
import time
import urllib.parse

# The frame a scenario moves is #f. Each step is a site the frame goes to, 'x' to
# remove it, 'self' for the page itself to leave, or 'back' for history.back().
SCENARIOS = {
    'cross-site-load': ['b'],
    'same-then-cross': ['a', 'b'],
    'same-process': ['a', 'a', 'a'],
    'child-navigates': ['b', 'b', 'b'],
    'cross-then-home': ['b', 'a'],
    'cross-to-cross': ['b', 'c'],
    'round-trips': ['a', 'b', 'a', 'b', 'a'],
    'moves-then-removed': ['a', 'b', 'x'],
    'page-leaves': ['b', 'self', 'back'],
    'restored': ['restored'],
    'nested-home': ['nest'],
    'busy-parent': ['busy'],
    'called-off': ['called-off'],
    'empty-document': ['empty'],
    'crash-then-next': ['b', 'b'],
    'crash-then-home': ['b', 'a'],
    'crash-then-removed': ['b', 'x'],
}
KEEP = {'Target.attachedToTarget', 'Target.detachedFromTarget', 'Page.frameAttached',
        'Page.frameNavigated', 'Page.frameDetached', 'Runtime.executionContextCreated',
        'Runtime.executionContextDestroyed', 'Runtime.executionContextsCleared',
        'Inspector.targetCrashed', 'Page.frameTree'}
LINE = re.compile(r'^native event (\S+) session=(\S*): (.*)$')
OWNERS = re.compile(r'^native owners (.*)$')


class Handler(http.server.BaseHTTPRequestHandler):
    rng = random.Random(0)

    def log_message(self, *args):
        pass

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        query = urllib.parse.parse_qs(url.query)
        port = self.server.server_address[1]
        site = lambda name: f'http://{name}.localhost:{port}'
        time.sleep(self.rng.choice([0, 0, 0.002, 0.01, 0.04]))
        if url.path == '/none':
            self.send_response(204)
            self.end_headers()
            return
        if url.path == '/top':
            steps, waits = SCENARIOS[query['s'][0]], json.loads(query['w'][0])
            script = f'''
              const steps = {json.dumps(steps)}, waits = {json.dumps(waits)};
              const sleep = ms => new Promise(r => setTimeout(r, ms));
              const spin = ms => {{ const end = performance.now() + ms; while (performance.now() < end); }};
              // The page is busy while its frame moves away, so what its process still has to
              // say about the frame comes late.
              const busy = async () => {{
                for (let i = 0; i < 24; ++i) {{
                  const f = document.createElement('iframe');
                  f.src = '{site('a')}/leaf?' + i;
                  document.body.append(f);
                  await sleep(Math.random() * (i % 2 ? 60 : 8));
                  // Every other time the first document is left waiting to commit in this
                  // process while the frame is already sent on.
                  if (i % 2 === 0) spin(20 + Math.random() * 40);
                  f.src = '{site('b')}/leaf?' + i;
                  spin(Math.random() < 0.3 ? 0 : 30 + Math.random() * 120);
                  await sleep(60);
                }}
              }};
              // Frames that start to move away and are sent for a document that never comes, some
              // of them on to another one.
              const calledOff = async () => {{
                for (let i = 0; i < 12; ++i) {{
                  const f = document.createElement('iframe');
                  f.src = '{site('a')}/leaf?' + i;
                  document.body.append(f);
                  await sleep(Math.random() * 60);
                  for (let k = 0; k < 3; ++k) {{
                    f.src = '{site('b')}/leaf?' + i;
                    await sleep(Math.random() * 40);
                    if (Math.random() < 0.7) f.src = '{site('a')}/none';
                    await sleep(Math.random() * 50);
                  }}
                }}
              }};
              // A page with frames of its own process and others, left and returned to, whose
              // frames then move again.
              const restored = async () => {{
                const add = src => {{
                  const f = document.createElement('iframe'); f.src = src; document.body.append(f);
                  return f;
                }};
                const near = add('{site('a')}/leaf?near'), far = add('{site('b')}/leaf?far');
                add('{site('b')}/nest');
                addEventListener('pageshow', async event => {{
                  if (!event.persisted) return;
                  await sleep(waits[0]);
                  if (Math.random() < 0.5) near.src = '{site('b')}/leaf?left';
                  await sleep(Math.random() * 60);
                  if (Math.random() < 0.5) far.src = '{site('a')}/leaf?home';
                  await sleep(Math.random() * 60);
                  if (Math.random() < 0.3) near.remove();
                }});
                await sleep(200 + waits[0]);
                location.href = '{site('c')}/leaf?back=1';
              }};
              // Frames that a script looks into while they still have the empty document they
              // were made with. The first one from the same site takes over its window.
              const empty = async () => {{
                for (let i = 0; i < 12; ++i) {{
                  const f = document.createElement('iframe');
                  f.src = '{site('a')}/none';
                  document.body.append(f);
                  if (Math.random() < 0.7) f.contentWindow.looked = true;
                  await sleep(Math.random() * 60);
                  if (Math.random() < 0.3) {{
                    f.src = '{site('b')}/leaf?' + i;
                    await sleep(Math.random() * 40);
                    if (Math.random() < 0.7) f.src = '{site('a')}/none';
                    await sleep(Math.random() * 50);
                  }}
                  f.src = '{site('a')}/leaf?' + i;
                  await sleep(Math.random() * 60);
                  if (Math.random() < 0.3) f.src = '{site('b')}/leaf?' + i;
                  if (Math.random() < 0.3) f.src = '{site('a')}/leaf?again=' + i;
                }}
              }};
              const go = async () => {{
                if (steps[0] === 'empty') return empty();
                if (steps[0] === 'busy') return busy();
                if (steps[0] === 'called-off') return calledOff();
                if (steps[0] === 'restored') return restored();
                if (performance.getEntriesByType('navigation')[0].type === 'back_forward') return;
                const f = document.createElement('iframe'); f.id = 'f';
                let first = true;
                for (const [i, step] of steps.entries()) {{
                  if (step === 'x') f.remove();
                  else if (step === 'self') {{ location.href = '{site('c')}/leaf?back=1'; return; }}
                  else f.src = step === 'nest' ? '{site('b')}/nest' :
                      `http://${{step}}.localhost:{port}/leaf?${{i}}`;
                  if (first) document.body.append(f);
                  first = false;
                  await sleep(waits[i]);
                }}
              }};
              go();'''
            body = f'<!doctype html><title>top</title><body><script>{script}</script>'
        elif url.path == '/nest':
            body = f'<!doctype html><iframe src="{site("a")}/leaf"></iframe>'
        else:
            back = '<script>setTimeout(() => history.back(), 150)</script>' if 'back' in query else ''
            body = f'<!doctype html><title>leaf</title><p>leaf</p>{back}'
        data = body.encode()
        self.send_response(200)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass


def reduce(lines):
    """The frame events of one page with ids shortened to F0, S0, C0 in order of appearance."""
    names = {}

    def short(kind, value):
        if not value:
            return '-'
        return names.setdefault((kind, value), f'{kind}{sum(k == kind for k, _ in names)}')

    rows, last = [], None
    for line in lines:
        owners = OWNERS.match(line)
        if owners and rows:
            # What the engine made of the event: frame, parent, session, contexts.
            state = [[short('F', frame), short('F', parent), short('S', session), short('C', main),
                      short('C', dom), crashed or '-']
                     for frame, parent, session, main, dom, crashed in json.loads(owners[1])]
            state = ['engine'] + [','.join(row) for row in sorted(state)]
            # Only when it changes.
            if state != last:
                rows.append(state)
                last = state
            continue
        match = LINE.match(line)
        if not match or match[1] not in KEEP:
            continue
        method, session = match[1], short('S', match[2])
        try:
            data = json.loads(match[3])
        except json.JSONDecodeError:
            raise SystemExit(f'Cut off event: {line[:200]}')
        if method == 'Target.attachedToTarget':
            if data['targetInfo']['type'] != 'iframe':
                continue
            rows.append(['attached', session, short('S', data['sessionId']),
                         short('F', data['targetInfo']['targetId']),
                         short('F', data['targetInfo'].get('parentFrameId'))])
        elif method == 'Target.detachedFromTarget':
            if ('S', data['sessionId']) in names:
                rows.append(['detached', session, short('S', data['sessionId'])])
        elif method == 'Page.frameTree':
            # The answer to Page.getFrameTree, each frame after the one it is in.
            left = [data]
            while left:
                node = left.pop(0)
                rows.append(['tree', session, short('F', node['frame']['id']),
                             short('F', node['frame'].get('parentId'))])
                left += node.get('childFrames', [])
        elif method == 'Page.frameAttached':
            rows.append(['frame-attached', session, short('F', data['frameId']),
                         short('F', data['parentFrameId'])])
        elif method == 'Page.frameNavigated':
            frame = data['frame']
            rows.append(['navigated', session, short('F', frame['id']),
                         short('F', frame.get('parentId')), short('L', frame['loaderId']),
                         data.get('type', 'Navigation')])
        elif method == 'Page.frameDetached':
            rows.append(['frame-' + data.get('reason', 'remove'), session, short('F', data['frameId'])])
        elif method == 'Runtime.executionContextCreated':
            context = data['context']
            aux = context.get('auxData', {})
            world = 'main' if aux.get('isDefault') else \
                'dom' if context['name'] == '__suitecut_dom__' else ''
            if world and aux.get('frameId'):
                rows.append(['context', session, short('F', aux['frameId']), world,
                             str(context['id']), short('C', context['uniqueId'])])
        elif method == 'Runtime.executionContextDestroyed':
            rows.append(['context-destroyed', session, str(data['executionContextId']),
                         short('C', data.get('executionContextUniqueId'))])
        elif method == 'Inspector.targetCrashed':
            rows.append(['crashed', session])
        else:
            rows.append(['contexts-cleared', session])
    return [' '.join(row) for row in rows]


def kill_frame_process(pid, log):
    """Kills the engine's renderers, newest first, until a child session reports the crash."""
    table = subprocess.run(['ps', '-A', '-o', 'pid=,ppid=,command='], text=True,
                           capture_output=True).stdout.splitlines()
    rows = [line.split(None, 2) for line in table]
    renderers = [int(row[0]) for row in rows if row[1] == pid and '--type=renderer' in row[2]]
    for renderer in sorted(renderers, reverse=True)[:-1]:  # The oldest is the page's own.
        os.kill(renderer, signal.SIGKILL)
        time.sleep(0.7)
        if re.search(r'native event Inspector.targetCrashed session=\S', log.read_text(errors='replace')):
            return


def record(args, port, name, run, waits):
    """Runs one scenario in an engine of its own; returns what the engine logged."""
    with tempfile.TemporaryDirectory(prefix='sc-frames-') as directory:
        os.chmod(directory, 0o700)
        log = Path(directory, 'engine.log')
        wrapper = Path(directory, 'engine')
        wrapper.write_text('#!/bin/sh\nexport SUITECUT_NATIVE_PROTOCOL_DIAGNOSTICS=1\n'
                           f'echo $$ >{shlex.quote(directory)}/pid\n'
                           f'exec {shlex.quote(str(args.engine.resolve()))} "$@" 2>>{shlex.quote(str(log))}\n')
        wrapper.chmod(0o700)
        command = [str(args.cli.resolve()), '--session', 'frames', '--session-dir', directory]

        def cli(*words):
            return subprocess.run(command + list(words), text=True, capture_output=True, timeout=60)

        opened = cli('--backend', 'cef', '--browser', str(wrapper), '--timeout-ms', '8000',
                     '--response', 'none', 'open', 'about:blank')
        if opened.returncode:
            raise SystemExit(opened.stdout + opened.stderr)
        try:
            # A snapshot has the engine keep a DOM world in every frame from here on. Half the
            # runs go without one, as a page no tool has read does.
            if run % 2:
                cli('snapshot')
            query = urllib.parse.urlencode({'s': name, 'w': json.dumps(waits)})
            # A page that leaves while it loads makes navigate time out; the events still count.
            cli('--response', 'none', 'open', f'http://a.localhost:{port}/top?{query}')
            if name.startswith('crash-'):
                time.sleep(0.4)
                kill_frame_process(Path(directory, 'pid').read_text().strip(), log)
            time.sleep(sum(waits) / 1000 + {'page-leaves': 1.2, 'restored': 2, 'busy-parent': 5.5, 'called-off': 4}.get(name, 0.6))
            cli('frames')
        finally:
            cli('close')
        return log.read_text(errors='replace').splitlines()


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--cli', type=Path, required=True)
    parser.add_argument('--engine', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--runs', type=int, default=12, help='Runs of each scenario')
    parser.add_argument('--jobs', type=int, default=4, help='Engines to run at once')
    parser.add_argument('--seed', type=int, default=1)
    parser.add_argument('--only', choices=sorted(SCENARIOS), help='Record this scenario alone')
    parser.add_argument('--raw', type=Path, help='Also keep the unreduced engine output here')
    args = parser.parse_args()
    rng = random.Random(args.seed)
    Handler.rng = random.Random(args.seed + 1)
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = server.server_address[1]
    args.output.mkdir(parents=True, exist_ok=True)
    # A frame whose process is to be killed stays where it is until that is done.
    jobs = [(name, run, [4000 if name.startswith('crash-') and not i else
                         rng.choice([0, 0, 1, 3, 10, 30, 80, 250]) for i, _ in enumerate(steps)])
            for run in range(args.runs) for name, steps in SCENARIOS.items()
            if args.only in (None, name)]
    recordings = {name: {} for name in SCENARIOS}
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for (name, run, _), lines in zip(jobs, pool.map(lambda job: record(args, port, *job), jobs)):
            if args.raw:
                args.raw.mkdir(parents=True, exist_ok=True)
                (args.raw / f'{name}-{run}.log').write_text('\n'.join(lines))
            recordings[name].setdefault('\n'.join(reduce(lines)), []).append(run)
    for name, found in recordings.items():
        if not found:
            continue
        ordered = sorted(found, key=lambda r: (-len(found[r]), r))
        (args.output / f'{name}.txt').write_text('\n\n'.join(ordered) + '\n')
        print(f'{name}: {args.runs} runs, {len(found)} different orders')
    server.shutdown()


if __name__ == '__main__':
    main()
