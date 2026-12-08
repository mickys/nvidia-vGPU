# Goal 3.2 — Vulkan sprint on PLAN6 rounds

Historical sprint record. For current work, follow [the rounds process](AGENTS.md).

Resume the sprint and implement and test every Vulkan function listed in the driver catalog. Use `windrivers2/nvos/catalog.json` to track implementation, test evidence, and blockers.

Run all four lanes concurrently within the shared workspace limits. Continue through the backlog without routine approval pauses. Follow the workspace safeguards for operations that require review.

| Role | Count | Model | Reasoning effort | Access |
|---|---:|---|---|---|
| G01–G04 implementers on c01–c04 | 4 | GPT-6-Luna | low | Inherited |
| Reviewer | 1 | GPT-6.1-Terra | low | Inherited |
| Merger | 1 | GPT-6.1-Terra | low | Inherited |
| Fixer for blocked functions | As needed | GPT-6.2-Sol | low | Full access |

Implementers and fixers follow the same lane and patch handoff rules. Export a verified patch with its base, staged tree, digest, prerequisites, and test evidence. Route each patch through the independent reviewer and then the sole merger. After each accepted patch, update the checklist, publish it to `ssh://s.www/var/www/html/nvos`, and verify it at https://nowlive.ro/nvos/.
