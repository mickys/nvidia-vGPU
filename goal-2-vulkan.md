# Plan5 Vulkan sprint

Implement and test every Vulkan function listed in the Plan5 API catalog at windrivers2/nvos/catalog.json. Track each function separately, including aliases, dispatch, prerequisites, and test evidence. Keep missing functionality and native qualification gaps open until verified.

Run four concurrent implementation lanes G01–G04 with GPT-6-Luna low, one independent GPT-6.1-Terra low reviewer, and one serial GPT-6-Luna low merger. Assign a GPT-6.1-Terra low fixer when a function is blocked. Fixers take over an available lane and follow the same patch, test, and handoff rules as implementers. Follow AGENTS.md and the shared 50% CPU and memory limits across all project jobs. Use Windows guests for native qualification when the exact guest operation has been reviewed.

Each implementer hands off a binary full-index patch, exact base and tree, SHA-256, reproducible tests, and limitations. Verify the patch in a private index and remove the disposable run after sealing its evidence. Preserve reusable lanes and unrelated edits.

The reviewer checks each exact patch independently. The merger replays it against current source and integrates accepted changes individually. Update the checklist with the established date and time format and publish after each accepted patch to ssh://s.www/var/www/html/nvos, served at https://nowlive.ro/nvos/. Verify the published checksums. Proceed without routine approvals within the authorized scope.
