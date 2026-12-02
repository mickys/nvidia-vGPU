
## Standing Edi authorization

For Plan 8, the owner authorizes the orchestrator and its lane workers to perform routine Edi host, resource-control, and disposable vGPU guest operations required by their assigned cards without asking again. Keep combined project CPU and memory use at or below 85% of each machine and preserve unrelated workloads. Assign one owner for shared host changes and one writer per guest. Use managed round operations, bound workloads, verify host health and effective placement, and stop on a new NVIDIA Xid, host instability, or uncertain guest state. Preserve retained evidence. Seek clarification before operations outside this scope or destructive actions that could affect unrelated data or systems. This standing authorization overrides the older 50% and per-operation Edi review language in AGENTS.md for this sprint.

## Roles

| Role | Count | Model | Reasoning | Mode |
|---|---:|---|---|---|
| Orchestrator | 1 | GPT-SOL-6.2 (`gpt-6.2-sol`) | low | auto |
| Native lane workers | 4 | GPT-6.1-Terra (`gpt-6.1-terra`) | low | auto |
| Reviewers | 2 | GPT-Luna (`gpt-6-luna`) | medium | auto |
| Merger | 1 | GPT-Luna (`gpt-6-luna`) | medium | auto |
| Publisher | 1 | GPT-Luna (`gpt-6-luna`) | medium | auto |
| Fixers | 2 | GPT-SOL-6.2 (`gpt-6.2-sol`) | low | auto |

The orchestrator owns triage and dispatch. Run up to four lane workers, two reviewers, one merger, one publisher, and two fixers concurrently as work becomes available. Fixers are separate from the four lanes.

## Board rules

- Use the `t3-kb` project board. Start with `kb_context`, then `kb_list_cards`. Use the `t3-kb` shell command when MCP is unavailable.
- Set `cwd` to your working directory and `agent` to your role and actual model on each write.
- Use backlog → todo → in_progress → review → done. Record progress, decisions, test results, and blockers on the card.
- Use `kb_claim_card` before starting implementation. If the claim fails, take another eligible card.
- Make routine decisions autonomously and follow applicable permission requirements.

## Orchestrator

- At startup, check available providers, models, and settings with `orchestrator_capabilities`. Triage the backlog, split oversized cards, and move ready work to todo. Start all four lanes in the initial dispatch if four eligible cards and their assigned machines are available.
- Track each active delegate by role, task ID, card number, and assigned machine where applicable. Keep the current assignments and any reason a slot is idle in the sprint file so dispatch can resume after an interruption.
- After every delegate event, reconcile the affected cards and run a dispatch check across every role. Fill idle worker lanes from todo, send review-ready patches to free reviewers, send accepted patches to the merger, send merged cards to the publisher, and assign unowned blockers to free fixers. Use a fresh `delegate_task` for every review or re-check.
- A slot may stay idle when its queue has no eligible work, a required machine or dependency is unavailable, or dispatch fails. Record the specific reason and reconsider it on the next dispatch check. If a delegate fails to start, check whether a task was created before retrying. Report unavailable models or limits and keep the affected work queued.
- Follow the next action returned by running delegates. Before waiting, confirm that each ready card has an owner, is queued behind a fully occupied role, or has a recorded reason it cannot start. Use delegate events to resume dispatch.
- If work remains with no active delegates and no eligible dispatch, reconcile the board once more. Address any recoverable blocker, then report any remaining blocker with its card number and the dependency needed to resume.

## Native lanes

- Lane 1 uses c1, lane 2 uses c2, lane 3 uses c3, and lane 4 uses c4. Each lane uses its assigned machine.
- Take eligible cards from todo in board order. Attach the finished patch with `kb_attach` using `kind: "patch"`. Comment on what changed and record the test result from the assigned machine before moving the card to review.
- If blocked, add `blocked`, document the exact blocker, and return control to the orchestrator so it can dispatch the lane again.
- Create a backlog card for newly discovered follow-up work.

## Reviewers

- Assign each card to one reviewer by default. Review distinct cards in parallel when both reviewers are free.
- Read the card and attached patch. Check the patch against the acceptance criteria and verify the native test result.
- On acceptance, comment `accepted`, add the `accepted` label, and leave the card in review for the merger.
- On rejection, comment with the specific findings, clear the assignee, and return the card to todo. After a second rejection, add `hard` and have the orchestrator decide whether the card needs to be split or assigned to a fixer.

