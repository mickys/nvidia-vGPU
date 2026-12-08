# Builder workflow

[Back to the index](../rounds-usage.md)

This is the path from a card to a gated handoff. Commands assume:

```sh
W=/root/.t3/worktrees/vgpu-drivers
R="$W/tmp/tool/current/rounds --root $W --json"
export ROUNDS_ROOT=$W ROUNDS_ROLE=worker ROUNDS_AGENT="<agent>" ROUNDS_CARD=<card> ROUNDS_TOKEN=<token>
```

Keep the JSON output of each step in your run directory (`tmp/runs/<lane>/<run-id>/`).

## 1. Start a work clone

```sh
$R work start 586 > work-start.json
P=$(python3 -I -c 'import json,sys;print(json.load(open(sys.argv[1]))["path"])' work-start.json)
cd "$P"            # e.g. /root/.t3/worktrees/vgpu-drivers/tmp/work/586-4
git checkout -B drv/586-<topic>
```

- The clone starts at current `main`. Keep it based on current `main`. A clone or branch on an old base can
  silently revert fixes that landed since then. Review of `refs/queue/586/2` was returned for exactly that. If
  `main` moves before you submit, start a new clone or rebase onto `main`, then build and gate again.
- To bring in an existing branch from `W/src`: `git fetch $W/src <commit> && git checkout -B <branch> <commit>`.
- Never `git push` from the clone, and never run `git worktree`, `reset`, `clean` or `stash` on shared
  repositories.

## 2. Edit and stage

```sh
git add <paths>
git status --short          # nothing unstaged or untracked may remain
```

The tree that the tool sees is the **index** of the clone.

## 3. Build (registers the tree)

```sh
$R build "$P" --profile default > build.json
```

- Pass the **absolute** clone path. The build writes the index tree to the mirror
  (`refs/wip/<card>-<n>/<tree-id>`) and prints the tree ID. Read it from `build.json`, or with
  `git -C "$P" write-tree`.
- Other profiles: `--profile trace`, `--profile rgba8-4x-off`, … (see
  [Tests and profiles](tests-and-profiles.md#build-profiles)). An unknown profile is refused.
- The signed package lands in `tmp/artifacts/<key>/`. If the key was built before, the result is reused within
  about a second (`artifact.reused = true`).
- `rounds build --compare <base-tree> <tree> [--profile p]` compares two trees' packages.

## 4. Gate

```sh
TREE=<tree id from build.json>
$R gate $TREE --card 586 > gate.json
```

- **`rounds gate .` is refused** in the deployed tool, although AGENTS.md shows it. The gate needs a tree that
  is already in the mirror. Build the absolute clone path first (step 3), then gate the tree ID.
- Add `--base <tree>` when the change-dependent suites must compare against a specific base. `submit` and `merge`
  always pass `--card` and `--base` themselves.
- A pass is cached. The gate re-runs after a tool deploy because the cache key includes the tool ID.
- On failure, read `tmp/runs/<gate-job>/evidence/gate/<suite>/log.txt`.

## 5. Submit

```sh
$R submit --title "UMD/KMD: #586 compiler preload + RGBA8 4x on in default build" --card 586 --path "$P" > submit.json
```

- Use `--path <clone>` unless you run it from inside the clone.
- The title is one line of 1–100 characters and must contain `: `. The text before `: ` becomes the merge commit's
  area.
- Submit refuses unstaged or untracked files and an empty diff (`nothing to submit`).
- It gates the tree against the clone's base and, on a pass, writes `refs/queue/<card>/<n>` in state `gated`.
  The output names `ref`, `commit`, `tree`, `base_commit` and `gate_job`.

## 6. Hand off

Write the handoff note in `tmp/qualification-queue/<card>/` (examples: `586/FIX-4x-default-r2.handoff.md`,
`586/TEST-G02.handoff.md`). Include:

- the queue ref, commit, tree ID and base commit;
- the gate job ID and the suite count (for example `gate-20261208T175833Z-364a13f5`, 12 suites);
- the native job IDs and statuses, if any, and the evidence directory;
- what is not done or not run.

Then attach the gate result (and any native results) to the card for that exact tree.

## 7. Native run (lane holders)

```sh
$R run $TREE --tests d3d11-dcomp-device --slot c02 [--profile trace] [--cold]
```

See [Native runs](native-runs.md). The run needs a current gate pass for the tree. A high-risk tree also needs an
accepted review or an owner override.

## 8. Clean up

```sh
$R work drop "$P"            # refused while the clone holds unsubmitted changes; --discard to force
```

Remove your private run directory after you have kept the evidence you need.
