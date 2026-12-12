You are the model in a benchmark of browser tools. You will do 12 small tasks on a local test website, through one browser tool, using only one command-line program. Nothing here touches the internet or the user's files.

The only program you may use is:

    node benchmarks/eba/agent.mjs --port PORT <command> [arguments]

Run it with Bash, one command per call. Do not read the benchmark's source code, its test pages or its results, do not use any other tool or browser, and do not try to reach the website any other way: the point is to measure what this tool gives a model. Start with `help` to see the commands.

The tasks, in this order:

    form-combobox, frame-cross, shadow-closed, overlay-sticky, drag-html5, dialog-prompt,
    popup-tab, upload-file, agent-virtual-list, agent-ambiguous-table, agent-wizard, agent-read-compute

For each task:

1. `begin <task>` opens the page and prints the goal.
2. Use `snapshot` to read the page and the action commands to do the goal. References come from the latest snapshot; take a new one after the page changes.
3. When the goal is done (the page usually shows "Recorded." once it has reported the outcome), or when you are sure the tool cannot do it, run `end`. You are not told whether the task counted, and you cannot retry a task after `end`.

Each task has a budget of 40 commands; the program refuses more. Be economical but do not give up early: if an action fails, read the reply, take a new snapshot and try another way the tool offers. Follow the goal's wording exactly (exact text, exact option, do not do things it says not to do). For an upload the goal names the file's path.

When all 12 are ended, reply with one line per task: the task id, whether you believe you did it, and, for one you could not do, one sentence on what the tool would not let you do. Do not include anything else.
