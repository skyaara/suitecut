#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the checker: plant one bug at a time in the engine's network code and see that it is noticed.

Each bug below is a small change to one header of native/browser/network. The checker is built
against a copy with that change, outside the source tree, and has to report a broken rule at a
size smaller than the one CTest runs. One that is missed is a hole in the rules or the model.

  python3 model-checking/network/plant_bugs.py --build ENGINE_BUILD
  python3 model-checking/network/plant_bugs.py --build ENGINE_BUILD --only 'login|preflight'
  python3 model-checking/network/plant_bugs.py --check

ENGINE_BUILD is a Ninja build of native/browser on Linux with SUITECUT_BUILD_BROWSER_CHECKS=ON in
which suitecut-network-order-test is built. --check builds nothing: it says whether every bug can
still be planted, which it cannot once the line it changes is written differently. Change the bug
here then, together with the line.
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
HEADERS = ROOT / 'native/browser/network'
TARGET = 'suitecut-network-order-test'

# (what goes wrong, header, the code, what it is changed to)
BUGS = [
    ('receipts of a live request expire', 'network_controls.h',
     'headers, going ? 0 : now_() + 30000',
     'headers, now_() + 30000'),
    ('an early receipt expires', 'network_controls.h',
     '      request_extras_->Live(native_id);\n'
     '      response_extras_->Live(native_id);\n',
     ''),
    ("a worker's headers are given up", 'network_controls.h',
     '    if (worker) return;\n',
     ''),
    ('old document: requests kept', 'network_controls.h',
     '          return request.frame == frame && request.session == session && !request.loader.empty() &&\n'
     '                 request.loader != loader && !MovesOn(request);',
     '          return false && request.frame == frame && request.session == session && request.loader != loader;'),
    ('a new navigation ends with the old document', 'network_controls.h',
     'request.loader != loader && !MovesOn(request);',
     'request.loader != loader;'),
    ("the new document's requests end", 'network_controls.h',
     '                 request.loader != loader && !MovesOn(request);',
     '                 !MovesOn(request);'),
    ('a crash ends nothing', 'network_controls.h',
     'return request.session == session && !MovesOn(request); },\n'
     '        "Process crashed"',
     'return false && request.session == session; },\n'
     '        "Process crashed"'),
    ('a crash ends a navigation on its way', 'network_controls.h',
     'return request.session == session && !MovesOn(request); },\n'
     '        "Process crashed"',
     'return request.session == session; },\n'
     '        "Process crashed"'),
    ('a closed frame session ends its navigation', 'network_controls.h',
     'return request.session == session && !(frame && MovesOn(request));\n'
     '        },\n'
     '        "Target closed");',
     'return request.session == session;\n'
     '        },\n'
     '        "Target closed");'),
    ('a closed session ends nothing', 'network_controls.h',
     'return request.session == session && !(frame && MovesOn(request));\n'
     '        },\n'
     '        "Target closed");',
     'return false && frame;\n'
     '        },\n'
     '        "Target closed");'),
    ('a destroyed worker ends nothing', 'network_controls.h',
     'return request.native_id == target && request.WorkerScript();',
     'return false && request.native_id == target;'),
    ('a closing session still counts', 'network_controls.h',
     '    // Its unanswered commands fail next. That is not a failure to configure what is left.\n'
     '    sessions_.erase(session);\n',
     ''),
    ('late redirects start again', 'network_controls.h',
     'if (!going && data->HasKey("redirectResponse") && Over(native_id)) return;',
     ''),
    ('a redirect forgets the sent headers', 'network_controls.h',
     'if (old.request_headers_expected) request_extras_->Expect(native_id, old.logical_id);',
     ''),
    ('a redirect forgets the answer headers', 'network_controls.h',
     'if (old.response_headers_expected) response_extras_->Expect(native_id, old.logical_id);',
     ''),
    ('a hop held early is not marked', 'network_controls.h',
     '          request.held = true;\n'
     '          urls.pop_front();',
     '          urls.pop_front();'),
    ('an unrouted hold is not marked', 'network_controls.h',
     '      HeldHop(network, info->GetString("url").ToString());\n',
     ''),
    ('a frame that left keeps its requests', 'network_controls.h',
     'return request.frame == frame && request.session == session && !MovesOn(request);',
     'return false && request.frame == frame && request.session == session;'),
    ('a navigation stays where it began', 'network_controls.h',
     '        if (request.session != session) MoveRequest(request, session);\n',
     ''),
    ('a shown navigation is not marked', 'network_controls.h',
     '        request.shown = true;\n',
     ''),
    ('requests of the other process end early', 'network_controls.h',
     'return request.frame == frame && request.session == session && !request.loader.empty() &&',
     'return request.frame == frame && !request.loader.empty() &&'),
    ('headers of what had ended are given up', 'network_controls.h',
     '      if (request.session == session && request.given_up)\n'
     '        abandoned',
     '      if (request.session == session)\n'
     '        abandoned'),
    ('a script shows the headers of its redirect', 'network_controls.h',
     '      if (known->held) ExpectUnreported(native);\n',
     ''),
    ('a script held early shows those of its redirect', 'network_controls.h',
     '          for (size_t i = 1; i < urls.size(); ++i) ExpectUnreported(native_id);\n',
     ''),
    ('an ended request forgets its headers', 'network_controls.h',
     '        if (!request.response) request_extras_->Expect(native_id, request.logical_id);\n'
     '        early_',
     '        early_'),
    ('late reports are not noticed', 'network_controls.h',
     'if (orphan || over || Late(requests_.at(native_id))) {',
     'if (orphan || over) {'),
    ('orphan preflights are not noticed', 'network_controls.h',
     'if (orphan || over || Late(requests_.at(native_id))) {',
     'if (over || Late(requests_.at(native_id))) {'),
    ('preflights of an ended request are not noticed', 'network_controls.h',
     'if (orphan || over || Late(requests_.at(native_id))) {',
     'if (orphan || Late(requests_.at(native_id))) {'),
    ('removed frames are forgotten', 'network_controls.h',
     '      return true;\n'
     '    const auto shown = documents_.find(request.frame);',
     '      return false;\n'
     '    const auto shown = documents_.find(request.frame);'),
    ('a claimed preflight still runs out', 'network_controls.h',
     'return check == requests_.end() || check->second.preflight_parent == native_id;',
     'return check == requests_.end();'),
    ('a claimed document still runs out', 'network_controls.h',
     '(request->second.loader == loader ||',
     '(false ||'),
    ('a failed request forgets its headers', 'network_controls.h',
     'if (!request.response) request_extras_->Expect(native_id, request.logical_id);',
     ''),
    ('ended requests keep their receipts', 'network_controls.h',
     '  void CompleteExtras(const Request& request) {\n',
     '  void CompleteExtras(const Request& request) {\n'
     '    if (disposed_ || true) return;\n'),
    ('an ended request leaves its preflight', 'network_controls.h',
     '        Settle(logical);\n'
     '        EndPreflights(native_id);',
     '        Settle(logical);'),
    ('a call-off leaves its preflight', 'network_controls.h',
     '    Settle(logical);\n'
     '    EndPreflights(native);',
     '    Settle(logical);'),
    ('a request does not move', 'network_controls.h',
     'const auto previous = std::exchange(request.session, session);',
     'const auto previous = request.session;'),
    ('interception is dropped too early', 'network_controls.h',
     'if (intercepted && routes_.empty()) retained_admission_ = true;',
     ''),
    ("a closed session's failure counts", 'network_controls.h',
     'if (!success && (disposed_ || sessions_.contains(session))) {',
     'if (!success) {'),
    ('the host is asked about ended requests', 'network_controls.h',
     'if (!network.empty() && Over(network)) plan.candidates.clear();',
     ''),
    ('ended preflights are held', 'network_controls.h',
     '!Over(network) &&\n',
     '\n'),
    ('a hop is asked about by the id of another', 'network_controls.h',
     'if (known && (known->WorkerScript() || (!known->held && known->url == url))) {',
     'if (known) {'),
    ('a held hop is not marked', 'network_controls.h',
     '      known->held = true;\n',
     ''),
    ('interception outlives what expired', 'network_controls.h',
     'if (!expired.empty()) MaybeReleaseAdmittedPolicy();',
     ''),
    ('questions about ended requests stay open', 'network_controls.h',
     '    Publish(event);\n'
     '    FinishWaiters(request);\n'
     '    Settle(logical);\n'
     '    EndPreflights(native);',
     '    Publish(event);\n'
     '    Settle(logical);\n'
     '    EndPreflights(native);'),
    ('ended requests are kept', 'network_controls.h',
     '    FinishWaiters(request);\n'
     '    Settle(logical);\n'
     '    EndPreflights(native);',
     '    FinishWaiters(request);\n'
     '    EndPreflights(native);'),
    ('released requests are forgotten', 'network_controls.h',
     '    released_natives_.insert_or_assign(answer.native_id, id);\n',
     ''),
    ('receipts go to the last hop', 'network_response_extras.h',
     'chains_[request].expected.push_back(logical);',
     'chains_[request].expected.push_front(logical);'),
    ('receipts come out backwards', 'network_response_extras.h',
     'found->second.receipts.push_back(headers->Copy(false));',
     'found->second.receipts.push_front(headers->Copy(false));'),
    ('expired preflights stay held', 'network_preflights.h',
     '      Dispatch(state, entry, "Fetch.continueRequest", params, 0);\n'
     '    }\n'
     '  }',
     '    }\n'
     '  }'),
    ('refused preflights are kept', 'network_preflights.h',
     '        [state, key, entry](bool, const std::string&) {\n'
     '          if (state->closed) return;',
     '        [state, key, entry](bool ok, const std::string&) {\n'
     '          if (state->closed || !ok) return;'),
    ('held preflights of a closed session are kept', 'network_preflights.h',
     '      if (it->second->session == session)\n'
     '        it = state->entries.erase(it);',
     '      if (it->second->session == session && false)\n'
     '        it = state->entries.erase(it);'),
    ('a repeated login is not answered', 'network_authentication.h',
     '    pending_.erase(key);\n'
     '    auto input',
     '    if (pending_.contains(key)) return;\n'
     '    auto input'),
    ('ended requests keep their login', 'network_authentication.h',
     '      EraseAttempt(key);\n'
     '    }\n'
     '  }\n'
     '  void NetworkMoved',
     '    }\n'
     '  }\n'
     '  void NetworkMoved'),
    ('logins are not intercepted for', 'network_controls.h',
     'const bool active = intercepted || authentication_->enabled();',
     'const bool active = intercepted;'),
    ('reports do not wait for a body', 'network_body_publication.h',
     '      if (preparations_.contains(events_.front().preparation)) break;\n',
     ''),
    ('a slow body holds the rest for good', 'network_body_publication.h',
     '    if (preparations_.contains(head.preparation)) {\n'
     '      auto',
     '    if (false) {\n'
     '      auto'),
    ('a body is not taken', 'network_body_publication.h',
     '    taken_.insert(id);\n'
     '    CompleteWaiters(id, true, true, "");\n'
     '    return true;',
     '    return true;'),
    ('taken bodies stay reserved', 'network_body_publication.h',
     '    reservations_.erase(found);\n'
     '    taken_.insert(id);',
     '    taken_.insert(id);'),
    ('a missing body holds the rest', 'network_post_preparation.h',
     '          } else\n'
     '            fields->SetBool("postDataUnavailable", true);\n'
     '          // A read',
     '          } else\n'
     '            return;\n'
     '          // A read'),
    ('waiting events come last first', 'network_body_publication.h',
     'events_.push_back({event->Copy(false)',
     'events_.push_front({event->Copy(false)'),
    ('a kept page starts its requests again', 'network_controls.h',
     '      if (!going) return;\n'
     '      auto& request = current->second;',
     '      if (current == requests_.end()) return;\n'
     '      auto& request = current->second;'),
    ('a newer navigation runs out', 'network_controls.h',
     '(brought && request->second.frame == frame',
     '(false && request->second.frame == frame'),
    ('the hop before loses its headers', 'network_response_extras.h',
     '  void Abandon(const std::string& request, const std::string& logical) {\n'
     '    const auto found = chains_.find(request);\n'
     '    if (found == chains_.end() || !std::erase(found->second.expected, logical)) return;\n',
     '  void Abandon(const std::string& request, const std::string& logical) {\n'
     '    const auto found = chains_.find(request);\n'
     '    if (found == chains_.end() || !std::erase(found->second.expected, logical)) return;\n'
     '    for (const auto& other : std::exchange(found->second.expected, {})) missing_(other, "closed");\n'),
    ('what the engine ends forgets its headers', 'network_controls.h',
     '    if (!request.response && request.held && !early_.contains(request.native_id))\n'
     '      request_extras_',
     '    if (false)\n'
     '      request_extras_'),
    ('what the engine ends takes the headers of its next hop', 'network_controls.h',
     '    if (!request.response && request.held && !early_.contains(request.native_id))',
     '    if (!request.response && request.held)'),
    ('what the engine ends takes headers nobody held', 'network_controls.h',
     '    if (!request.response && request.held && !early_.contains(request.native_id))',
     '    if (!request.response && !early_.contains(request.native_id))'),
    ('a request let go loses its late headers', 'network_controls.h',
     '              released->second.request_headers_ready = true;\n',
     '              released->second.info->Remove("headers");\n'),
    ('the page ends a service worker script', 'network_controls.h',
     '    if (going && method == "Network.loadingFinished" && current->second.WorkerScript() &&',
     '    if (false && going && method == "Network.loadingFinished" && current->second.WorkerScript() &&'),
    ('a passed navigation of an open session', 'network_controls.h',
     '          (brought ? Serial(request.logical_id) < brought : !sessions_.contains(request.session)) &&',
     '          !sessions_.contains(request.session) && (!brought || Serial(request.logical_id) < brought) &&'),
    ('passed navigations are not expected', 'network_controls.h',
     '          unclaimed_.emplace(native, now_() + 30000).second)',
     '          false)'),
    ('a slow request forgets its login', 'network_authentication.h',
     '        if (going && going(it->second.network)) {',
     '        if (false) {'),
    ('an ended request keeps its login', 'network_controls.h',
     '    authentication_->NetworkFinished(request.session, native);\n',
     ''),
    ('a late body is taken back', 'network_post_preparation.h',
     '&& body && !named)',
     '&& body)'),
    ('the page is told while it goes', 'network_controls.h',
     '    disposed_ = true;\n'
     '    if (bodies_) bodies_->publication().Clear();\n'
     '    if (post_reads_) post_reads_->Clear();\n'
     '    GlobalRoute',
     '    if (post_reads_) post_reads_->Clear();\n'
     '    GlobalRoute'),
    ('a body is handed over while the page goes', 'network_controls.h',
     '    if (bodies_) bodies_->publication().Clear();\n'
     '    if (post_reads_) post_reads_->Clear();\n'
     '    GlobalRoute',
     '    if (post_reads_) post_reads_->Clear();\n'
     '    GlobalRoute'),
]


