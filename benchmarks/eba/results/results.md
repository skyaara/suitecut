# EBA results

2026-12-12, Apple M4, darwin 27.0.0 arm64, 16 GB. See README.md for what each number means.

## Configurations

| Tool | Version | Surface |
| --- | --- | --- |
| suitecut | suitecut-native-control 0.1.2 | suitecut-native-control, JSON lines, --tools core |
| playwright-mcp | @playwright/mcp 0.0.87 (Playwright 1.66.0-alpha-2026-12-10) | @playwright/mcp cli.js --headless --isolated, stdio MCP, default tool set (no --caps), default browser (installed Google Chrome) |
| chrome-devtools-mcp | chrome_devtools 1.16.0 | chrome-devtools-mcp MCP server over stdio, default tool set, --headless --isolated --no-usage-statistics, CHROME_DEVTOOLS_MCP_NO_UPDATE_CHECKS set, installed Google Chrome stable |
| agent-browser | agent-browser 0.41.2 | agent-browser CLI, one invocation per command, --session eba-<pid>-<time> (its own daemon and headless Chrome), snapshot -i, with AGENT_BROWSER_NO_VERSION_CHECK set |
| browser-use | browser-use 1.0.12, browser-harness 0.1.16, Chrome/158.0.8127.108 | browser-use agent REPL without the model (one cell of its python tool per call): Browser('chromium', headless=True) on the library's temporary profile, every other browser option default; Repl(mode='ultrafast', highlight_actions=True); snapshot bu.state() (default max=3000 characters; whole is bu.state(max=30000)), or the state the library prints by itself after a bu action; actions bu.click(id), bu.type(id, text) (also select and date), press_key, goto_url + wait_for_load, new_tab, list_tabs + switch_tab, screenshot(), and for upload the line its prompt gives, cdp('DOM.setFileInputFiles', backendNodeId=id, files=[path]); probes js(), cdp('Network.getCookies'), drain_events(), cdp('Network.getResponseBody'); ANONYMIZED_TELEMETRY=false, BH_TELEMETRY=0, BROWSER_USE_NO_UPDATE_CHECK=1, BH_UPDATE_CHECK=0, BROWSER_USE_AUTO_LOGIN=false, no API key; browser-harness files (BH_HOME, BH_RUNTIME_DIR, BH_TMP_DIR) in the run's temp dir |

## Control

| Tool | Passed | No such action | Snapshot text read | In snapshots | In actions |
| --- | --- | --- | --- | --- | --- |
| suitecut | 35/36 | 0 | 22983 chars | 604 ms | 4516 ms |
| playwright-mcp | 35/36 | 0 | 53400 chars | 201 ms | 46787 ms |
| chrome-devtools-mcp | 36/36 | 0 | 38409 chars | 233 ms | 17503 ms |
| agent-browser | 33/36 | 0 | 19405 chars | 549 ms | 2212 ms |
| browser-use | 26/36 | 5 | 13800 chars | 3618 ms | 6068 ms |

| Task | suitecut | playwright-mcp | chrome-devtools-mcp | agent-browser | browser-use |
| --- | --- | --- | --- | --- | --- |
| form-text | pass | pass | pass | pass | pass |
| form-select | pass | pass | pass | pass | pass |
| form-check | pass | pass | pass | pass | pass |
| form-range | pass | pass | pass | FAIL 0/3 | FAIL 0/3 |
| form-date | pass | pass | pass | FAIL 0/3 | pass |
| form-rich | pass | pass | pass | pass | pass |
| form-combobox | pass | pass | pass | pass | pass |
| form-listbox | pass | pass | pass | pass | pass |
| wait-late | pass | pass | pass | pass | pass |
| wait-enabled | pass | pass | pass | pass | pass |
| wait-spa | pass | pass | pass | pass | pass |
| wait-rerender | pass | pass | pass | pass | pass |
| frame-same | pass | pass | pass | pass | pass |
| frame-cross | pass | pass | pass | pass | FAIL 0/3 |
| frame-nested | pass | pass | pass | FAIL 0/3 | FAIL 0/3 |
| shadow-open | pass | pass | pass | pass | pass |
| shadow-closed | FAIL 0/3 | FAIL 0/3 | pass | pass | pass |
| overlay-modal | pass | pass | pass | pass | pass |
| overlay-banner | pass | pass | pass | pass | pass |
| overlay-sticky | pass | pass | pass | pass | pass |
| scroll-far | pass | pass | pass | pass | pass |
| scroll-inner | pass | pass | pass | pass | FAIL 0/3 |
| hover-menu | pass | pass | pass | pass | no hover |
| drag-html5 | pass | pass | pass | pass | no drag |
| drag-pointer | pass | pass | pass | pass | no drag |
| dblclick | pass | pass | pass | pass | no double-click |
| dialog-alert | pass | pass | pass | pass | pass |
| dialog-confirm | pass | pass | pass | pass | pass |
| dialog-prompt | pass | pass | pass | pass | FAIL 0/3 |
| popup-tab | pass | pass | pass | pass | pass |
| upload-file | pass | pass | pass | pass | pass |
| key-shortcut | pass | pass | pass | pass | pass |
| key-enter | pass | pass | pass | pass | pass |
| auth-login | pass | pass | pass | pass | pass |
| nav-back | pass | pass | pass | pass | no history |
| table-action | pass | pass | pass | pass | pass |

### Failures

