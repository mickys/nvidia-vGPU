# Reviewer

[Back to the index](../rounds-usage.md)

Recording a verdict requires the `reviewer` or `owner` role token. The reviewer must not be the submitter. The
tool compares the token subject (or `ROUNDS_AGENT`).

## Find what to review

```sh
$R queue refs --card 586
# refs/queue/586/3 gated gate gate-20261208T…-… review - native - merge -
```

## Check out the exact tree

```sh
$R work start 586 --ref refs/queue/586/3 > ws.json     # clone detached at the queue commit
```

From there you may `build`, `gate` and rerun native tests (`run` without `--slot`). Check that the tree you read
equals the ref's `tree`.

## Record the verdict

```sh
$R review refs/queue/586/3 --verdict accepted --findings review.md
$R review refs/queue/586/2 --verdict changes  --findings review.md
```

- `--findings` is a UTF-8 Markdown file of at most 64 KiB. The tool copies it into the record, so you may delete
  the file afterwards. See `tmp/qualification-queue/B23/*.review.md` for the usual layout: verdict, ref, base,
  commit, verified tree, numbered findings, scope, mutation checks.
- The review binds to the ref's tree, with ID `<tree>/<n>` (for example `928603021…/1`).
- `accepted` leaves the ref `gated`. `changes` sets it to `returned`. The author fixes the problem and submits
  again, which gives a new tree and needs a new review.
- Refused when the ref is unknown, in state `submitting`, `merging`, `merged` or `withdrawn`, when you submitted
  it, or when the role is wrong.

## Read reviews

```sh
$R review show refs/queue/586/3
$R review show <tree-id>
```

## Owner override (owner only)

```sh
$R review override <tree-id> --reason "<why>"
```

- Allows a high-risk tree to run on a guest without an accepted review. It never satisfies the merge
  precondition.
- Stored as `tmp/state/overrides/<tree>.json`.
- The coordinator records overrides only through `tmp/runs/COORD-PT/override-main.sh "<reason>"`. That script
  accepts only the tree of pushed `main`. It mints a 5-minute owner token, records the override, deletes the
  token, and logs to `tmp/runs/COORD-PT/LOG.md`. AGENTS.md requires every override to go through the
  coordinator's override script.
