# Troubleshooting

[Back to the index](../rounds-usage.md)

| Message | Cause | Fix |
|---|---|---|
| `refused: invalid or missing role token` | `ROUNDS_TOKEN` is unset, expired, or not known to `serve` (a submit by the #586 builder hit this) | Ask the coordinator for a token of the right role, or let the coordinator run the step |
| `refused: role <r> may not call <command>` | The token's role lacks the right (for example a worker calling `review` or `merge`) | Use the right role. See [Concepts](concepts.md#roles-and-tokens) |
| `gate .` refused / `unknown tree <x>` | The tree is not in the mirror. `gate` does not resolve a relative clone path | `rounds build <absolute clone path> --profile default` first, then `rounds gate <tree-id> --card N` |
| `refused: tree has no current gate pass` (from `run`) | No gate pass under the **current** tool. Every deploy makes old passes stale | `rounds gate <tree> --card N`, then rerun |
| High-risk run refused | The tree's risk class is high and it has no accepted review and no owner override | Get a review accepted, or ask the coordinator for an override of that exact tree |
| `<ref> requires gated state and an accepted review` (from `merge`) | The ref is not `gated`, or the latest review of its exact tree is not `accepted` | Check `rounds queue refs --card N` and `rounds review show <ref>`. Resubmit or review again |
| `missing or invalid attribution for <agent>` (from `merge`) | The installed `config/rounds.toml` has no `[attribution]` table | Merge with Git plus the recorded review (see [Coordinator](coordinator.md#today-git-with-the-recorded-review)), or add the table under `tools/` and deploy |
| `insufficient disk budget for support build` (base build) | Edi bases and slot files would exceed `budget_gib` in `/mnt/vgpu/config.json` | Edi host gc `--apply`. If that is not enough, the owner raises `budget_gib` or approves removing a base |
| `build/<id> still owns builder files; run gc --apply` | A failed base build left builder files on Edi | Edi host gc `--apply`, then rebuild |
| `refused: nothing to submit (the index tree equals the base tree)` | Nothing is staged, or the change is already on `main` | `git add` the change |
| Submit lists unstaged or untracked files | The submission is exactly the index | Stage or delete them |
| Submit title refused | The title has no `: ` or is over 100 characters | `"Area: what changed"` |
| `submit must run in a work clone or name one with --path` | Called outside a clone | Add `--path <abs clone path>` |
| `refused: no scheduler (rounds serve is not running)` | `--no-wait`, or `mcp`, without `serve` | The coordinator restarts `serve` |
| `refused: custody not taken (10.2)` | Guest or base command before `rounds custody take` | Coordinator: `rounds custody take --reason …` |
| `base build` refused `slot <slot> is <state>` | Not all four slots are idle and shut off | Wait for runs to finish, or queue with `--no-wait` |
| `refused: host requires the Edi forced command` | `rounds host …` was run on aiswarm | Run it on Edi through `ssh edi …/rounds host --json --stdin-argv` |
| `work drop` exits 6 | The clone has changes that no queue ref holds | Submit them, or `work drop <path> --discard` |
| `merge` exits 6 (`changed diff` or conflict) | The rebase onto `main` conflicted or changed the reviewed diff | The ref is `returned`. Rebase, resubmit, review again |
| Gate `infra` with `toolchain-unverified` | The driver or Rust toolchain failed verification | Coordinator: check `evidence/gate/toolchain-verify.json` |
| Run `invalid` | Binding mismatch: the driver files or package in the guest are not the ones built | Look at `binding` in `result.json`. Do not count the run |
| Run `infra`, both browsers at once | Two browser qualification runs in parallel | Run them one at a time |
| Run `quarantined` | Xid, foreign change or uncertain guest | Stop work on that slot and tell the coordinator. Only `slot quarantine-release` reopens it |
| A reviewer finds the change reverts recent fixes | The work clone or branch is based on an old `main` | Start a new clone from current `main` or rebase, then build, gate and submit again |

## Where to look

- Job output: `tmp/runs/<job-id>/result.json`, `logs/tool.log`, `logs/steps.jsonl`.
- Gate suites: `tmp/runs/gate-…/evidence/gate/<suite>/log.txt`.
- Queue and slots: `rounds status`, `rounds queue list`, `rounds slot status`.
- Audit trail: `tmp/state/audit.jsonl`.
- Coordinator log: `tmp/runs/COORD-PT/LOG.md`.