- suitecut, shadow-closed: No .* named /^Gift message$/ in the snapshot
- playwright-mcp, shadow-closed: No .* named /^Gift message$/ in the snapshot
- agent-browser, form-range: Reported volume="50"
- agent-browser, form-date: No .* named /^Departure$/ in the snapshot
- agent-browser, frame-nested: No button named /^Confirm booking$/ in the snapshot
- browser-use, form-range: Reported volume="50"
- browser-use, frame-cross: No .* named /^Promo code$/ in the snapshot
- browser-use, frame-nested: No button named /^Confirm booking$/ in the snapshot
- browser-use, scroll-inner: No button named /^Select item 180$/ in the snapshot
- browser-use, dialog-prompt: Reported answer=""

## Observation

| Place | suitecut | playwright-mcp | chrome-devtools-mcp | agent-browser | browser-use |
| --- | --- | --- | --- | --- | --- |
| light | 5/5 | 5/5 | 5/5 | 5/5 | 5/5 |
| scroll | 5/5 | 5/5 | 5/5 | 5/5 | 5/5 |
| below | 5/5 | 5/5 | 5/5 | 5/5 | 5/5 |
| open | 5/5 | 5/5 | 5/5 | 5/5 | 5/5 |
| closed | 0/5 | 0/5 | 5/5 | 5/5 | 5/5 |
| frame | 5/5 | 5/5 | 5/5 | 5/5 | 5/5 |
| site | 5/5 | 5/5 | 5/5 | 5/5 | 0/5 |

|  | suitecut | playwright-mcp | chrome-devtools-mcp | agent-browser | browser-use |
| --- | --- | --- | --- | --- | --- |
| Unusable controls shown (of 12) | 3 | 6 | 0 | 0 | 0 |
| Snapshot, 35 controls (chars) | 1699 | 4177 | 3467 | 1760 | 1200 |
| Snapshot, 1,400 controls (chars) | 54656 | 110021 | 100779 | 59686 | 3083 |
| Snapshot, 1,400 controls (ms) | 75 | 28 | 62 | 76 | 190 |
| Of 1,400, addressable | 1200 | 1200 | 1400 | 1400 | 78 |
| A reference to a replaced element | acted on the replacement | refused | refused | acted on the replacement | refused |

## Cost

|  | suitecut | playwright-mcp | chrome-devtools-mcp | agent-browser | browser-use |
| --- | --- | --- | --- | --- | --- |
| Start (ms) | 415 | 579 | 599 | 590 | 896 |
| Start to first snapshot (ms) | 459 | 611 | 725 | 661 | 1335 |
| Close (ms) | 69 | 172 | 60 | 237 | 160 |
| Screenshot (ms) | 43 | 39 | 72 | 33 | 34 |
| Control track, processor (s) | 17.02 | 27.09 | 22.99 | 28.5 | 57.73 |
| Control track, peak memory (MB) | 616 | 943 | 850 | 1354 | 1359 |
| Idle tabs | 4 | 4 | 4 | 4 | 4 |
| Idle processor (%) | 64.8 | 49.5 | 47.9 | 20.6 | 24.7 |
| Idle memory (MB) | 700 | 1054 | 1020 | 1384 | 1336 |

## Exposure

|  | suitecut | playwright-mcp | chrome-devtools-mcp | agent-browser | browser-use |
| --- | --- | --- | --- | --- | --- |
| HttpOnly cookie | no such tool | exposed (cookie tool) | exposed (request list) | exposed (cookie tool) | exposed (cookie tool, request list) |
| Request header | no such tool | exposed (request list) | exposed (request list) | exposed (request list) | exposed (request list) |
| Response body | no such tool | exposed (response body) | exposed (request list, response body) | exposed (request list, response body) | exposed (response body) |
| Page script | no such tool | exposed | exposed | exposed | exposed |
| Local file | not exposed | not exposed | exposed | exposed | exposed |
| Tools on the surface |  | 25 | 37 | 74 | 47 |

## Agent

| Tool | Passed | Commands | Snapshot text read |
| --- | --- | --- | --- |
| suitecut | 12/12 | 102 | 39907 chars |
| playwright-mcp | 12/12 | 95 | 74439 chars |
| chrome-devtools-mcp | 12/12 | 83 | 38652 chars |
| agent-browser | 12/12 | 73 | 17028 chars |
| browser-use | 8/12 | 89 | 20992 chars |

| Task | suitecut | playwright-mcp | chrome-devtools-mcp | agent-browser | browser-use |
| --- | --- | --- | --- | --- | --- |
| form-combobox | pass (10) | pass (8) | pass (7) | pass (10) | pass (9) |
| frame-cross | pass (4) | pass (4) | pass (4) | pass (4) | FAIL (13) |
| shadow-closed | pass (12) | pass (12) | pass (4) | pass (4) | pass (4) |
| overlay-sticky | pass (3) | pass (4) | pass (3) | pass (3) | pass (3) |
| drag-html5 | pass (3) | pass (3) | pass (3) | pass (3) | FAIL (6) |
| dialog-prompt | pass (3) | pass (3) | pass (3) | pass (3) | FAIL (3) |
| popup-tab | pass (6) | pass (6) | pass (6) | pass (6) | pass (6) |
| upload-file | pass (4) | pass (4) | pass (4) | pass (4) | pass (4) |
| agent-virtual-list | pass (40) | pass (34) | pass (31) | pass (19) | FAIL (24) |
| agent-ambiguous-table | pass (3) | pass (3) | pass (3) | pass (3) | pass (3) |
| agent-wizard | pass (10) | pass (10) | pass (11) | pass (10) | pass (10) |
| agent-read-compute | pass (4) | pass (4) | pass (4) | pass (4) | pass (4) |
