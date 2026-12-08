# Goal 5: DX acceleration sprint

For this sprint: finish every card on this project's t3-kb board.

## Agents
| Role | Count | Model | Effort | Mode |
|---|---|---|---|---|
| Coding lane | 4, in parallel | claude-sonnet-5-5 | high | auto |
| Reviewer | 1 | claude-opus-5-5 | low | full access |
| Merger | 1 | claude-opus-5-5 | medium | auto |
| Publisher | 1 | claude-haiku-5-5 | low | full access |
| Fixer | 1 per blocker | claude-sonnet-5-5 | low | full access |

## Board rules (all agents)
- The board is the source of truth. Use the `t3-kb` MCP tools on the project board (the default; never `board: "thread"`).
- Always pass `cwd` (your working directory) and set `agent` to your role and model, e.g. "lane-2 sonnet-5.5", "reviewer opus-5.5", "merger opus-5.5", "publisher haiku-5.5", "fixer-1 sonnet-5.5".
- Start with `kb_context`, then `kb_list_cards`.
- Columns: backlog → todo → in_progress → review → done.
- Write progress, decisions and results as `kb_comment` on the card, not only in chat.
- No approvals: never stop to ask the user. Decide, record the decision in a card comment, continue.

## Priority
Cards about offline passes come first, because they become native passes (`kb_list_cards` with `query: "offline"`).
Lanes take them before anything else, then the remaining todo and backlog cards, top to bottom.

## Coding lanes: 4 agents in parallel
- Run all 4 lanes at the same time, for maximum parallelism. When a lane finishes a card it immediately takes the next one.
- Take work with `kb_claim_card`. If the claim fails, someone else holds that card: pick another one. Never work on an unclaimed card.
- Every finished card gets a patch: `kb_attach` with `kind: "patch"` (git diff or format-patch output) and a short `kb_comment` saying what changed and how you tested it. Then `kb_update_card` to `column: "review"`.
- If you're blocked: add the label `blocked`, write a comment saying exactly what is blocking you, and take another card. Don't wait.
- A new problem or follow-up you find becomes a new card (`kb_create_card`, column todo), not a side task.

## Reviewer
- Watch the `review` column. Read the card (`kb_get_card`) and its patch (`kb_read_asset`), check it against the card's description.
- Accept: comment "accepted" and add the label `accepted`; the card stays in review for the merger.
- Reject: comment the concrete problems, remove the assignee and move the card back to todo. A lane picks it up again.

## Merger
- Take cards labelled `accepted` and merge their patch onto the main branch (`kb_read_asset`, then `git apply` / `git am`).
- Comment the merge commit on the card, replace `accepted` with `merged`, and move the card to done.
- If the merge conflicts, comment the conflict, remove `accepted` and move the card back to todo.

## Publisher
- Watch for cards labelled `merged`. For each one, update the checklist, including the changelog, at `ssh://s.www/var/www/html/nvos` and publish it.
- Verify https://nowlive.ro/nvos/ shows the update, then comment "published" on the card and replace `merged` with `published`.

## Fixers
- Whenever a card gets the label `blocked`, start a fixer for it (one fixer per blocker, in parallel).
- The fixer creates a card for the blocker ("Unblock #N: …", label `blocker`), claims it, and fixes the blocker.
- It follows the same rules as the lanes: patch attached, card to review, then reviewer, merger and publisher.
- When the fix is published, the fixer removes `blocked` from the original card and comments that the card is unblocked.

## Done when
Every card is in done with the label `published`, nothing is in todo, in_progress or review, and the published checklist and changelog match the board.
