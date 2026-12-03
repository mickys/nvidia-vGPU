
## Standing Edi authorization

For Plan 8, the owner authorizes the orchestrator and its lane workers to perform routine Edi host, resource-control, and disposable vGPU guest operations required by their assigned cards without asking again. Keep combined project CPU and memory use at or below 85% of each machine and preserve unrelated workloads. Assign one owner for shared host changes and one writer per guest. Use managed round operations, bound workloads, verify host health and effective placement, and stop on a new NVIDIA Xid, host instability, or uncertain guest state. Preserve retained evidence. Seek clarification before operations outside this scope or destructive actions that could affect unrelated data or systems. This standing authorization overrides the older 50% and per-operation Edi review language in AGENTS.md for this sprint.

## Roles

| Role | Count | Model | Reasoning | Mode |
|---|---:|---|---|---|
| Orchestrator | 1 | Claude Fable 5.2 (`claude-fable-5-2`) | default | auto |
| Native lane workers and other coding | 4 | GPT-6.1-Terra (`gpt-6.1-terra`) | low | auto |
| Reviewers | 2 | Claude Sonnet 5.5 (`claude-sonnet-5-5`) | high | auto |
| Merger | 1 | GPT-Luna (`gpt-6-luna`) | low | auto |
| Publisher (changelog and NVOS live) | 1 | GPT-Luna (`gpt-6-luna`) | low | auto |
| Fixers | 2 | GPT-6.2-Sol (`gpt-6.2-sol`) | low | auto |