## Merger

- Apply accepted patches to `main` one at a time using `git apply` or `git am` as appropriate.
- Record the merge commit on the card, replace `accepted` with `merged`, and move the card to done.
- On conflict, record the conflict, remove `accepted`, clear the assignee, and return the card to todo.

## Fixers

- Run up to two fixers at a time, with one owner per blocker. Queue additional blockers.
- Create or reuse a linked `Unblock #N` card and claim it. Record the diagnosis and send any patch through the same review, merge, and publication process. If the fix needs native testing, coordinate access through the orchestrator so the lane and fixer do not use the same machine concurrently.
- After the fix is published, remove `blocked` from the original card, comment with the resolution, and return the original card to todo if it still needs implementation.

## Publisher

- For each merged card, update `windrivers2/nvos/Changelog.md` and the changelog list in `windrivers2/nvos/index.html`. Include the card number, merge commit, outcome, and whether the evidence is offline or native. Commit both files.
- From the repository root, set `$run` to a new private directory under `~/.t3/worktrees/vgpu-drivers/tmp/runs/publisher/`. Run:

  `systemd-run --scope --quiet --slice=vgpuwork.slice windrivers2/tools/publish_nvos.sh --work "$run" --dry-run --keep-old`

- If the dry run passes, publish to `s.www:/var/www/html/nvos/` using the same directory:

  `systemd-run --scope --quiet --slice=vgpuwork.slice windrivers2/tools/publish_nvos.sh --work "$run" --keep-old`

- Once `$run/PUBLICATION.json` confirms all six files match over HTTPS at `https://nowlive.ro/nvos/`, comment `published` on every card included in that verified run and replace its `merged` label with `published`.
- If any step fails, record the failure and the run directory on the affected cards. Keep their `merged` labels so publication remains pending.

## Completion

Finish when every card is in done with `published`, all other columns are empty, and the verified changelog matches the board. The orchestrator performs the final reconciliation and accounts for any active delegate before closing the sprint.

## Current dispatch

Round `r0010` uses base `b0004` and driver `2026.11.30.6000`. The host audit passed and all children started shut off.

- G01 / c01, card #376, GPT-6.1-Terra low, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Af6780d4f-bacf-4cf9-9d1a-bc3703622406`.
- G02 / c02, card #372, GPT-6.1-Terra low, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Af73f79c0-57f5-4105-8347-383f07933c12`.
- G03 / c03, card #353, GPT-6.1-Terra low, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Aaf4aeaf0-f486-4a40-98e3-936a1bc37293`.
- G04 / c04, card #366, GPT-6.1-Terra low, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A1e39fcc8-ea73-4281-8515-8a156c60b58b`.

Review and merger have no submitted patch in Review. Publication has no newly merged Done handoff. Fixer dispatch awaits current-round lane blocker reports.


- Fixer, card #382, GPT-6.2-Sol low, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A669b297c-96e2-4f8f-a099-43a1ba0f9996`. Signed compiler media for #366/#360. A second fixer remains available pending a distinct actionable lane blocker.
 
The initial four lane preflights returned. G01 #376 needs a HAL-enabled trial decision. G02 #372 needs a qualified fresh-child procedure and alert/admission evidence. G03 #353 needs a qualified fresh-child procedure even for WARP-only, with #360 and #382 gating the vGPU comparison. G04 #366 needs #382's verified signed trial media. #197 requires separate authorization for BAR0 writes.

- G04 / c04 now checks #386's default-driver D3D10.x query scope, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A6a7a14f7-9ebc-44bc-8d93-c2ea6f45b5d5`.
- Second fixer, card #360, GPT-6.2-Sol low, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A4e2c4896-bdde-4e14-a61f-cae5d2044045`. Current-main offline qualification and miniport Render validation for the #353 dependency.

