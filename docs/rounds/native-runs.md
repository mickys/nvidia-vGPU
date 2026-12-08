# Native runs

[Back to the index](../rounds-usage.md)

## Run tests on a slot

```sh
$R run <tree> --tests <name>[,<name>...] --slot c0N [--profile <p>] [--cold]
$R run <tree> --card <card>            # every manifest whose cards list contains <card>
```

- `<tree>`: a tree ID, commit, `main` or queue ref. For `main`, take the tree with
  `git -C $W/src rev-parse 'main^{tree}'`.
- `--slot c0N`: run on your assigned slot. AGENTS.md lets a lane token use `--slot` on its own slot. DESIGN 5.2
  lists `--slot` as coordinator-only for plain worker tokens.
- `--profile`: overrides each test's manifest profile. Without it, tests that need different profiles become
  separate jobs, and the command prints a `rounds.result-list/1`.
- `--cold`: no snapshot. Install on a fresh base and cold boot.
- `--no-wait`: queue it and exit 7. Check it later with `rounds result show <job>`.

**Refused before queueing (exit 2):** no gate pass for the tree under the current tool; a high-risk tree without an
accepted review or owner override; an unknown test or profile; custody not taken.

**What the job does:** it leases the slot, builds or reuses the artifact, resets the child, installs, does a clean
stop and fresh start (cold boot), checks the runner, checks the binding, runs plan steps, the reference and the
test with its collectors, collects ring log and event logs, stops the child, pulls evidence, writes the result,
posts it to the card (coordinator `--no-post` skips that) and releases the slot.

Boot retries are automatic (`boot-retry`, `first-boot-failed`, at most 2). They show up as infra events but do not
by themselves fail the run.

## Result statuses

| Status | Exit | Meaning | What to do |
|---|---:|---|---|
| `pass` | 0 | Every test met its verdict | Record it on the card |
| `fail` | 1 | A test failed: wrong exit, missing `EXIT` line, unmatched judged pattern, compare mismatch, or timeout | Read the test's stdout and judged lines |
| `invalid` | 3 | The result cannot be trusted: binding mismatch (wrong package or driver loaded), unrecorded base, stale tree | Fix the setup. Do not count it as pass or fail |
| `infra` | 4 | Infrastructure: boot failure after retries, lost guest, timeout of a host step, disk limit, cancel, tool recovery, or a reference that failed | Read `infra_events`. Rerun once the cause is gone |
| `quarantined` | 5 | Xid, foreign change or uncertain guest state. The slot is now quarantined | Stop. Tell the coordinator. Do not reuse the slot |

`infra` and `quarantined` runs may still contain tests that recorded `pass`. The run status is what counts.

**Known infra cause:** two browser qualification runs at the same time (`edge-desktop` on c03 and
`firefox-qualification` on c04) both ended `infra` (#586, #591). Each ran correctly alone. Run browser tests one
at a time.

## Where evidence lands

```
tmp/runs/run-<yyyymmddThhmmssZ>-<8hex>/
  result.json                     # the record (schema rounds.result/1); written last
  logs/job.json  logs/steps.jsonl  logs/tool.log
  evidence/host/                  # domain.xml, qemu.log, journal.txt, commands.jsonl
  evidence/guest/                 # runner.jsonl, setupapi.dev.log, eventlog/*.evtx, dumps/*.dmp, ringlog.*
  evidence/tests/<test>/          # stdout.txt, stderr.txt, judged.txt, files/, qualification.json
  evidence/collectors/<name>/
```

A `runs/<job>/` directory without `result.json` is an unfinished job. Each job stays under 10 GiB. Evidence past
the cap is not pulled. `gc` removes the directory once the card is Done; the `result.json` attached to the card
is the permanent record.

```sh
$R result show <job>                 # the result document (exit 7 while running)
$R result diff <job-a> <job-b>       # per-test status and binding differences
$R result verify <job>               # schema and evidence digest check; 0 or 3
```

## Reading `result.json`

- `status`: the run status above.
- `run.tests[]`: per test `name`, `status`, `exit_code`, `exit_line_ok`, `judged[]` (`ok`, `reference_line`),
  `unmatched_patterns`.
- `binding`: which package, driver files and base were really present. A mismatch makes the run `invalid`.
- `infra_events[]`: `kind` (`boot-retry`, `cancelled`, `tool-recovered`, …) and `detail`.

## Reading `qualification.json`

Interactive qualification tests (`firefox-qualification`, `edge-desktop`, `desktop-updates`, …) write
`evidence/tests/<test>/qualification.json` with three top-level keys:

- `custody`: `job`, `test`, `attempt`, `boot` ID, `child`, `console_session`, `manifest_sha256`. Use it to check
  that the evidence belongs to this job and this boot.
- `plan`: the qualification variant that ran.
- `judgment`: `outcome` (`pass`/`fail`), `reason` (for example `Edge desktop capture mismatch`) and `detail`. For
  browsers, `detail` has `activity` (DXGI adapters and GPU engine samples, so you can check that the vGPU
  adapter, not Basic Render, did the work), `renderer`, `captures`, `browser_evidence` and `title`.

The raw captures are next to it in `evidence/tests/<test>/qualification/`.

```sh
python3 -I -c 'import json,sys;d=json.load(open(sys.argv[1]));j=d["judgment"];print(j["outcome"],j.get("reason"))' \
  $W/tmp/runs/<job>/evidence/tests/<test>/qualification.json
```
