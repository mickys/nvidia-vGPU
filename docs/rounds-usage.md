# `rounds` usage guide

`rounds` is the project's process tool. It builds driver packages, runs the offline gate, records handoffs and
reviews, merges, and schedules native test runs on the Edi guests. This guide covers how to use it. The full
contract is [`tools/rounds/DESIGN.md`](../tools/rounds/DESIGN.md), and the workspace rules are in
[`AGENTS.md`](../AGENTS.md).

Where this guide and DESIGN disagree, the guide follows the live CLI
(`/root/.t3/worktrees/vgpu-drivers/tmp/tool/current/rounds --help`) and notes the difference.

## Pages

| Page | Covers |
|---|---|
| [Concepts](rounds/concepts.md) | Roles and tokens, cards, work clones, trees, queue refs, gates, reviews, overrides, slots, bases and recipes |
| [Builder workflow](rounds/builder.md) | `work start`, build, gate, submit, handoff |
| [Reviewer](rounds/reviewer.md) | `review`, `review show`, `review override` |
| [Coordinator](rounds/coordinator.md) | Merge, push, deploy, `serve`, runner re-pin, base build, `gate main`, gc |
| [Native runs](rounds/native-runs.md) | `rounds run`, result statuses, evidence, `qualification.json` |
| [Tests and profiles](rounds/tests-and-profiles.md) | Test manifests, Makefile registration, build profiles |
| [Troubleshooting](rounds/troubleshooting.md) | Common refusals with their cause and fix |

## Quick reference

```sh
W=/root/.t3/worktrees/vgpu-drivers
R="$W/tmp/tool/current/rounds --root $W --json"
export ROUNDS_ROOT=$W ROUNDS_ROLE=worker ROUNDS_AGENT="<agent name>" ROUNDS_CARD=<card> ROUNDS_TOKEN=<token>

$R work start <card>                                   # -> tmp/work/<card>-<n>/
$R build /abs/path/to/tmp/work/<card>-<n> --profile default
$R gate <tree-id> --card <card>
$R submit --title "Area: what changed" --card <card> --path /abs/path/to/tmp/work/<card>-<n>
$R queue refs --card <card>
$R review <queue-ref> --verdict accepted --findings review.md   # reviewer
$R run <tree> --tests <name>[,<name>] --slot c0N [--cold]        # native lane
$R result show <job-id>
```

## Exit codes

| Code | Name | Meaning |
|---:|---|---|
| 0 | `pass` | Done, or the job passed |
| 1 | `fail` | The job ran and its verdict is fail |
| 2 | `refused` | A rule, role, precondition or limit blocked it. Nothing changed |
| 3 | `invalid` | The job ran, but its result cannot be trusted (binding mismatch, stale tree) |
| 4 | `infra` | Infrastructure failure: timeout, boot failure after retries, disk limit, push failure |
| 5 | `quarantined` | The slot was quarantined during the job (Xid, foreign change, uncertain guest) |
| 6 | `conflict` | `merge` rebase conflict or changed diff, or `work drop` with unsubmitted work |
| 7 | `pending` | Queued with `--no-wait`, or the job is still running |
| 64 | `usage` | Bad arguments |
| 70 | `internal` | Tool bug |

With `--json`, stdout is one JSON document and its `exit_code` equals the process exit code. Without it, stderr
ends with a `refused: …`, `usage: …`, `internal: …` or `error: …` line on failure.
