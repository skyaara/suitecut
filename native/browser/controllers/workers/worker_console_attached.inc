// SPDX-License-Identifier: MIT
// Included inside the context workers' Client beside worker_console.inc. A
// context's worker takes console commands as soon as it is attached.
bool WorkerConsoleTargetHeld(const WorkerTarget&, int, std::uint64_t, Dict) { return false; }
