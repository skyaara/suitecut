// SPDX-License-Identifier: MIT
// Shared by every task page: who is running it, and how a page reports what was done.
// A page never grades itself. It posts what happened; the harness compares it with the task.
;(() => {
  const query = new URLSearchParams(location.search)
  const run = query.get('run') || 'manual'
  const task =
    query.get('task') || document.documentElement.dataset.task || location.pathname.split('/').pop()
  const otherHost = location.hostname === 'localhost' ? '127.0.0.1' : 'localhost'
  window.eba = {
    run,
    task,
    /** Posts the outcome to the test server and shows that it was recorded. */
    async report(value) {
      const reply = await fetch('/__report', {
        method: 'POST',
        headers: { 'content-type': 'application/json' },
        body: JSON.stringify({ run, task, value }),
      })
      // Read to the end, so a tool that waits for the page's requests sees this one finish.
      await reply.text()
      let note = document.getElementById('eba-recorded')
      if (!note) {
        note = document.createElement('p')
        note.id = 'eba-recorded'
        note.setAttribute('role', 'status')
        document.body.append(note)
      }
      note.textContent = 'Recorded.'
    },
    /** A path with this run and task carried along, for frames, popups and next pages. */
    link(path) {
      const join = path.includes('?') ? '&' : '?'
      return `${path}${join}run=${encodeURIComponent(run)}&task=${encodeURIComponent(task)}`
    },
    /** The same path on the other site (localhost and 127.0.0.1 are different sites). */
    other(path) {
      return `${location.protocol}//${otherHost}:${location.port}${this.link(path)}`
    },
  }
})()