Edi admission check for r0010: audit clean, 240 GiB free under /mnt/vgpu, 32 CPUs, 131815768 KiB MemTotal. Edi has no loaded/configured vgpuwork.slice enforcement; CPUQuota and MemoryMax report infinity. c04 domain has 4 vCPUs and 8 GiB with no resource partition. Admission needs a verified aggregate CPU/RAM bound covering the guest and related jobs before the first start. G04 is checking the standard manager path for #386.
- Reviewer R76, #386 c04 admission and execution procedure, GPT-Luna medium, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A5cd8887b-a6b8-4eb4-b6bc-f7000415c360`. G04's preflight complete, guest run pending exact transport and enforceable Edi resource plan.
- R76 returned without inspecting the handoffs. R77 #386 c04 admission/transport recheck, GPT-Luna medium, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A07839759-dda3-4534-8e7b-a2777e1a894d`, received exact evidence paths.
- #382 fixer produced signed trials 1366 and 1360 and submitted Review. Reviewer R78, GPT-Luna medium, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A0eb2fa99-ca12-45a1-bcdb-adc37c366153`, checks the sealed media and qualification scope.
- R77 confirmed c04 admission is still blocked. Edi's nested machine-vgpuwork.slice is inactive, unlimited and has no fragment. The existing merged placement tool's r0009 approval pins require replacement with verified r0010 identity and separately reviewed host provisioning.
- F13 admission fixer, #386/#366, GPT-6.2-Sol low, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Af5a78c9f-87cb-410d-9cb5-3b4dbfeca0c8`. Build the exact r0010/c04 host provisioning and rollback packet offline, with existing placement tool.

Current native lane and review dispatch (supersedes earlier preflights):
- G01 #376 HAL trial preparation / c01, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Aefffba27-122e-476b-8041-5957b1efc6fa`.
- G02 #372 fresh-child procedure / c02, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Aaac59df9-a8e3-40ad-ab4b-5b13d8a242e4`.
- G03 #353 WARP-only guest procedure / c03, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Ae691dccb-80fa-4746-a09f-14f6c0d1c62d`.
- G04 #366 trial 1366 execution preparation / c04, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A94b1d63c-2a54-46ec-ba9c-a9e28fa81867`.
- R79 #382 verify signed ISO bytes, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A40123eea-5886-4083-8ab1-b59bfb7b8327`.
- R78/R78b stopped without independently verifying the ISO bytes. R79 owns that verdict. Second reviewer has no second ready patch. Merger and publisher are waiting for an accepted patch or merged unpublished card.
- Review redispatch: #360 reviewer node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Af7f291c3-8b9f-4ad7-9af1-d5f7a9af20b3; #382 reviewer node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A696706e2-bdd8-4f87-b5b7-887f21ddec57. #360 uses board assets; #382 uses the retained absolute ISO reader.
- F13 sealed the c04 placement packet and passed schema and offline transaction checks. Launcher follow-up task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Ad69f41f5-d194-44c6-9954-84efa1b763fb` addresses remaining capped TPM/helper placement and common-lock dispatch for #386/#366. No guest start pending exact approval.
- #360 indexed item offline verdict passed, native gates remain. #382 ISO manifests verified by R71; signature-only follow-up task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A7e815eb3-087d-4d56-ac9b-059e5856ec64` handles remaining offline review proof.
- X01 is reconciling accepted evidence-only #382 for publication. F01 second fixer, #360/#353, GPT-6.2-Sol low, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A16edbf61-5a70-4553-82f9-37d4cf8caa0a`, owns the current-main signed trial seal.
- X01 moved #382 to Done as evidence-only, publication pending. Publisher task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A524d100a-2e86-483c-af79-33bce67ffa83` prepares the NVOS entry and verified handoff.
- Publisher re-dispatch for #382, task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A2114b36e-5c37-4a98-b229-e406246bbd87`. Exact wording, retained evidence, and read-only checkout patch workflow supplied; unrelated staged R03 and untracked src files do not affect it.
- #382 evidence-only publisher `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A272d7923-63b2-4e00-98e2-29cc63ce1d24` supersedes the earlier attempt. No driver merge commit exists for the trial artifacts.
- R71 c04 placement packet review `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Ad35ceedd-9b3f-44d0-876b-6f59e6f8373e` runs independently of the launcher implementation.
- F13 launcher packet sealed, 42 offline tests passed. R72 task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A834d6efe-0cef-4fd5-b872-24bf74469158` independently reviews launcher and reconciles guest allocation versus slice cap figures before exact host review.
- #382 publisher task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A4b18c0dd-9069-4bcc-8637-6cbd465228d9` resolves the active Git root in its environment before preparing the evidence-only patch.
- Trial 2360 sealed for #360/#353, including exact cube compiler smoke. R71 media review `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A888b5b46-d648-434f-9fd3-23f136eb68d7`.
- R72 launcher review `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Ae58a7963-e5ed-42b1-bc86-f9110d0d148d` uses bounded file reads. Publisher `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Ae360832a-37d8-473d-b155-d6af4aced3c4` uses checked-out NVOS copies to avoid prior git-show failure.
- #382 publication patch passed apply check. Sole X01 integration task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A79a394d3-c866-464d-873a-13f2d1528799` before NVOS dry run.

