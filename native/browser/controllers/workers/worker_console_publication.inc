// SPDX-License-Identifier: MIT
// Included inside Source beside worker_console.inc. A page's worker takes a
// console command only once it is published; until then the command waits.
bool WorkerConsoleTargetHeld(const WorkerTarget& target, int owner, std::uint64_t generation,
                             Dict message) {
  if (target.bootstrap_failed) {
    Complete(owner, false,
             "Native worker bootstrap failed; actual session remains until physical closure");
    return true;
  }
  if (target.published) return false;
  CefPostDelayedTask(TID_UI, new Task([self = CefRefPtr<Source>(this), owner, generation, message] {
                       if (self->operations_.IsCurrent(owner, generation))
                         self->WorkerDispatch(owner, message);
                     }),
                     10);
  return true;
}
