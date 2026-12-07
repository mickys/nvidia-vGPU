# Goal 3.4 — Vulkan sprint on PLAN6

Historical sprint record. For current work, follow [the rounds process](AGENTS.md).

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

## Native qualification of the integrated driver (2026-11-28)

The public-loader trial on `vgpu-round-c04` passed at commit `9a579e49`
with trial driver 2026.11.28.10754. All five runners exited 0: the compute
runner (seven scenes), the mixed runner in both orders, indirect draw
(20 groups, 187 submissions, 168 images) and pipeline introspection
(11 groups, 121,426 checks). The base control passed on 2026.11.27.357 and
c04 was restored afterwards.

The first trial at `4ea2e7f1` failed. Reaching the pass took:

- `f84d4d05`: the mixed runner accepts the transfer and blit format bits, and
  the compute runner's all-axes-at-limit scene became `64,64,64`. A real
  65535³ grid cannot finish; each axis is still tested alone at 65535.
- `9a579e49`: the launch QMD invalidates the shader constant cache. Without
  it, a compute launch that directly followed another with a different
  storage view wrote through the previous view.
- Trial media now carries a shader compiler built from the trial commit.

Both commits went directly to `main` at the owner's request, without the lane,
review and merge route. Still open: a dispatch that times out on the host
leaves the adapter unusable until reboot. Not covered: fixture-only resolve
and native D16 upload and readback. The NVOS changelog and evidence page
record this result, and 14 checklist rows rose from offline to native pass
(`ad289370`, published and verified): the eight indirect, count and multi-draw
commands and the six pipeline-introspection queries.
