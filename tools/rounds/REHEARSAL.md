# PT-42 process rehearsal

PT-43 is one cutover. Keep the legacy sources and recordings through owner
acceptance of this rehearsal. Use the custody sequence in DESIGN §10.2. The
first live use is c04 only, after offline review. From custody onward, only
the new route operates the slots. Stop on any new Xid, host instability or
uncertain guest state and preserve the evidence before recovery.

## Offline drill index

Run from the Cargo workspace (`tools/`), with the pinned Rust toolchain.
Set `E` to an absolute, private rehearsal evidence directory under the run
directory. Set the temporary directories, Cargo home and target, Wine
prefix, and XDG directories inside that same run directory. Keep test
processes in the private mount and network namespaces used by the workspace
test gate. Check CPU, memory and disk admission before the test run.

For each row, invoke `drill <id> <package> <filter>` with the three literal
table entries below:

```bash
drill() {
    local id=$1 package=$2 filter=$3
    cargo test --offline --locked -j2 --no-fail-fast -p "$package" "$filter" \
        -- --test-threads=4 >"$E/$id.log" 2>&1 || return
    grep -Eq '^test [^ ]+ \.\.\. ok$' "$E/$id.log"
}
```

All drills here are **offline**. The assertions use private Git
repositories, fake host/runner responses or private local processes.
A pass requires the named test to execute and pass. The evidence is
`$E/<id>.log`, including for a failing invocation.

| ID | Package | Filter | Expected outcome |
|---|---|---|---|
| gate-failure | rounds-core | `gate_failure_keeps_main_and_ref` | Injected gate failure keeps main unchanged and leaves the reviewed ref gated. |
| rebase-conflict | rounds-core | `conflict_returns_to_author` | A conflicting change returns to the author without a gate invocation or main advance. |
| stale-artifact | rounds-core | `wrong_artifact_tree_is_refused` | A package from a different tree is refused even when the file hashes match. |
| swapped-binary | rounds-core | `swapped_and_missing_binaries_are_invalid` | Swapped and missing guest binaries are named and the binding is invalid. |
| disk-limit | rounds-core | `disk_limit_stops_running_group` | Crossing the private disk allowance stops the running process group. |
| killed-job | rounds-core | `killed_jobs_recover_at_transaction_boundaries` | A killed job is finalized by recovery at each tested transaction boundary. |
| crash-recovery | rounds-core | `scheduler_recovers_submit_after_kill_at_each_publication_boundary` | Kill the submitting process at nine checkpoints. Scheduler recovery reconciles the ref, gate and ledger. Resubmission succeeds and a second recovery adds no ledger entries. |
| boot-failure | rounds-core | `run::tests::boot_failure` | The fake exhausted boot produces infra and a not-run test, stops the child and pulls logs. |
| simulated-xid | rounds-core | `one_xid_quarantines_one_slot` | Inject a journal line through the watcher's replay feed. Follow the production watcher and leased-job paths to a quarantined result and slot record with Xid 31 and verified journal evidence. |
| xid-attribution | rounds-core | `xid_does_not_quarantine_the_other_slot` | The attributed lease is quarantined. The second concurrent lease is not quarantined, reaches the fake backend and ends with that backend's `Infra` status (`fake job ran`); the drill shows the absence of quarantine, not a successful finish. |
| xid-unattributed | rounds-core | `unmatched_pid_stops_host_and_quarantines_every_lease` | An unmatched PID stops admission and quarantines both leases with reason `xid-unattributed`. |
| xid-persistence | rounds-core | `quarantine_copies_xid_to_slot_record` | Companion check for scheduler persistence of an already classified Xid 31. |

The journal-input drills depend on PT-30 (`4074b9bd1`) landing in the same
batch. Run them on the integrated tree and retain each log. Their fake
journal feed calls `follow_journal` and checks the result of `run_leased`.
The persistence companion alone cannot satisfy the simulated Xid drill.

Also run `drill submit-gate rounds-cli submit_propagates_a_failed_gate_without_writing_any_ref`
to verify submit's failure path and
`drill invalid-run rounds-core run::tests::invalid_binding` to verify that an
invalid binding prevents the probe from executing.
`drill merge-recovery rounds-core recovery_before_and_after_mirror_update`
checks recovery on either side of the mirror update. For a positive workflow
control run
`drill submit-success rounds-cli submit_hands_off_index_and_every_changed_tree_requires_review`
and
`drill merge-success rounds-core clean_rebase_carries_review_and_pushes_only_after_exact_gate`.
The first verifies staged handoff and review identity. The second verifies
that an exact gate is required for publication to its private test remote.
`drill scheduler-four rounds-core four_distinct_slots_then_fifth_on_release`
is the offline control for four distinct leases and reuse after release.
Keep the index, execution logs and rehearsal report together.

