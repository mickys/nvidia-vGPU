# Concepts

[Back to the index](../rounds-usage.md)

## Workspace

- `W=/root/.t3/worktrees/vgpu-drivers`. `W/src` is the Git checkout. `W/tmp` holds everything generated.
- The installed tool is `W/tmp/tool/<tool-id>/rounds`. `W/tmp/tool/current` points to the active one.
- The tool reads its configuration only from its install directory, `tmp/tool/<tool-id>/config/`
  (`rounds.toml`, `gate.toml`, `risk.toml`, `bases/<name>.toml`). It copies those files from
  `tools/rounds/` at install time. A change to these files takes effect after merge and `self install`.
- **Tool ID.** The Git tree ID of the `tools/` directory at the installed commit (`git rev-parse <commit>:tools`).
  Any change under `tools/` gives a new tool ID. A new tool ID invalidates every cached gate pass.
- `rounds serve` is the scheduler daemon. It listens on `tmp/state/rounds.sock`. Commands that need a token, as
  well as `--no-wait` jobs, go through it.

## Roles and tokens

| Role | Who | Main commands |
|---|---|---|
| `worker` / `fixer` | Builders. A fixer has the same rights; the separate role counts attempts on the card | `work`, `build`, `gate`, `submit`, `run` (no `--slot`, no `--no-post`) |
| lane | A worker holding a lane token for one slot (AGENTS.md) | `run … --slot c0N` and `child …` on that slot only |
| `reviewer` | Reviews a queue ref. Must not be its submitter | `review <ref> --verdict …`, `work start --ref`, `build`, `gate`, `run` (rerun) |
| `coordinator` | X01. Review routing, merge, push, deploy, slots and bases | `merge`, `self *`, `base *`, `child *`, `custody take`, `gc --apply`, `run --slot/--no-post`, `result post`, `queue priority/cancel` |
| `owner` | The project owner | Everything, including `review override` |
| `publisher` | NVOS release publishing | `nvos release …`, read-only commands |

Every role may call the read-only commands: `queue list`, `queue refs`, `result show/diff/verify`, `status`,
`slot status`, `custody show`, `base list`, `review show`, `gc` (dry run).

**Caller identity.** Set these variables for each call:

```sh
export ROUNDS_ROOT=/root/.t3/worktrees/vgpu-drivers
export ROUNDS_ROLE=worker            # informational; the token decides the role
export ROUNDS_AGENT="claude opus 5.5 G02"
export ROUNDS_CARD=586               # optional
export ROUNDS_TOKEN=<64 hex chars>   # minted by the coordinator
```

- The coordinator mints the tokens. Each token is valid for one role, one subject and a limited time.
  `serve` stores it as `tmp/state/tokens/<sha256 of token>.json` (`{role, subject, issued_utc, expires_utc}`,
  mode 0600). Lane tokens are handed out per guest in files like
  `tmp/runs/COORD-PT/lane-tokens-<round>.txt` (`G01 <token> issued … expires … #586`).
- A missing, expired or unknown token gives `refused: invalid or missing role token`.
- DESIGN 4.0 describes `ROUNDS_ROLE` and `ROUNDS_AGENT` as the identity before PT-32. In the deployed tool the
  token sets the role and subject. Keep `ROUNDS_AGENT` set anyway, because scripts and audit lines use it.
- Agents should use the MCP server (`rounds mcp`, tools named `work_start`, `build`, `result_show`, …) when they
  have one. The CLI is for the coordinator, scripts and agents without MCP.

## Cards

Every piece of work has a board card (`#586`). The card number appears in work clone names, queue refs, commit
trailers (`Rounds-Card:`), test manifests (`cards = [...]`), and `run --card`. `rounds result post` writes
generated result comments to the card. Agents never post result comments by hand.

## Work clones

`rounds work start <card>` refreshes the mirror from `W/src` `main` and clones it into
`tmp/work/<card>-<n>/`, detached at `main` (or at a queue ref with `--ref`, for reviewers).

