# Active goal

Write and test every single function detailed in each API of PLAN5. Continue until the full goal is implemented and verified. Do not substitute partial API coverage for completion.

## Four simultaneous lanes

- Two coding lanes: GPT-6-Luna, low reasoning effort. Keep coding agents present and producing patches.
- One independent reviewer: GPT-6-Sol, low reasoning effort.
- One sole merger: GPT-6-Luna, low reasoning effort. Only the merger writes integration commits.
- Use all four lanes concurrently with maximum parallelism inside the shared 50% CPU and memory limits.

## Handoff and cleanup

Coding agents present verified binary full-index patches with full base, staged tree ID, SHA-256, prerequisites, reproducible test commands/results, limitations and compact evidence. Review exact digests independently before integration. Rerun relevant checks on current source before committing each accepted patch.

Remove each agent’s disposable run directory after its handoff and evidence are safely queued. Preserve reusable lane checkouts and unrelated staged or unstaged work. Keep generated output, caches, private Wine changes, logs and evidence under tmp; observe the 10 GiB per-run cap and 100 GiB free-space floor. Follow workspace AGENTS.md.

## Checklist and publication

Update the checklist, catalog, evidence and visible changelog after every accepted patch. Publish each accepted-patch update to ssh://s.www/var/www/html/nvos, served at https://nowlive.ro/nvos/. Verify the deployed files and public HTTPS checksums. Keep incomplete functionality, offline tests and native qualification distinct.

Proceed under the user’s standing authorization without routine approval requests. Mandatory sandbox or automatic approval review restrictions still apply; report any specific blocked action while continuing unaffected work.

## Exact user request

> Write and test every single function detailed in each api of plan5 do not stop, no approvals, use all 4 lanes at the same time, agents gpt-6-luna low, maximum parallelism, 1 reviewer - gpt-6-sol / 1 - gpt-6-luna merger, coding agents always present patches and then remove their workdirs so we don't pollute the filesystem with crap, update our checklist ssh://s.www/var/www/html/nvos https://nowlive.ro/nvos/ and publish it after each accepted patch

> save goal to goal.md