## Historical source replay

The retained evidence is read-only. Work from the rehearsal-plan checkout
and set `Q` to the absolute path of the original `tmp/qualification-queue`.
The shell block below creates a fresh, independent bare clone and index under
`$E`. Its standard output is the tree evidence. It imports the exact legacy
patches and reports the staged tree, a second application on the historical
merge parent, and the historical merge tree. Every input digest and staged
tree must match. A merged tree mismatch needs an explanation. The one known
difference is explicitly checked so any additional change fails.

```bash
(
    set -euo pipefail
    repo=$(git rev-parse --show-toplevel)
    test ! -e "$E/replay.git"
    git clone --quiet --bare --no-local "$repo" "$E/replay.git"
    export GIT_DIR="$E/replay.git" GIT_INDEX_FILE="$E/replay.index"
    unset GIT_WORK_TREE
    # ID, path relative to Q, SHA-256, staged base, staged tree, merged commit.
    while read -r id patch digest staged_base staged_tree merged_commit; do
        printf '%s  %s\n' "$digest" "$Q/$patch" | sha256sum --check
        git read-tree "$staged_base"
        git apply --cached "$Q/$patch"
        staged=$(git write-tree)
        test "$staged" = "$staged_tree"

        parent=$(git rev-parse "$merged_commit^")
        git read-tree "$parent"
        git apply --cached "$Q/$patch"
        replay=$(git write-tree)
        merged=$(git rev-parse "$merged_commit^{tree}")
        printf '%s staged=%s merge_parent=%s replay=%s merged=%s\n' \
            "$id" "$staged" "$parent" "$replay" "$merged"
        if [[ "$id" = 29-r4 ]]; then
            test "$replay" = 7b7e2346dbcc98448ec55f6358eb082847f1359d
            test "$merged" = fab582c43ff74159124b4ffcf0cbfee630ab723a
            git diff "$replay" "$merged"
        else
            test "$replay" = "$merged"
        fi
    done <<'RECORDS'
29-r3 card29-committed-buffer-r3/source.patch ceefc81b407888635b4506fb2ab26e0e233707218abb85c4c6faf83775b94977 4366e287a0ec728e3f8313a0209bcfdb1d164fae f6ebf601199e7df08004a85e0fe5240e8bb8cba5 257ba73abc79a169b7bbd983621cf9ec975b57b9
29-r4 card29-committed-buffer-r4/source.patch 362590d4ee18608a1c471116f9c3b5c72037c69e828f9d6ad26bb7285d03d4cc 257ba73abc79a169b7bbd983621cf9ec975b57b9 53b03aee01b5fff48afb8ccdc082311d6438b829 b81ae391865e95bd02351cf31257378e773a525d
265 card265-mrt-word-limit/card265.patch 7a17d679f21746ec222efb65e27ff5e8c91f9eb321ae6e836fbf959ec9b7204f bcd7da6880d205f6a08d81df3cef77fe95321f22 52bd2e1ed38515bf55fd5994509252f44a5b7b14 9215c8a82467393c8de3731925d4118d1548a09f
147 card147-level-zero-probe-r3b/change.patch 13bb0aa69236ea6e4f2fb935c7a374b6e598bcc9f985d253e47c34c60db379e3 257ba73abc79a169b7bbd983621cf9ec975b57b9 afd2cd5e2c56bf129cf94fee5b4828a0cd222fc5 2d4be487b8b2f02fcf7cdeb85be2c42df4390ab0
280-A card280-compiler-export-r2/change.patch 37425b627d2b37ed0b093dcd515e78d19574f25e542e27213f5890e922d63a30 bcd7da6880d205f6a08d81df3cef77fe95321f22 c3e3d03176b3fd676389389f24b50b6b8bae9bb6 026f1e01c114eae76d68bfb213113e23e5654ef4
280-B card280-hs-ds-bind-draw/change.patch 8de5770b140ece3a1bc043e5a30990a433ad704265dd0c9349f22cde4687dac7 c3e3d03176b3fd676389389f24b50b6b8bae9bb6 1b182a73225ce7c412b3ad843e75336b2012e752 3bdc1ceb209b7c9e15df090b891117df302bed9b
436 card436-d3d9-reference/change.patch 1d11f10b38934c99ccb1399d0bb8c28cb126afb88b569977dc460f40c896cc2e bcd7da6880d205f6a08d81df3cef77fe95321f22 ef414f41b8b08715bce23269be00075b0a7b8889 ad431198307c31c7aaca533f09a7b14bf4e7729b
RECORDS
) >"$E/historical-trees.log" 2>&1
```

