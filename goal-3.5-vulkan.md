# Goal 3.5 — Vulkan sprint on PLAN6: offline passes to native

Historical sprint record. For current work, follow [the rounds process](AGENTS.md).

Set 2026-11-28. Priority: turn every Vulkan checklist row that is an Offline pass into a Native pass, then continue
with the remaining PLAN6 Vulkan functions.

- Write and test every Vulkan API function in the PLAN6 scope. Do not stop; no approvals for routine sprint work.
- All four lanes G01–G04 run at the same time (slots vgpu-round-c01..c04), maximum parallelism.
- Lanes: Claude Sonnet 5.5, high effort, auto mode. Coding agents always present tested patches (AGENTS.md handoff).
- One independent reviewer: GPT-6.2 Astra, low effort, full access.
- One merger: Claude Opus 5.5, medium effort, auto mode.
- Blocked function: start a fixer, GPT-6.2 Sol, low effort, full access; fixers follow the lane rules.
- After each accepted patch update the NVOS checklist (catalog rows, `index.html` changelog list, `Changelog.md`,
  `evidence.html`) and publish to `ssh://s.www/var/www/html/nvos`; verify https://nowlive.ro/nvos/.

Follow the workspace layout, resource limits and safeguards in AGENTS.md.
