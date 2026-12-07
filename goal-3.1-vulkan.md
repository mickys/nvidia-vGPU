# Goal 3.1: Vulkan sprint on PLAN6 rounds (revised roles)

Historical sprint record. For current work, follow [the rounds process](AGENTS.md).

Set 2026-11-27, replacing the role table of `goal-3-vulkan.md`. Everything else in that file still applies.

## Goal

- Write and test every Vulkan function in the API catalog (`windrivers2/nvos/catalog.json`, 804 `vk*` commands), working the PLAN6 way.
- Do not stop and do not wait for approvals.
- Use all four lanes at the same time, with maximum parallelism.
- Update the checklist at `ssh://s.www/var/www/html/nvos` (served at https://nowlive.ro/nvos/) and publish it after each accepted patch.
- If a function is blocked, start a fixer that removes the blockage. Fixers follow the same rules as the lanes.
- Coding agents always present patches.

## Roles

| Role | Count | Model | Effort | Permission mode |
|---|---|---|---|---|
| Lane implementer (G01–G04 on slots c01–c04) | 4 | Sonnet 5.5 | high | auto |
| Reviewer | 1 | GPT-6.2-Astra | low | full access |
| Merger | 1 | Opus 5.5 | medium | auto |
| Fixer (per blockage) | as needed | GPT-6.2-Sol | low | full access |

## Status (2026-11-28 01:50): dispatch stopped on the owner's instruction

The owner said "stop giving out new work". From that point no new lane, fixer, review or merge task is started. Tasks
already running finish their current work; their results stay in the queue and are not acted on.

- `main` at `74eefe5d`. Checklist (`windrivers2/nvos/catalog.json`, 804 `vk*` commands): Native pass 638, Offline pass 37,
  Blocked 124, Unassessed 5. Many Native passes are verified absence (the command is proven not exposed), and the Offline
  passes are mostly a recording fixture on a mock device.
- Merged since goal 3.1 was set: Win32 surfaces and debug utils (225 rows), the production descriptor-bind regression fix,
  the shader-module chain fix, miniport D16 depth packets, draw-state recording.
- Approved and unmerged: none.
- Waiting for review: `F01-12e` (depth through the public API), `F01-13` (instancing, review in progress), `F06-05`
  (restored stock WDDM tests), the compute stack `F02-14b`, `F02-10g`, `F02-11f`, `F02-15b`, `F02-16`, `F02-17`,
  and `G03-05`, `G03-06`.
- In rework or in progress when dispatch stopped: `G01-06b`, `G01-05c`, `G02-04c` and its restacks, `G03-08b`, `G03-07b`,
  the `G04` rebases, `F03-03d` (swapchain), `F05-06b`/`F05-07b` (Vulkan 1.1 preview), `F02-18` (compute shared memory).
- Open blockers: swapchain and present; compute queue exposure (shared memory); device reports Vulkan 1.0; about 150
  commands for other vendors' hardware, ray tracing and video that this device cannot implement.
- Running log and queue: `tmp/runs/COORD/goal3/STATE.md`, `tmp/qualification-queue/goal3/`.
