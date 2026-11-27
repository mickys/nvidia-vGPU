# Goal 3: Vulkan sprint on PLAN6 rounds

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
- Native tests run on the lane's own slot only, always from a cold boot (`PLAN6.md`).