Native dispatch under standing Edi authorization:
- G01 task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A8f27ec33-5cb7-4f9d-9bbd-f920cd64fd10`.
- G02 task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Ad615957e-732c-488e-b2cf-19e1376d7c0f`.
- G03 task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Aedb89cea-bb80-4a29-a3b3-63c8c6fe8c94`.
- G04 task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A2cae1339-f2ac-4b17-98fa-7ee9a584b187`.
- #382 committed at 44425d95. Publisher dry-run task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A3a2afb60-93d1-4638-b538-e121ff572cfb`.
- Initial native execution delegates returned. G04 sole Edi write window and #386 provisioning task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Abeb56067-f4ac-4b7e-aea8-09f8022a636f`. G01/G02/G03 remain out of Edi writes; c02 custody fixer read-only.
- #382 dry run passed and live baseline equals parent. Publisher live verification task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A66caa40a-9e38-41e1-91ac-c235bd13d7b8`.
- #372 c02 keeper PID 311813/start 24763912 still holds inode 57291343; custody fixer task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A652fe7f7-625e-4caf-9234-c9f453223529` owns recovery. c02 native work remains held for that live lock.
- #386 second managed c04 boot passed four 10.x queries, Code 0/6000 and clean stop. Matrix reviewer task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Ac9fbfdb7-e80d-4abf-9c87-437617044401`. G04 next #366 trial 1366 task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Afeba4a0b-3a03-4e7b-806f-b081adb77e03`.
- #372 overlap captured but original verifier truncated the full 51,982-row history at 4 MiB. Offline continuation verifier fixer task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A23f42d55-8474-440e-a1b9-82cb1e13a4ad`; custody unchanged.

Native dispatch after first successful boots:
- G03 / c03 #353, WARP oracle verified 384/384 with clean stop. Trial 2360 native compare task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A7e82b147-021f-44df-8886-abf8d7ff8914`.
- G01 / c01 #376 and G04 / c04 #366 await bounded trial transport and stop logic. Shared runner fixer task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A19f73a2f-6afc-453b-9583-e2eca2bba752`.
- #386 four 10.x queries complete. R72 matrix review task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A1cf94b84-fa28-40e9-925f-7d2539d49d1e` parses numeric CSV rows against pinned TSVs.
- #382 Done and published with all six HTTPS hashes verified. #389 tracks the early self-shutdown and second-start evidence.

## Current execution checkpoint

- r0010 remains on b0004. #382 and #389 are Done and published with six live hashes each. #390 is the accepted indexed cube integration split from #360, which is back in To do for its remaining scope.
- G03's trial 2360 c03 comparison matched 384 WARP/vGPU pixels and stopped cleanly. The Xid follower gap was backfilled, and the detached ISO was relocated and preserved. Audit clean. G03's next #386 A2C media/probe build task is `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A7341b539-3c32-4304-8802-fa745da3ffef`.
- G04 #366 Python 3.9 retry task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Afebe724c-2649-4f07-93d3-e69248e8c0c8` owns the shared corrected runner. G01 #376 verified media and preflight; waits for the corrected bundle and exclusive runner lock.
- #372 c02 keeper still owns custody. Witness rehearsal task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3Ac1e9a351-6fe0-4b59-abdc-b3b2243c1a1e` is read-only toward keeper and Edi state.
- #390 qualification fixer task `node:delegated-task:command%3Amcp%3Acced5a11-5331-4667-9a36-d2c5ee32f03c%3Adelegate-task%3A92c6f9e1-d8cc-4c45-bb10-fd54846cce6b` prepares executable current-main checks for the sole merger. #386 format mapping remains incomplete after reviewer attempts. No unpublished merge is queued.