def planted(bug):
    """The changed header's text, or None if the code to change is not there exactly once."""
    _, header, old, new = bug
    text = (HEADERS / header).read_text()
    return text.replace(old, new) if text.count(old) == 1 else None


def build_commands(build):
    lines = subprocess.run(['ninja', '-t', 'commands', TARGET], cwd=build, check=True,
                           capture_output=True, text=True).stdout.splitlines()
    source = 'network_order_test.cc'
    compiling = next(line for line in lines if f'{source}.o' in line and ' -c ' in line)
    return compiling, lines[-1]


def attempt(bug, folder, build, commands, seed):
    """Build the checker with the bug in it and run it. Returns the verdict and what it said."""
    folder.mkdir()
    (folder / 'network').mkdir()
    text = planted(bug)
    if text is None:
        return 'NOT PLANTED', f'{bug[1]} no longer has that code once'
    # The changed header has to be found first, also by the headers beside it.
    for header in {row[1] for row in BUGS}:
        shutil.copy(HEADERS / header, folder / 'network' / header)
    (folder / 'network' / bug[1]).write_text(text)
    compiling, linking = commands
    program, compiled = folder / 'checker', folder / 'checker.o'
    include = shlex.quote(f'-I{folder}')
    compiling = re.sub(r' -o \S+ -c ', f' {include} -w -o {shlex.quote(str(compiled))} -c ', compiling)
    compiling = re.sub(r' -MF \S+', f' -MF {shlex.quote(str(folder / "checker.d"))}', compiling)
    compiling = compiling.replace(' -I', f' {include} -I', 1)
    linking = re.sub(r'\S*network_order_test\.cc\.o', str(compiled), linking)
    linking = linking.replace(f' -o {TARGET}', f' -o {shlex.quote(str(program))}')
    built = subprocess.run(['bash', '-c', f'{compiling} && {linking}'], cwd=build,
                           capture_output=True, text=True)
    if built.returncode:
        return 'NO BUILD', built.stderr[:400]
    try:
        run = subprocess.run([str(program), 'explore', '--limit', '1500', '--walks', '1500',
                              '--seed', str(seed)], capture_output=True, text=True, timeout=600,
                             env={**os.environ, 'LD_LIBRARY_PATH': str(build)})
    except subprocess.TimeoutExpired:
        return 'TIMEOUT', ''
    finally:
        program.unlink(missing_ok=True)
        compiled.unlink(missing_ok=True)
    broken = re.findall(r'^ +\d+ x (.*)$', run.stdout, re.M)
    if broken:
        return 'noticed', broken[0]
    if 'while it goes' in run.stderr:  # An assertion of the model, which stops the run.
        return 'noticed', 'the page is told something while it goes'
    if run.returncode:
        return 'CRASH', (run.stdout + run.stderr)[-300:]
    return 'MISSED', ''


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--build', type=Path, help='the engine build')
    parser.add_argument('--check', action='store_true', help='only see that every bug can be planted')
    parser.add_argument('--only', default='', help='a regular expression for the bugs to plant')
    # A checker uses every core by itself; more than a few at once only wait for each other.
    parser.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 1) // 4))
    parser.add_argument('--seed', type=int, default=1)
    args = parser.parse_args()
    bugs = [bug for bug in BUGS if re.search(args.only, bug[0])]
    if args.check:
        gone = [bug for bug in bugs if planted(bug) is None]
        for bug in gone:
            print(f'{bug[1]} no longer has the code of "{bug[0]}" exactly once')
        print(f'{len(bugs) - len(gone)} of {len(bugs)} bugs can be planted')
        return 1 if gone else 0
    if not args.build:
        parser.error('--build is needed, or --check')
    build = args.build.resolve()
    commands = build_commands(build)
    noticed = 0
    with tempfile.TemporaryDirectory(prefix='planted-bugs-') as folder, \
            concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        runs = {pool.submit(attempt, bug, Path(folder) / str(index), build, commands, args.seed): bug
                for index, bug in enumerate(bugs)}
        for run in concurrent.futures.as_completed(runs):
            verdict, said = run.result()
            noticed += verdict == 'noticed'
            print(f'{verdict:11} {runs[run][0]:58} {said[:110]}', flush=True)
    print(f'{noticed} of {len(bugs)} noticed')
    return 0 if noticed == len(bugs) else 1


if __name__ == '__main__':
    raise SystemExit(main())
