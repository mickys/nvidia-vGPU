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

All nine drills here are **offline**. The assertions use private Git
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
| simulated-xid | rounds-core | `quarantine_copies_xid_to_slot_record` | The fake Xid quarantines the slot and the persisted slot record carries code 31. |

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
        if ! git cat-file -e "$merged:windrivers2/profiles.toml" 2>/dev/null; then
            printf '%s full rounds gate comparison blocked (historical tree has no profiles.toml)\n' "$id"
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

### New-route workflow on a compatible rehearsal baseline

The seven historical commits predate the profiles and test manifests required
by the new tool. A historical Git tree can be reproduced exactly. A
full build or gate on a tree with the migration prerequisites has a different
tree ID. For each case record the exact projected base, submitted tree and
reviewed merge tree as separate fields. Derive and review the projection
before running any full gate. The historical replay above remains the
independent check of the original trees.

Use an initialized rehearsal root `R` under the installed binary's
workspace `tmp/rehearsal/`, following DESIGN §§3.1, 4.0 and 13. Seed its
independent mirror with the reviewed compatible baseline, without a remote
push destination. Choose one `card`, approved `patch` (absolute path),
and `label` per replay. For a single rehearsal train, the recorded merge
order was #29 r3, #280 A, #280 B, #436, #265, #147, #29 r4. Use the author,
reviewer and coordinator identities required by DESIGN for their respective
commands. The named `work`, `ref`, `base_tree` and `submitted_tree` below
come from the corresponding JSON receipts. Record each command and both
streams plus exit status, preserving failures before stopping the sequence.

```bash
rounds --root "$R" --json work start "$card"
git -C "$work" apply --index "$patch"
git -C "$work" write-tree
rounds --root "$R" --json submit --card "$card" --path "$work" --title "Rehearsal: $label"
rounds --root "$R" --json gate "$submitted_tree" --base "$base_tree" --card "$card" --no-cache
rounds --root "$R" --json review "$ref" --verdict accepted --findings "$E/$label-findings.md"
# Complete any required native run from the native section before merging.
rounds --root "$R" --json merge "$ref"
git --git-dir="$R/tmp/mirror/vgpu-drivers.git" rev-parse 'main^{tree}'
```

Retain receipts under `$E/$label/`. Compare the submit tree to the staged
tree, and compare the final mirror tree to the expected projected merge
tree. Review each legacy check against the corresponding new suite's status
and logs in `$R/tmp/runs/<job>/evidence/gate/`. Save the submit gate, explicit
gate and merge gate result IDs and verify their evidence with
`rounds --root "$R" result verify <job>`. Record unmatched checks and suite
criteria explicitly. A skipped suite, unavailable prerequisite or an
unexplained verdict difference leaves the comparison open. A rehearsal root
must keep publication and board posts disabled.

For an approved same-scope mapping, run the following comparison offline.
Invoke `compare_gate make-test 0` and `compare_gate wddm-check 0` for the
matching #147 merge checks, and `compare_gate test-umd 0` for its UMD test.
The #29 and #265 switches, the #265 stock and adjusted fixtures, and the
#280 table and export checks need mappings that preserve those exact
inputs. The registry's standard suite result alone cannot prove those
variants. Store the mapping and source log references with the receipts.

```bash
compare_gate() {
    local suite=$1 expected=$2 actual
    if rounds --root "$R" --json gate "$submitted_tree" --base "$base_tree" \
        --card "$card" --suite "$suite" --no-cache \
        >"$E/$label/$suite.json" 2>"$E/$label/$suite.stderr"; then
        actual=0
    else
        actual=$?
    fi
    printf '%s expected_exit=%s actual_exit=%s\n' "$suite" "$expected" "$actual" \
        >>"$E/$label/gate-comparison.log"
    test "$actual" -eq "$expected"
}
```

Check the result's suite details even when the numeric verdict matches.
For example, exit 1 can also represent a missing prerequisite. The
original trees have no compatible baseline projection in this card, so
these comparisons remain pending.

## Native rehearsal and timing

