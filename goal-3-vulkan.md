# Goal 3: Vulkan sprint on PLAN6 rounds

Historical sprint record. For current work, follow [the rounds process](AGENTS.md).

Set 2026-11-27.

## Goal

- Write and test every Vulkan function in the API catalog (`windrivers2/nvos/catalog.json`, 804 `vk*` commands), working the PLAN6 way: disposable children on `edi` managed by `vgpu-rounds`.
- Do not stop and do not wait for approvals.
- Use all four lanes at the same time, with maximum parallelism.
- Update the checklist at `ssh://s.www/var/www/html/nvos` (served at https://nowlive.ro/nvos/) and publish it after each accepted patch.
- If a function is blocked, start a fixer that removes the blockage. Fixers follow the same rules as the lanes.

## Roles

| Role | Count | Model | Effort |
|---|---|---|---|
| Lane implementer (G01–G04 on slots c01–c04) | 4 | Sonnet 5.5 | high |
| Reviewer | 1 | GPT-6.2-Astra | low |
| Merger | 1 | Opus 5.5 | medium |
| Fixer (per blockage) | as needed | GPT-6.2-Sol | low |

## Rules

- Coding agents always present patches: binary full-index patch, exact base and staged tree, SHA-256, reproducible tests, limitations (workspace `AGENTS.md`, "Lane checkout and patch handoff").
- The reviewer checks each exact patch independently. The merger replays accepted patches one at a time on current `src` HEAD, reruns the checks and commits.
- After each accepted patch the merger updates the catalog row(s) and changelog, rebuilds the checklist, publishes it and verifies the published checksums.
- Each function is tracked separately. A row moves to a passing status only with evidence of its class (offline fixture, or native on a round child); gaps stay open.
- Native tests run on the lane's own slot only, always from a cold boot.

## Status (2026-11-27 20:50)

Checklist (`windrivers2/nvos/catalog.json`, 804 `vk*` commands): Native pass 402, Offline pass 4, Blocked 175, Unassessed 223. About half of the Native passes are verified absence (the command is proven not exposed), not implementations.

- Merged: graphics queue on a capable miniport (triangle, indexed draws, ordered color attachments, uniform buffers, push constants), the Vulkan compute queue behind its default-off switch (one pinned shader, 1x1x1 dispatch), scheduler stall recovery, device memory and buffer copies, images, samplers and views, events and query pools, the SPIR-V compiler resource stack, the registry-driven sweep of unsupported commands (242 names), trial-package tooling.
- Open blockers and owners: wider compute dispatch and general compute shaders (F02, rejected once, rework pending); swapchain and present (F03); copy shapes on the released miniport (F04); device reports Vulkan 1.0, so core 1.1+ names stay blocked (F05, preview queued; multiview and layered attachments missing); depth, instancing, raster state (F01, G01).
- Operational blocker: since about 20:10 new fixer sessions cannot write to the workspace (session runtime mode `auto`); fixer work is paused until access is restored.
- Not reachable on this device: about 150 commands for other vendors' hardware, ray tracing and video decode/encode. They can only be recorded as verified absent.
- Queue, reviews and per-command inventory: `tmp/qualification-queue/goal3/` and `tmp/runs/COORD/goal3/` (`STATE.md`, `inventory-all.md`).