For #29 r4 the legacy merge omitted `test-wddm-present-pitch` from the
Makefile's `test` prerequisites. Record the omission and keep both tree IDs
when reporting gate coverage. #280 B used A's staged tree as its original
base. #436 uses the original merged patch. The later r2 handoff is a separate
native follow-up whose recorded tree is
`18d05e60e63066ef77024219ec944d7f7c15cc52`.

### Recorded verdicts

The legacy route recorded individual checks, with different suites for
different cards. Preserve `HANDOFF.md` and the referenced check logs from
each replay row's directory. The old outcomes to compare are:

| Replay | Old offline record in the handoff | Old native evidence |
|---|---|---|
| #29 r3 | `make test`, both D3D12 Wine EXEs, switches-off/on `wddm-check` and `test-wddm-virtual` pass. | Trial 2912 plain/custom exit 1 before AllocateCb, WARP exit 0. See `tmp/runs/G03/29l-20261203T103100Z/evidence/REPORT.md` for the output and unattributed host Xid. |
| #29 r4 | Same checks pass, plus switches-on present-pitch. Record the merge difference above. | Trial 2913 native copies exit 0 with zero wrong bytes. See `tmp/runs/G02/29m-20261203T105300Z/evidence/REPORT.md` for both boots, the separate SYSTEM prerequisite and the missing explicit fence completion evidence. |
| #265 | HAL=0/1 make tests and UMD sweeps and the GPUMMU checks pass. Preserve the stock present-pitch fixture failure and adjusted result. | Trial 2651 and WARP exit 0. Baseline exits 1 on six-target readback. Record the corrected probe hash and the two ETW refusals from `tmp/runs/G03/265-20261203T105700Z/evidence/REPORT.md`. |
| #147 | r3b make test, WDDM checks, both UMD sweeps and oracle controls pass. The merge reran test, wddm-check and test-umd, all exit 0 (`tmp/runs/X01/147-20261203T1150Z/logs/summary.txt`). | The r3b handoff pins media and delegates the procedure to r3. Require a completed verdict for those pins. Earlier mip-chain results cover different inputs. |
| #280 A | HAL=0/1 make tests, builds and ordinal-13 checks pass. The supplemental dual-bitness package helper refuses the listed imports. | Compiler-only, no native verdict. |
| #280 B | Internal D3D11 table, both bitness builds and C6 callback tests pass. | Offline-only patch-state validation. The handoff leaves native submission and a WARP comparison outstanding. |
| #436 | Preserve reference-reader checks, executables and Wine control outputs. | Original handoff leaves native acceptance pending. See the r2 `NATIVE.md` for trial 6376 and the interactive reference-device procedure. |

### Projected trees and same-scope comparisons

[The comparison inputs](rehearsal/gate-comparison.md) pin the projected
trees and the exact scope and expected verdict of each check. Reproduce
these IDs after the independent historical replay. Run the comparisons
offline in separate rehearsal roots with private tool configurations. An
individual suite result establishes only the corresponding historical
check. Preserve the full suite receipt, its logs and the registry used.

### Offline submit and merge

For each case use a fresh initialized rehearsal root `R` under a private
installed-shaped tool's `tmp/rehearsal/`. For a historical-workflow
replay, seed the private `src` main with a commit whose tree is the
projected historical merge parent. Set the private repository's local
`user.email`. Let `work start` initialize the mirror. Apply the original
historical patch and expect the projected historical merge tree, except
for #29 r4 where the expected tree is the projected reapplied tree with
the present-pitch prerequisite. Compare the latter separately to the
projected historical merge.

For this offline replay use a reviewed private registry containing only
the supported passing scoped suites for that case. Its default gate is
the rehearsal workflow gate. Run intentional failure comparisons such as
the #265 stock fixture separately. Keep the registry and scope with the
receipts. If the rehearsal must also exercise the production full gate
offline, use a migration-bearing baseline with the approved profile,
manifest inventory and full gate targets. Record and approve the added
compatibility changes and the exact extended tree IDs before running it.

