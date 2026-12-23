# Engineering notes

Design contracts and upstream CEF reports for maintainers. They describe how
engine features are built and checked and are not user documentation; start with
the [documentation index](../README.md). The engine contracts they describe live
in [`native/browser`](../../native/browser/).

| Note                                                                                          |
| --------------------------------------------------------------------------------------------- |
| [Native context route admission (first slice)](native-context-route-contract.md)              |
| [Private context worker owner closure](native-context-worker-ownership.md)                    |
| [Native credential support and backend dependencies](native-credential-backend-boundaries.md) |
| [Native HAR route registration and archive ownership](native-har-route-order-contract.md)     |
| [Native init snapshot transport components](native-init-snapshot-transport.md)                |
| [Native startup cache preparation](native-init-startup-cache.md)                              |
| [Page route callback removal](native-page-route-removal-contract.md)                          |
| [Native worker debugger ownership contract](native-worker-debugger-ownership.md)              |
| [Upstream CEF reports and feature ownership](cef-issues/README.md)                            |

What the engine does with every order of Chromium's reports on iframes and requests
is specified by the checkers that try them, in
[`model-checking/`](../../model-checking/README.md).
