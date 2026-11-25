# Plan5 Vulkan sprint

Implement and test every Vulkan function listed in the Plan5 API catalog at windrivers2/nvos/catalog.json. Track each function separately, including aliases, dispatch, prerequisites, and test evidence. Keep missing functionality and native qualification gaps open until verified.

Run four concurrent implementation lanes G01–G04 with GPT-6-Luna low, one independent GPT-6.1-Terra low reviewer, and one serial GPT-6-Luna low merger. Follow AGENTS.md and the shared CPU and memory limits. Use each lane’s assigned Windows VM for authorized native qualification.

Each implementer hands off a binary full-index patch, exact base and tree, SHA-256, reproducible tests, and limitations. Verify the patch in a private index and remove the disposable run after sealing its evidence. Preserve reusable lanes and unrelated edits.

The reviewer checks each exact patch independently. The merger replays it against current source and integrates accepted changes individually. Update the checklist with the established date and time format and publish after each accepted patch to ssh://s.www/var/www/html/nvos, served at https://nowlive.ro/nvos/. Verify the published checksums. Proceed without routine approvals within the authorized scope.
