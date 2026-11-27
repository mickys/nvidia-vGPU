# Goal 3.1: Vulkan sprint on PLAN6 rounds (revised roles)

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
