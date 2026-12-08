# Coordinator

[Back to the index](../rounds-usage.md)

The coordinator (X01) runs with the coordinator token:

```sh
W=/root/.t3/worktrees/vgpu-drivers
R="$W/tmp/tool/current/rounds --root $W --json"
export ROUNDS_ROOT=$W ROUNDS_ROLE=coordinator ROUNDS_AGENT=X01 ROUNDS_CARD=<card> \
       ROUNDS_TOKEN=$(cat $W/tmp/runs/COORD-PT/serve/x01.token)
```

The reference scripts are in `tmp/runs/COORD-PT/`: `deploy-591f/run.sh` (full deploy),
`submit-586-4x/run-r2.sh` (submit for a builder), `land-586/run.sh` (gate main and native runs) and
`override-main.sh`.

## Merge

### With `rounds merge`

```sh
$R merge refs/queue/586/3 [refs/queue/…]     # several refs form one train, merged in order
$R merge --push                               # retry only the push of the current main
```

- Precondition for each ref: state `gated`, plus an `accepted` review for its exact tree. An override does not
  count.
- Steps: the tool rebases onto mirror `main` and compares patch IDs (a changed diff or conflict exits 6 and the
  ref becomes `returned`). It gates the merged tree, commits with `Queue:`/`Review:`/`Gate:`/`Native:` lines and a
  `Co-Authored-By` line, fast-forwards the mirror and `W/src`, and pushes `origin main`, never forced.
- **Needs an `[attribution]` table** in the installed `config/rounds.toml` (model name → `Co-Authored-By` line).
  The checked-in `tools/rounds/config/rounds.toml` has none today, so `rounds merge` refuses with
  `missing or invalid attribution for <agent>`. Adding the table is a change under `tools/`, which gives a new
  tool ID and needs a deploy.

### Today: Git with the recorded review

Until `[attribution]` exists, merge in `W/src` with Git, after checking the same preconditions yourself:

```sh
$R queue refs --card 586                  # state gated, review accepted for this tree
$R review show refs/queue/586/3
git -C $W/src merge --no-ff <queue commit> -m "Merge #586 (<short commit>, tree <short tree> = refs/queue/586/3, review accepted <review-id>): <title> (#586)

Co-Authored-By: <model> <noreply@anthropic.com>"
git -C $W/src push origin main
```

Example: `1e5fcbb92` merged `c4b22119e` (tree `92860302`, review `92860302/1`). Then gate `main` and deploy if
`tools/` changed.

## Deploy the tool

Deploy when `tools/` changed on `main`. Wait until `tmp/jobs/` is empty (no running jobs), then:

```sh
$R work start <card>                              # refreshes the mirror from W/src main
$R self install <commit>                          # builds both targets, installs tmp/tool/<tool-id>/, switches current
$R self deploy-host                               # copies the Linux binary to Edi /usr/local/libexec/rounds/<tool-id>/, switches Edi current
```

Restart `serve` so that it runs the new binary:

```sh
S=$W/tmp/runs/COORD-PT/serve
pkill -TERM -f "rounds --root $W serve$"          # or: rounds serve stop (drains first)
nohup unshare -m sh $S/serve-ns.sh > $S/serve.stdout 2> $S/serve.stderr < /dev/null &
pgrep -f "rounds --root $W serve$" > $S/serve.pid
```

`serve-ns.sh` mounts a private tmpfs on `/run/user` (Wine 11 needs it, #549) and then execs
`tmp/tool/current/rounds --root $W serve`. SIGTERM ends running jobs as `infra` (`tool-recovered`) at the next
start. Use `rounds serve stop` when you want to drain first.

After a deploy, every cached gate is stale. Re-gate `main` and any tree that you are about to run.

## Re-pin the runner when `tools/` changes the runner

The base recipe pins the guest runner by tool ID. When a merged change touches the runner:

1. Find the tool ID of the merged commit: `git -C $W/src rev-parse <T1>:tools`.
2. Set it in both places, in one commit on `main`:
   - `tools/rounds/bases/b0020-runner.toml` → `[runner] tool_id = "<T1 tool id>"`
   - `tools/rounds/crates/rounds-core/src/base/recipe.rs` → the expected ID in the test
     `production_recipe_requires_installed_runner_tool_id`.
   Example: `5ad110ce0 Base recipe: pin runner 8406223d`. Gate before pushing. An ungated recipe commit
   once broke that test.
3. The pin commit changes `tools/` again (T2). Install T1 first so that its runner exists, then install T2:

```sh
$R self install <T1 commit>
$R self install <T2 = main>
$R self deploy-host
```

## Build and publish a base

```sh
bash $W/tmp/runs/COORD-PT/override-main.sh "<card> main <commit>: <reason>"   # main tree may run on guests
$R base build --recipe b0020-runner --publish     # add --no-wait to queue it behind running jobs
```

- Needs custody (`rounds custody take --reason …`, once) and **all four slots c01–c04 idle** with their domains shut
  off. Without `--no-wait` it is refused at once (`slot <slot> is <state>`). With `--no-wait` it waits in the queue
  and slots drain to it.
- Builds on the builder domain `c00`, which borrows c01's vGPU, in about 10 minutes.
- Edi disk: the base and slot files must fit `budget_gib` in `/mnt/vgpu/config.json` (now 400). Otherwise the
  build fails with `insufficient disk budget for support build`. Free space with Edi host gc (below), or ask the
  owner to raise `budget_gib`.
- Retention keeps the bases listed in `pinned_bases` in `/mnt/vgpu/config.json`. Before publishing, pin the
  deployed recipe's `parent` there (today `"pinned_bases": ["b0023"]`). Back up the file before editing it
  (`config.json.bak-<date>-<reason>`).
- `rounds base list` shows the result. `rounds base publish <base-id>` publishes an already built base.

## Gate main

```sh
$R gate main --card <card>
```

Run it after every merge and every deploy. Native runs of the `main` tree need it.

## Garbage collection

```sh
$R gc                 # dry run: lists removals and reasons (any role)
$R gc --report
$R gc --apply         # coordinator; also scheduled daily at 04:00 UTC by serve
```

`gc` keeps everything that a card not yet Done, a queued job, a gate pointer or a recorded base still refers to.

On Edi, host gc runs through the forced command. `rounds host` refuses to run on aiswarm:

```sh
( echo '["gc","--apply"]'; sleep 5 ) | timeout 900 \
  ssh edi /usr/local/libexec/rounds/current/rounds host --json --stdin-argv > host-gc.json
```

It removes builder files of failed base builds, unreferenced snapshots and retired runner inputs.

## Other coordinator commands

| Command | Use |
|---|---|
| `rounds status` | Slots, queue, admission numbers, disk, `attention` items |
| `rounds queue priority <job> <0-9>` / `queue cancel <job>` | Reorder or cancel jobs (9 runs first) |
| `rounds child reset\|start\|stop\|status <slot>` | Manual guest control (drills, recovery) |
| `rounds child runner-check <slot>` | Live runner check |
| `rounds slot quarantine-release <slot> --reason …` | Reopen a quarantined slot |
| `rounds host-admission resume --reason …` | Reopen admission after a host-wide stop (Xid) |
| `rounds result post <job> [--card N]` | Post the generated result comment |
| `rounds recover --retry <job>` | Release a job kept after a failed Wine stop |
