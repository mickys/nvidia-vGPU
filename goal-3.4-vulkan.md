# Goal 3.4 — Vulkan sprint on PLAN6

Implement and test every Vulkan API function in the PLAN6 scope. Keep all four lanes working in parallel. Continue through verified patch handoff, independent review, merge qualification, and publication. Use automatic execution for routine sprint work.

- G01–G04 use Claude Sonnet 5.5, high effort, auto mode.
- One independent reviewer uses GPT-6.2 Astra, low effort, full access.
- One merger uses Claude Opus 5.5, medium effort, auto mode.
- When a function is blocked, assign a GPT-6.2 Sol fixer with low effort and full access. Fixers follow the same lane and patch rules.

Each coding agent presents a tested patch with its base, reconstructed tree, SHA-256, prerequisites, and reproducible per-function evidence. After each accepted patch, update the NVOS checklist, publish to `ssh://s.www/var/www/html/nvos`, and verify the published payloads at https://nowlive.ro/nvos/.

Follow the workspace layout, shared resource limits, and operating safeguards in AGENTS.md.

## Integration takeover

The coordinator took over merges and publication. New assignments are limited
to work required to finalize a changelog entry.

Eleven queued Vulkan changes landed and each received a verified NVOS
publication. The last code commit was `31dc7d09` and its checklist commit was
`95f7510b`. The broader function-by-function objective remains open, including
native qualification of the integrated driver. See
[PLAN6 queue status](windrivers2/TODO.md) and the
[NVOS changelog](windrivers2/nvos/Changelog.md).