- `n` counts up per card.
- The clone's only remote is the mirror, and pushing is disabled (`rounds-no-push://`). Only `submit` writes
  queue refs.
- Edit, then `git add`. A tree is always the **index** of the clone. Unstaged or untracked files are refused.
- `rounds work status [<path>]`, `rounds work list`, `rounds work drop <path> [--discard]`.

## Trees

Builds, gates, reviews and runs all bind to a 40-hex **Git tree ID**, not a commit. A `<tree>` argument may be:

- a tree ID or commit ID, or `main`, resolved in the mirror;
- a queue ref, `refs/queue/<card>/<n>`;
- an **absolute** work-clone path. The tool writes the index tree, wraps it in a commit on the clone's base, and
  pushes it to `refs/wip/<card>-<n>/<tree-id>` in the mirror so that later jobs can find it.

The tool prints both the argument and the resolved tree ID.

## Queue refs and handoffs

`rounds submit` turns a staged clone into one commit on its base and pushes it to `refs/queue/<card>/<n>`.
That commit is the handoff. List handoffs with:

```sh
$R queue refs [--card <card>] [--all]
# text form: <ref> <state> gate <gate_job> review <verdict|-> native <status,...|-> merge <status|->
```

States: `submitting` → `gated` → `merging` → `merged`. A reviewer verdict of `changes` sets `returned`. A new
submit makes the old ref `withdrawn`.

Note: `rounds queue` and `queue list` show the scheduler's job queue. Only `queue refs` lists handoffs.

## Gates

`rounds gate <tree>` runs every suite in `gate.toml` (currently 12) offline on aiswarm. Change-dependent suites
(`fails-on-base`, `mutants`, `default-unchanged`) run when `--card` is given and `changes/<card>/change.toml`
exists.

- A pass is cached by tree, tool ID, toolchains, base and card. Installing a new tool invalidates the cache, so
  re-gate after every deploy before a native run.
- `--suite` runs only some suites. Such a run is never cached and does not count for `submit`, `merge` or `run`.
- Evidence: `tmp/runs/gate-…/evidence/gate/<suite>/log.txt`.

## Reviews and overrides

- A review binds to one tree. A new tree needs a new review. Record: `state/reviews/<tree>/<n>.json`, review ID
  `<tree>/<n>`.
- Merge needs the ref in state `gated` and an `accepted` review for its exact tree.
- A **high-risk** tree (by `tools/rounds/risk.toml` and its profile's risk class) also needs an accepted review
  before a native run, or an **owner override** for that exact tree. An override permits guest runs only. It
  never replaces a merge review.

## Native slots on Edi

- Edi runs four guests: slots `c01`–`c04` (domain `vgpu-round-<slot>`), each with one vGPU, 8 GB RAM and 2 vCPUs.
  G01–G04 own `c01`–`c04`.
- Workers reach guests only through `rounds run`. The scheduler admits the job, leases the slot, resets the child,
  installs the package, cold-boots, runs the tests and collects evidence.
- `rounds slot status [<slot>]` and `rounds custody show` are read-only.
- Slot states include `free`, `needs-reset`, `leased` and `quarantined`. A quarantined slot refuses leases until
  the coordinator runs `rounds slot quarantine-release <slot> --reason …`.

## Bases and recipes

- A **base** (`b0027`, …) is a prepared Windows disk on Edi: Windows build, update settings, virtio balloon
  driver, test signing, autologon, Fast Startup off, browser pins and the guest runner service `RoundsRunner`. A
  base carries no driver package.
- A **recipe** pins all of this. The live recipe is `tools/rounds/bases/b0020-runner.toml`
  (`parent = "b0023"`, `[runner] tool_id = "<40 hex>"`).
- `rounds base list` shows the bases. Only the coordinator builds and publishes them (see
  [Coordinator](coordinator.md#build-and-publish-a-base)).
