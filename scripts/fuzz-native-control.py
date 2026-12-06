#!/usr/bin/env python3
"""Fuzzes the control CLI's session worker over its Unix socket.

Opens a session against a test engine that speaks the SuiteCut protocol, then
sends the worker malformed and well-formed frames. Every answer must be one
framed JSON object with a boolean "ok"; a frame the worker cannot have parsed
must be refused; a well-formed request must be answered; and the worker must
keep its pid, descriptors and threads and not grow. The seed is fixed unless
--seed says otherwise, so a failure reproduces. This is not CEF execution
evidence.
"""
import argparse
import errno
import json
import os
from pathlib import Path
import random
import socket
import struct
import subprocess
import tempfile
import time


def seed_argument(text):
    """A seed as the report and the failure messages print it: 0x-prefixed hex, or decimal."""
    return int(text, 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cli', required=True, type=Path)
    parser.add_argument('--engine', required=True, type=Path)
    parser.add_argument('--iterations', type=int, default=10000)
    parser.add_argument('--seed', type=seed_argument, default=0x53455353494F4E,
                        help='Random seed (default: the fixed seed CI runs)')
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--exchange-timeout', type=float, default=3.0, metavar='SECONDS',
                        help='How long one exchange may wait for the worker; raise it on shared CI runners')
    args = parser.parse_args()
    if not 1 <= args.iterations <= 1000000:
        parser.error('iterations must be 1..1000000')
    rng = random.Random(args.seed)
    started = time.monotonic()
    with tempfile.TemporaryDirectory(prefix='sc-fuzz-') as directory:
        os.chmod(directory, 0o700)
        command = [str(args.cli.resolve()), '--session', 'fuzz', '--session-dir', directory]

        def cli(*words):
            result = subprocess.run(command + list(words), text=True, capture_output=True, timeout=45)
            if result.returncode:
                raise RuntimeError(result.stdout + result.stderr)
            value = json.loads(result.stdout)
            if not value['ok']:
                raise RuntimeError(str(value))
            return value['result']

        def memory(pid):
            if Path('/proc').is_dir():
                status = Path(f'/proc/{pid}/status').read_text().splitlines()
                rss = next(int(line.split()[1])*1024 for line in status if line.startswith('VmRSS:'))
                return {'rss': rss, 'fds': len(list(Path(f'/proc/{pid}/fd').iterdir())),
                        'threads': len(list(Path(f'/proc/{pid}/task').iterdir()))}
            # macOS has no /proc: ps gives RSS (KiB) and one line per thread,
            # lsof one 'f' line per open descriptor.
            rss = int(subprocess.check_output(['/bin/ps', '-o', 'rss=', '-p', str(pid)], text=True).strip())*1024
            fds = subprocess.check_output(['/usr/sbin/lsof', '-n', '-P', '-a', '-p', str(pid), '-d', '0-65535', '-F', 'f'],
                                          text=True).splitlines()
            threads = subprocess.check_output(['/bin/ps', '-M', '-p', str(pid)], text=True).splitlines()
            return {'rss': rss, 'fds': sum(line.startswith('f') for line in fds), 'threads': len(threads) - 1}

        def exchange(wire):
            """Sends one connection's bytes; returns the worker's answer, or None for no answer."""
            with socket.socket(socket.AF_UNIX) as client:
                client.settimeout(args.exchange_timeout)
                client.connect(directory+'/fuzz.sock')
                client.sendall(wire)
                try:
                    client.shutdown(socket.SHUT_WR)
                except OSError as error:
                    # macOS refuses shutdown once the worker has closed the
                    # connection (Linux allows it); a rejection is fine.
                    if error.errno != errno.ENOTCONN:
                        raise
                # Drain every response so a successful parse exercises write framing.
                data = bytearray()
                while True:
                    part = client.recv(65536)
                    if not part:
                        break
                    data.extend(part)
                    if len(data) > 8*1024*1024+4:
                        raise AssertionError('Response exceeded byte budget')
                if not data:
                    return None
                assert len(data) >= 4, 'Answer shorter than its length prefix'
                size, = struct.unpack('<I', data[:4])
                assert size == len(data)-4, 'Answer length prefix differs from its body'
                answer = json.loads(data[4:])
                assert isinstance(answer, dict) and isinstance(answer.get('ok'), bool), answer
                return answer

        cli('--backend', 'cef', '--browser', str(args.engine.resolve()),
            '--browser-arg', '--simple-test-engine', 'open')
        pid = cli('status')['pid']
        samples = []
        try:
            seeds = [None, [], {}, {'request': None}, {'request': {'tool': 42}},
                     {'request': {'tool': 'observe', 'arguments': {'format': 'compact'}}, 'profiles': 'core'},
                     {'request': {'tool': 'act', 'arguments': {'actions': []}}, 'profiles': 'core'},
                     {'request': {'tool': 'profiles'}, 'profiles': 'all'},
                     {'request': {'tool': 'evaluate', 'arguments': {'expression': 'forbidden'}}, 'profiles': 'core'},
                     {'request': {'tool': '_session_status'}}]
            previous = 'nothing sent yet'
            for iteration in range(args.iterations):
                seed = rng.choice(seeds)
                payload = json.dumps(seed, separators=(',', ':')).encode()
                mode = iteration % 7
                # unparsable: the worker cannot have read a request from these bytes.
                # intact: the bytes are one whole frame holding the seed.
                unparsable = intact = False
                if mode == 0:
                    wire = struct.pack('<I', rng.choice([0, 0xffffffff, 4194305]))
                    unparsable = True
                elif mode == 1:
                    kept = rng.randrange(len(payload)+1)
                    wire = struct.pack('<I', len(payload))+payload[:kept]
                    unparsable, intact = kept < len(payload), kept == len(payload)
                elif mode == 2:
                    payload = bytearray(payload)
                    for _ in range(rng.randrange(1, 7)):
                        payload[rng.randrange(len(payload))] = rng.randrange(256)
                    wire = struct.pack('<I', len(payload))+payload
                elif mode == 3:
                    wire = bytes(rng.randrange(256) for _ in range(rng.randrange(4)))
                    unparsable = True
                else:
                    wire = struct.pack('<I', len(payload))+payload
                    intact = True
                where = f'iteration {iteration} (seed {args.seed:#x}, mode {mode}, sent {wire[:64].hex()})'
                answer = None
                try:
                    answer = exchange(wire)
                except (ConnectionResetError, BrokenPipeError):
                    # Rejecting an oversized prefix may leave unread caller
                    # bytes, or close before the rest is sent.
                    assert not intact, f'Worker dropped a well-formed request at {where}'
                except TimeoutError:
                    raise TimeoutError(f'Worker gave no answer within {args.exchange_timeout} s at {where}') from None
                except (AssertionError, ValueError) as error:
                    raise AssertionError(f'Malformed answer at {where}: {error}') from None
                except OSError as error:
                    # The socket is gone: what killed the worker was sent before this.
                    raise RuntimeError(f'Worker unreachable at {where}: {error}; before it, {previous}') from None
                previous = where
                if unparsable:
                    assert answer is None or not answer['ok'], f'Worker accepted unparsable bytes at {where}: {answer}'
                if intact:
                    assert answer is not None, f'Worker gave a well-formed request no answer at {where}'
                    # Only _session_status is a request the worker itself must grant.
                    granted = isinstance(seed, dict) and seed.get('request') == {'tool': '_session_status'}
                    refused = not isinstance(seed, dict) or not isinstance(seed.get('request'), dict) \
                        or not isinstance(seed['request'].get('tool'), str)
                    if granted:
                        assert answer['ok'] and answer['result']['pid'] == pid, f'Wrong status at {where}: {answer}'
                    if refused:
                        assert not answer['ok'], f'Worker accepted a request with no tool at {where}: {answer}'
                if iteration in {min(499, args.iterations//3), args.iterations-1}:
                    assert cli('status')['pid'] == pid
                    samples.append(memory(pid))
            assert samples[-1]['fds'] == samples[0]['fds'], samples
            assert samples[-1]['threads'] == samples[0]['threads'], samples
            assert samples[-1]['rss']-samples[0]['rss'] < 32*1024*1024, samples
            cli('close')
            assert not cli('status')['running']
        finally:
            try:
                cli('close')
            except Exception:
                pass
    report = {'ok': True, 'seed': f'{args.seed:#x}', 'iterations': args.iterations,
              'seconds': round(time.monotonic()-started, 3), 'workerSamples': samples,
              'scope': 'Controlled native engine/IPC; bounded retention samples, not whole-browser leak proof'}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps(report))


if __name__ == '__main__':
    main()