Use the approved rehearsal root and custody per DESIGN. Before dispatch,
confirm c01–c04 are idle and under the new tool's custody. Save the output of
`rounds --root "$R" --json slot status >"$E/slots-before.json"` before
dispatch. Record the host
resource measurements, configured guest bounds and scheduler admission. Use
only already gated and reviewed trees. Each selection must have an approved
manifest matching the historical commands, profile, device identity and
oracle. Missing manifests or completed old verdicts remain open in the
report. In particular, a #265 card-wide run selecting only the sampler
control cannot count as the MRT replay.

For each native replay select the specific manifest and pin its evidence to
the new tree and slot. The coordinator sets `tree`, `tests` (one approved
comma-separated selection), `slot`, and `label`:

```bash
rounds --root "$R" --json run "$tree" --tests "$tests" --slot "$slot" --no-post \
    >"$E/$label-native.json" 2>"$E/$label-native.stderr"
rounds --root "$R" --json result verify "$job" >"$E/$label-verify.json"
```

Preserve the run result and its bound evidence from `$R/tmp/runs/$job/`.
Compare status, per-probe exits and decisive fields against the recorded
verdicts above. Compare #29 native and WARP modes separately and record
same-session prerequisite evidence. Compare both refused #265 draws and
the succeeding five-target draw on the same device, with the WARP control.
For #147 and #436 record device identity and compare against their pinned
reference under the procedures above. Use `not applicable` only for
qualification that had no native target. An unavailable oracle is open.

For the timed comparison use #265. Retain the old manager start and clean
stop records and the trial probe exits. Time the corresponding new
installation, test and cleanup interval from the new host and runner
timestamps. Record total wall time, queue wait and phase times where both
routes provide the same boundaries. A measurement with different boundaries
needs its own label. The old run happened before the new run. Use the
recording, with any fresh old route requiring a separate owner decision and
sequential scheduling before new-tool custody. With the approved #265
selection in `tree`, `tests` and `slot`, capture elapsed client time and the
native receipt in one invocation:

```bash
TIMEFORMAT='elapsed_s=%R'
{ time rounds --root "$R" --json run "$tree" --tests "$tests" --slot "$slot" --no-post \
    >"$E/265-timed.json" 2>"$E/265-timed.stderr"; } 2>"$E/265-timed.elapsed"
```

Record that client measurement separately from the active native interval
derived from the result. A missing old timestamp leaves the corresponding
phase comparison open.

For the full four-slot run use four approved, distinct selections and set
`tree1` through `tree4` and `tests1` through `tests4` to those immutable
trees and manifest selections. Submit all four to the same scheduler:

```bash
rounds --root "$R" --json run "$tree1" --tests "$tests1" --slot c01 --no-post >"$E/c01.json" 2>"$E/c01.stderr" &
p1=$!
rounds --root "$R" --json run "$tree2" --tests "$tests2" --slot c02 --no-post >"$E/c02.json" 2>"$E/c02.stderr" &
p2=$!
rounds --root "$R" --json run "$tree3" --tests "$tests3" --slot c03 --no-post >"$E/c03.json" 2>"$E/c03.stderr" &
p3=$!
rounds --root "$R" --json run "$tree4" --tests "$tests4" --slot c04 --no-post >"$E/c04.json" 2>"$E/c04.stderr" &
p4=$!
for pid in "$p1" "$p2" "$p3" "$p4"; do
    if wait "$pid"; then rc=0; else rc=$?; fi
    printf '%s %s\n' "$pid" "$rc"
done >"$E/four-slot-exits.log"
rounds --root "$R" --json queue list --all >"$E/four-slot-queue.json"
rounds --root "$R" --json slot status >"$E/slots-after.json"
```

Verification requires an interval when all four jobs were doing native work,
the expected verdict and binding from each, clean release, and evidence
verification for all four jobs. Concurrent submission alone gives no proof
of overlapping execution. Record job IDs, active intervals, final slot
state, host health and admission figures. Use the offline simulated Xid and
boot drills for failure injection. DESIGN §10.2 also calls for a
foreign-change drill. A fake for the actual fingerprint check and
quarantine path is a separate prerequisite. The fake Xid test only covers
scheduler quarantine persistence.

The owner reviews the linked evidence for every drill, replay, timing
interval and slot before accepting the rehearsal report and authorizing
PT-43.