Use one `card`, approved `patch` (absolute path), and `label` per replay.
The historical order was #29 r3, #280 A, #280 B, #436, #265, #147, #29 r4.
Use the author, reviewer and coordinator identities required by DESIGN for
their respective commands. The named `work`, `ref`, `base_tree` and
`submitted_tree` come from the corresponding JSON receipts. Record each command and both
streams plus exit status, preserving failures before stopping the sequence.

```bash
rounds --root "$R" --json work start "$card"
git -C "$work" apply --index "$patch"
git -C "$work" write-tree
rounds --root "$R" --json submit --card "$card" --path "$work" --title "Rehearsal: $label"
rounds --root "$R" --json gate "$submitted_tree" --base "$base_tree" --card "$card" --no-cache
rounds --root "$R" --json review "$ref" --verdict accepted --findings "$E/$label-findings.md"
# Record required native qualification from the installed-root procedure below.
rounds --root "$R" --json merge "$ref"
git --git-dir="$R/tmp/mirror/vgpu-drivers.git" rev-parse 'main^{tree}'
```

Retain receipts under `$E/$label/`. Compare the submit tree to the staged
tree, and compare the final mirror tree to the expected projected tree
for the patch on the merge parent. Review each legacy check against the
corresponding new suite's status and logs in `$R/tmp/runs/<job>/evidence/gate/`. Save the submit gate, explicit
gate and merge gate result IDs and verify their evidence with
`rounds --root "$R" result verify <job>`. Record unmatched checks and suite
criteria explicitly. A skipped suite, unavailable prerequisite or an
unexplained verdict difference leaves the comparison open. A rehearsal root
must keep publication and board posts disabled.

## Native rehearsal and timing

Use the installed workspace root `I`, with the executable at
`$I/tmp/tool/<tool-id>/rounds`. Use that same deployed binary for every
installed command below. Confirm the coordinator has exclusive custody
under DESIGN §10.2. Complete c04-only first-live qualification before wider
work. Capture managed host state and the four local slot records before and
after each run group, along with resource measurements and admission. Save
the scheduler view with `rounds --root "$I" --json queue list --all`.
Require the deployed scheduler to be active for background submissions.
The reviewed PT-42 base still has a host child-preparation stub. Begin
native dispatch only once the integrated deployment has working managed
preparation, runner and evidence pull.

### Transfer an approved native commit

The coordinator takes the reviewed projection commit with the planned
manifest blobs already in that commit's `windrivers2/tests/*.test.toml`.
Review the precise manifest selection, commands, profile, probe build and
oracle before transfer. Adding or altering a manifest creates a new tree
that needs review and its own gate. Record `commit`, its parent tree
`base_tree`, `tree`, manifest paths and their SHA-256 values, profile and
the offline review evidence in the receipt. Each selection below must
resolve to exactly one profile. For #265 the MRT commands and WARP control
are required. The sampler control alone is insufficient. The historical
corrected probe SHA-256 is
`adfca36d18bb35f825c680bd3b7f334481f5789824326adeff56f219d6cec670`.
Its commands were `probe.exe --mrt-word-budget` and the same command with
`--warp`. The uncorrected staged executable exited 2 before testing. Bind
the approved native probe to its actual source and package and preserve
that distinction in the comparison.

Have the source custodian export a local Git bundle of that commit at
`refs/heads/pt42-transfer`; capture the bundle SHA-256 during export and
verify it against the approved receipt before import. The coordinator is
the sole mirror writer for this transfer. With other mirror writers
quiesced, fetch the single local ref into a new isolated ref on the
installed mirror. Use a fresh `label` per transfer. Initialize the installed
mirror through normal deployment before this step. Leave both mains,
queue refs and the offline rehearsal workspace in place. Keep the
transfer ref pinned through evidence acceptance.

```bash
mirror="$I/tmp/mirror/vgpu-drivers.git"
pin="refs/rehearsal/pt42/$label"
git --git-dir="$mirror" fetch --no-tags --no-write-fetch-head -- "$bundle" "refs/heads/pt42-transfer:$pin"
test "$(git --git-dir="$mirror" rev-parse "$pin")" = "$commit"
test "$(git --git-dir="$mirror" rev-parse "$commit^{tree}")" = "$tree"
test "$(git --git-dir="$mirror" rev-parse "$commit^1^{tree}")" = "$base_tree"
git --git-dir="$mirror" show "$commit:$manifest" | sha256sum
```

Repeat the final hash check for each manifest and compare it to the
approved receipt. Retain the command outputs. Run a fresh **full** gate
in the installed root using the installed registry and toolchain. Verify
the resulting `gate_job` there and require its pass. For a profile or delta
requiring native risk approval, authorization is local to the installed
root. For a bundle-only import without an installed review, the owner
records an explicit override for the exact tree after inspecting the
offline review, native manifest and installed gate. Preserve the owner
reason and decision. Never copy a gate result, review record, override,
queue entry or custody record between roots.

