# SPDX-License-Identifier: MIT
# browser-use's agent surface without the model, as JSON lines on stdin and stdout.
#
# browser-use 1.x gives its model one acting tool, `python`: a persistent Python REPL whose
# namespace holds the browser helpers. This bridge starts the two things Agent.run() starts for
# that tool, a Browser and its Repl, and runs each cell it is sent the way the tool does. Which
# cells are sent is the driver's business (browser-use.mjs); nothing here touches the page.
#
#   {"id": 1, "op": "start"}                -> {"id": 1, "ok": true, "version": ..., "harness": ...}
#   {"id": 2, "op": "exec", "code": "..."}  -> {"id": 2, "ok": true, "output": ..., "error": ..., "images": [bytes, ...]}
#   a request that could not be carried out -> {"id": N, "ok": false, "error": ...}
#
# `output` and `error` are what the tool hands the model for the cell (a failed cell has both),
# `images` the size in bytes of each image the cell showed. End of input, or SIGTERM, stops the
# REPL worker, the browser-harness daemon and Chrome, and removes the temp dir made below;
# Chrome's own temporary profile is removed by the library when it stops Chrome.
import asyncio
import base64
import json
import os
import shutil
import signal
import sys
import tempfile
import threading
from importlib.metadata import version
from pathlib import Path

# Only JSON lines may reach stdout: keep the real stdout for replies and point file descriptor 1
# at stderr, so anything a library or a child process prints lands there. The library's own
# logging already goes to stderr.
replies = os.fdopen(os.dup(1), 'w', encoding='utf-8', newline='\n')
os.dup2(2, 1)
sys.stdout = sys.stderr

# No telemetry (browser-use and browser-harness both read ANONYMIZED_TELEMETRY, browser-harness
# also BH_TELEMETRY), no update checks, no sign-in, and no key that would allow a cloud browser.
os.environ['ANONYMIZED_TELEMETRY'] = 'false'
os.environ['BH_TELEMETRY'] = '0'
os.environ['BROWSER_USE_NO_UPDATE_CHECK'] = '1'
os.environ['BH_UPDATE_CHECK'] = '0'
os.environ['BROWSER_USE_AUTO_LOGIN'] = 'false'
for name in ('BROWSER_USE_API_KEY', 'BU_CDP_URL', 'BU_CDP_WS', 'BU_NAME'):
    os.environ.pop(name, None)

# The workspace, as Agent.workspace: a new temp dir for the REPL's state and cell output.
# browser-harness keeps its daemon's socket, log and state under ~/.config/browser-harness by
# default; here they go into the same temp dir, so a run leaves nothing in the home directory.
# The names are short because a socket's path may be 104 bytes at most.
workspace = Path(tempfile.mkdtemp(prefix='eba-bu-')).resolve()
os.environ['BH_HOME'] = str(workspace / 'h')
os.environ['BH_RUNTIME_DIR'] = str(workspace / 'r')
os.environ['BH_TMP_DIR'] = str(workspace / 't')

from browser_use.browser import Browser  # noqa: E402
from browser_use.repl import Repl  # noqa: E402

# The cell deadline of the `python` tool: Session.cell_timeout_s, plus the 10 s it adds in
# ultrafast mode for the state print.
CELL_TIMEOUT_S = 130


def reply(message):
    replies.write(json.dumps(message) + '\n')
    replies.flush()


async def main():
    browser = None
    repl = None
    loop = asyncio.get_running_loop()
    lines = asyncio.Queue()

    def read_stdin():
        for line in sys.stdin:
            loop.call_soon_threadsafe(lines.put_nowait, line)
        loop.call_soon_threadsafe(lines.put_nowait, None)

    threading.Thread(target=read_stdin, daemon=True).start()
    # SIGTERM ends the cell that is running and then cleans up as end of input does.
    loop.add_signal_handler(signal.SIGTERM, asyncio.current_task().cancel)

    async def start():
        nonlocal browser, repl
        (workspace / 'downloads').mkdir(exist_ok=True)
        # A local Chrome on a fresh temporary profile; every other option is the library's default.
        browser = Browser('chromium', headless=True)
        browser._downloads_dir = workspace / 'downloads'  # as Agent._run: downloads stay in the workspace
        env = await browser.start()
        # As Agent._run builds it for a browser it launched, in the mode that has the `bu` helpers.
        repl = Repl(
            workspace,
            env,
            mode='ultrafast',
            reattach=browser.reattach,
            downloads=browser.list_downloads,
            highlight_actions=True,
        )
        await repl.start()
        return {'version': version('browser-use'), 'harness': version('browser-harness')}

    async def run(code):
        result = await repl.call('exec', code, CELL_TIMEOUT_S)
        return {
            'output': result.get('output') or '',
            'error': result.get('error'),
            'images': [len(base64.b64decode(image['data'])) for image in result.get('images') or []],
        }

    try:
        while (line := await lines.get()) is not None:
            if not line.strip():
                continue
            request = {}
            try:
                request = json.loads(line)
                if request.get('op') == 'start':
                    answer = await start()
                elif request.get('op') == 'exec':
                    answer = await run(request['code'])
                else:
                    raise ValueError(f'unknown op {request.get("op")!r}')
                reply({'id': request.get('id'), 'ok': True, **answer})
            except Exception as error:
                reply({'id': request.get('id'), 'ok': False, 'error': f'{type(error).__name__}: {error}'})
    finally:
        try:
            if repl is not None:
                await repl.close()
        finally:
            if browser is not None:
                await browser.stop()


try:
    asyncio.run(main())
except asyncio.CancelledError:
    pass
finally:
    shutil.rmtree(workspace, ignore_errors=True)