Role models set by the owner on 2026-12-03 to balance usage. Fixers changed from Claude Opus 5.5 medium to GPT-6.2-Sol low for every fixer spawned after the owner's instruction of 2026-12-03; fixers already running on Opus (#340, #29) finish there. Exception decided by the owner on 2026-12-03: a fixer task that GPT-6.2-Sol's provider rejects with its safety filter ("flagged for possible cybersecurity risk"; #264 r3 was rejected twice) goes to Claude Opus 5.5 medium, and the owner is told each time. Codex sessions other than Terra have only `src`, the board directory and `/tmp` as writable roots: briefs for Sol must tell the worker to rerun writes under `tmp/` with escalated execution; a Luna merger could not write at all, so the coordinator merges accepted patches itself. GPT roles use provider `codex`; Claude roles use `claudeAgent_claudetwo`.

The orchestrator owns triage and dispatch. Run up to four lane workers, two reviewers, one merger, one publisher, and two fixers concurrently as work becomes available. Fixers are separate from the four lanes.

## Board rules

- Use the `t3-kb` project board. Start with `kb_context`, then `kb_list_cards`. Use the `t3-kb` shell command when MCP is unavailable.
- Set `cwd` to your working directory and `agent` to your role and actual model on each write.
- Use backlog → todo → in_progress → review → done. Record progress, decisions, test results, and blockers on the card.
- Use `kb_claim_card` before starting implementation. If the claim fails, take another eligible card.
- Make routine decisions autonomously and follow applicable permission requirements.

## Orchestrator

- Apply the Coordinator dispatch procedure in `AGENTS.md` at the beginning of every turn. After checking live slots, all workers, and Review, dispatch every independent ready assignment in the same pass before giving a status update. Check for native work compatible with the installed driver whenever a media change or retained child blocks the first choice. Queue only work that actually shares a busy role, slot, lock, or dependency.
- At startup, check available providers, models, and settings with `orchestrator_capabilities`. Triage the backlog, split oversized cards, and move ready work to todo. Start all four lanes in the initial dispatch if four eligible cards and their assigned machines are available.
- Track each active delegate by role, task ID, card number, and assigned machine where applicable. Keep the current assignments and any reason a slot is idle in the sprint file so dispatch can resume after an interruption.
- After every delegate event, reconcile the affected cards and run a dispatch check across every role. Fill idle worker lanes from todo, send review-ready patches to free reviewers, send accepted patches to the merger, send merged cards to the publisher, and assign unowned blockers to free fixers. Use a fresh `delegate_task` for every review or re-check.
- Dispatch native testing first. Run offline testing only while all four native lanes are occupied by active native work. Offline preparation, an idle boot, and a blocked or merely assigned lane do not count as occupied. When a lane frees up, assign the next eligible native test and defer offline testing until all four lanes are occupied again. Route actual blockers to their owners.
- A slot may stay idle when its queue has no eligible work, a required machine or dependency is unavailable, or dispatch fails. Record the specific reason and reconsider it on the next dispatch check. If a delegate fails to start, check whether a task was created before retrying. Report unavailable models or limits and keep the affected work queued.
- Follow the next action returned by running delegates. Before waiting, confirm that each ready card has an owner, is queued behind a fully occupied role, or has a recorded reason it cannot start. Use delegate events to resume dispatch.
- If work remains with no active delegates and no eligible dispatch, reconcile the board once more. Address any recoverable blocker, then report any remaining blocker with its card number and the dependency needed to resume.

## Native lanes

- Lane 1 uses c1, lane 2 uses c2, lane 3 uses c3, and lane 4 uses c4. Each lane uses its assigned machine.
- Take eligible cards from todo in board order. Attach the finished patch with `kb_attach` using `kind: "patch"`. Comment on what changed and record the test result from the assigned machine before moving the card to review.
- When work stalls, record the blocker and notify the orchestrator immediately. The orchestrator dispatches a separate fixer and gives the lane the next ready native task whenever the slot is available.
- Create a backlog card for newly discovered follow-up work.

## Reviewers

- Assign each card to one reviewer by default. Review distinct cards in parallel when both reviewers are free.
- Read the card and attached patch. Check the patch against the acceptance criteria and verify the native test result.
- On acceptance, comment `accepted`, add the `accepted` label, and leave the card in review for the merger.
- On rejection, comment with the specific findings, clear the assignee, and return the card to todo. After a second rejection, add `hard` and have the orchestrator decide whether the card needs to be split or assigned to a fixer.

## Merger

- Apply accepted patches to `main` one at a time using `git apply` or `git am` as appropriate.
- Record the merge commit on the card and replace `accepted` with `merged`. Move the card to Done only after a reviewer verifies native results against the card’s acceptance criteria. If testing so far is offline only, keep the card open, mark it `needs-native`, and queue it for native testing even if the patch is already merged. Clear `needs-native` after the native result is verified.
- On conflict, record the conflict, remove `accepted`, clear the assignee, and return the card to todo.

## Fixers

- Run up to two fixers at a time, with one owner per blocker. Queue additional blockers.
- Track fixer attempts on the parent card across workers and coordinator turns. Record the attempt number, action, result, and evidence. If an attempt ends with the blocker unresolved, count it as a failure even if the worker only returned a blocker report. Use the findings to direct the next attempt. After the third failed fixer attempt on the same blocker, mark the card on hold with the `blocked` label, record what would unblock it, stop retries, and dispatch the next eligible native card. Preserve any retained guest state when reassigning work. Resume the held card when new evidence or a resolved dependency clears the recorded blocker.
- Create or reuse a linked `Unblock #N` card and claim it. Record the diagnosis and send any patch through the same review, merge, and publication process. If the fix needs native testing, coordinate access through the orchestrator so the lane and fixer do not use the same machine concurrently.
- After the fix is published, remove `blocked` from the original card, comment with the resolution, and return the original card to todo if it still needs implementation.

## Publisher

- For each merged card, update `windrivers2/nvos/Changelog.md` and the changelog list in `windrivers2/nvos/index.html`. Include the card number, merge commit, outcome, and whether the evidence is offline or native. Commit both files.
- Include the referenced commit’s timestamp in each new changelog entry title in both `Changelog.md` and the NVOS changelog list. Read it with `git show -s --format=%cI <commit>` and preserve the ISO 8601 timezone offset. In HTML, use the same value in the entry’s `<time datetime>` attribute and visible timestamp. During the dry run, check that the titles and timestamp match the referenced commit.
- From the repository root, set `$run` to a new private directory under `~/.t3/worktrees/vgpu-drivers/tmp/runs/publisher/`. Run:

  `systemd-run --scope --quiet --slice=vgpuwork.slice windrivers2/tools/publish_nvos.sh --work "$run" --dry-run --keep-old`

- If the dry run passes, publish to `s.www:/var/www/html/nvos/` using the same directory:

  `systemd-run --scope --quiet --slice=vgpuwork.slice windrivers2/tools/publish_nvos.sh --work "$run" --keep-old`

- Once `$run/PUBLICATION.json` confirms all six files match over HTTPS at `https://nowlive.ro/nvos/`, comment `published` on every card included in that verified run and replace its `merged` label with `published`.
- If any step fails, record the failure and the run directory on the affected cards. Keep their `merged` labels so publication remains pending.

## Completion

Finish when every card is in done with `published`, all other columns are empty, and the verified changelog matches the board. The orchestrator performs the final reconciliation and accounts for any active delegate before closing the sprint.

## Current dispatch

Coordinator takeover on 2026-12-03 (Claude Fable 5.2). The earlier dispatch log is in Git history before this change. Round `r0010` on base `b0004`, driver `2026.11.30.6000`.

Owner decisions on 2026-12-03:
- Live BAR0 ring-register writes are authorized for #197's experiment on one disposable guest, behind the default-off switch.
- c03's retained #388 state was released: F01's archive `tmp/runs/F01/plan8-388-signed-state/` verified (29 of 29 checksums, live overlays matched), then `child reset c03` at ledger seq 4407/4408.
- The two orphaned c03 SHUTDOWN subscribers on Edi (PIDs 41183, 56644) were terminated. The writer-classifier hold on #216, #360 and #370 is void.
- Guest disk state on c01, c02 and c04 need not be archived before a reset. Earlier custody, keeper and controller holds are void. No resource slice is required.

Assignments as of 2026-12-03 (later pass). Shared worker brief: `tmp/runs/COORD/takeover/LANE-BRIEF.md`. Three fixers run, one over the limit of two; the owner was told.

| Role | Slot | Card | Model | Task |
|---|---|---|---|---|
| G01 | c01 | #379 trace build | Terra low | `node:delegated-task:command%3Amcp%3Ae42c3bc0-d827-4b1f-aa02-364c95de2d20%3Adelegate-task%3A9ba8a1de-9296-46c9-a2f7-a1d2e4a61d52` |
| G02 | c02 | #374 Texture1D GetDimensions out-of-range mip vs WARP | Terra low | `node:delegated-task:command%3Amcp%3Ae42c3bc0-d827-4b1f-aa02-364c95de2d20%3Adelegate-task%3A58453a63-d7d5-4146-9c7c-a578d8f85ac6` |
| G03 | c03 | #371 app-window recheck with current compiler | Terra low | `node:delegated-task:command%3Amcp%3Ae42c3bc0-d827-4b1f-aa02-364c95de2d20%3Adelegate-task%3Af398f5f8-aedd-4aa4-97cd-2dc93295c411` |
| G04 | c04 | #29 gate 4b (CreateCommandQueue 0x8007000e) | Terra low | `node:delegated-task:command%3Amcp%3Ae42c3bc0-d827-4b1f-aa02-364c95de2d20%3Adelegate-task%3A1a729f5f-c789-43d4-9d3a-eda7b09c5dae` |
| F393 | none | #393 arm C resume/free session (top priority; runs natively on the first free lane) | Opus 5.5 medium | `node:delegated-task:command%3Amcp%3Ae42c3bc0-d827-4b1f-aa02-364c95de2d20%3Adelegate-task%3A058856de-8252-4336-9c2b-6ebb748ed50e` |
| F264 | none | #264 copy consumer | Opus 5.5 medium | `node:delegated-task:command%3Amcp%3Ae42c3bc0-d827-4b1f-aa02-364c95de2d20%3Adelegate-task%3A440da99f-c5ea-4592-95a7-3f4deabbf761` |
| F175 | none | #175 overlap probe v3 (then c04) | Opus 5.5 medium | `node:delegated-task:command%3Amcp%3Ae42c3bc0-d827-4b1f-aa02-364c95de2d20%3Adelegate-task%3A4c42c8ad-3d7e-4f29-b967-6c0554e0457d` |
| R01 | none | #394 r2 and installed-tool backport review | Sonnet 5.5 high | `node:delegated-task:command%3Amcp%3Ae42c3bc0-d827-4b1f-aa02-364c95de2d20%3Adelegate-task%3A398bc1a1-afbe-4393-acf7-7e87d0933ed2` |

Merged today: #216 (`d2267fc0`), #370 test (`d0eca750`). #90 returned to To do with `needs-prep` (no x64 sample, counter patch does not apply).

Open follow-ups for the coordinator:
- Real review verdicts for the patches held after three incomplete reviews: #280 (`tmp/qualification-queue/plan8-280-hs-ds-lifecycle`), #264 r2 note, #392, #388.
- Board cleanup: stale assignees on In progress cards and `blocked` labels whose cause is gone.
- Seven orphaned local `controller.py ... _keeper` processes (PIDs 149830, 149863, 149864, 156946, 156996, 157041, 311813) from dead F07 and G02 runs hold only fixture locks. Stopping them was denied by the permission system and awaits the owner.
- The predecessors' staged lane diffs are saved as `tmp/runs/COORD/takeover/lane-G0N-staged.patch`.