```bash
rounds --root "$I" --json gate "$tree" --base "$base_tree" --card "$card" --no-cache
rounds --root "$I" --json result verify "$gate_job"
# Owner identity, when required by the risk check.
rounds --root "$I" --json review override "$tree" --reason "$approved_reason"
```

### Run and bind the evidence

Set `tests` to the approved comma-separated selection, `slot` to the
assigned slot, and `job` to the returned native job ID. Use the full
commit ID so the run also resolves the reviewed parent.

```bash
rounds --root "$I" --json run "$commit" --tests "$tests" --slot "$slot" --no-post \
    >"$E/$label-native.json" 2>"$E/$label-native.stderr"
rounds --root "$I" --json result verify "$job" >"$E/$label-verify.json"
```

Preserve the result and verified evidence from `$I/tmp/runs/$job/`.
Correlate the run's commit, tree, base, tool and toolchain to the approved
receipt and installed gate. Check the manifest digests, test/profile
selection, artifact and installed-file binding, slot and child identity. Record evidence locations and hashes in the offline workflow report.
Compare #29's native and WARP modes separately, including same-session
prerequisite evidence. Compare both refused #265 draws and the successful
five-target draw on the same device, with WARP as control. For #147 and #436
record device identity and compare against the pinned references. An
unavailable oracle or missing manifest keeps the case open.

For the timed comparison use #265. Retain the old manager start and clean
stop records and the trial probe exits. Time the corresponding new
installation, test and cleanup interval from the new host and runner
timestamps. Record total wall time, queue wait and phase times where both
routes provide the same boundaries. A measurement with different boundaries
needs its own label. The old run happened before the new run. Use the
recording, with any fresh old route requiring a separate owner decision and
sequential scheduling before new-tool custody. With the approved #265
selection in `commit`, `tests` and `slot`, capture elapsed client time and the
native receipt in one invocation:

```bash
TIMEFORMAT='elapsed_s=%R'
{ time rounds --root "$I" --json run "$commit" --tests "$tests" --slot "$slot" --no-post \
    >"$E/265-timed.json" 2>"$E/265-timed.stderr"; } 2>"$E/265-timed.elapsed"
```

Record that client measurement separately from the active native interval
derived from the result. A missing old timestamp leaves the corresponding
phase comparison open.

For the full four-slot run, approve and preflight four distinct selections.
Set `commit1` through `commit4` and `tests1` through `tests4` to the
installed pins' commit IDs and manifest selections. Submit all four to the
same scheduler in one pass. Keep each receipt and exit. A queued receipt has exit 7 and schema `rounds.pending/1` on this base.
Record other exits before proceeding and preserve any jobs already queued. Use the four resulting job IDs to retrieve final
verdicts after the scheduler finishes.

```bash
rounds --root "$I" --json run "$commit1" --tests "$tests1" --slot c01 --no-post --no-wait >"$E/c01.json" 2>"$E/c01.stderr"
rounds --root "$I" --json run "$commit2" --tests "$tests2" --slot c02 --no-post --no-wait >"$E/c02.json" 2>"$E/c02.stderr"
rounds --root "$I" --json run "$commit3" --tests "$tests3" --slot c03 --no-post --no-wait >"$E/c03.json" 2>"$E/c03.stderr"
rounds --root "$I" --json run "$commit4" --tests "$tests4" --slot c04 --no-post --no-wait >"$E/c04.json" 2>"$E/c04.stderr"
rounds --root "$I" --json queue list --all >"$E/four-slot-queue.json"
rounds --root "$I" --json result show "$job" >"$E/$job-result.json"
rounds --root "$I" --json result verify "$job" >"$E/$job-verify.json"
```

Repeat `result show` and `result verify` for every submitted job after it
finishes.

Verification requires an interval when all four jobs were doing native work,
the expected verdict and binding from each, clean release, and evidence
verification for all four jobs. Concurrent submission alone gives no proof
of overlapping execution. Record job IDs, active intervals, final slot
state, host health and admission figures. Use the offline simulated Xid and
boot drills for failure injection. DESIGN §10.2 also calls for a
foreign-change drill. A fake for the actual fingerprint check and
quarantine path is a separate prerequisite.

The owner reviews the linked evidence for every drill, replay, timing
interval and slot before accepting the rehearsal report and authorizing
PT-43.
