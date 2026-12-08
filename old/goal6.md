for this sprint: finish every card on this project's t3-kb board. Save this goal to goal-5-dxaccel.md first.

## Agents
| Role | Count | Model | Settings |
|---|---|---|---|
| Triage | 1 | GLM 5.3 | auto |
| Native lane 1, 2 (online) | 2 | claude-sonnet-5-5 | effort high, auto |
| Native lane 3, 4 (online) | 2 | Kimi K3 | thinking high, auto |
| Offline lane 5, 6 | 2 | claude-haiku-5-5 | effort high, auto |
| Offline lane 7, 8 | 2 | Kimi K2.7 Code Highspeed | thinking high, auto |
| Native reviewer | 1 | claude-opus-5-5 | effort low, full access |
| Offline reviewer | 1 | Kimi K3.1 Pro | thinking max, auto |
| Merger | 1 | claude-opus-5-5 | effort medium, auto |
| Publisher | 1 | GLM 5.3 Flash | auto |
| Fixer | 1 per blocker | Kimi K3.1 Pro | thinking max, auto |

Run all 8 lanes at the same time, for maximum parallelism. If a provider hits its usage limit, that role continues on GLM 5.3 instead of stopping.

## Board rules (all agents)
- The board is the source of truth. Use the `t3-kb` MCP tools on the project board (the default; never `board: "thread"`).
- GLM agents have no MCP tools: run the same tools as the shell command `t3-kb` from your working directory, e.g. `t3-kb kb_list_cards column=todo`. `t3-kb tools` lists every tool and its arguments.
- Always pass `cwd` (your working directory) and set `agent` to your role and model, e.g. "native-2 sonnet-5.5", "offline-7 kimi-k2.7", "reviewer-native opus-5.5", "merger opus-5.5", "publisher glm-5.3-flash", "fixer-1 kimi-k3.1-pro".
- Start with `kb_context`, then `kb_list_cards`.
- Columns: backlog → todo → in_progress → review → done.
- Write progress, decisions and results as `kb_comment` on the card, not only in chat.
- No approvals: never stop to ask the user. Decide, record the decision in a card comment, continue.

## Triage
- Runs first, then again whenever a new card appears.
- Label every card `offline` or `native`. Add `hard` to cards that need a strong model. Split a card that is too big into smaller cards.
- Move labelled cards from backlog to todo, offline-pass cards at the top.

## Priority
Offline passes come first, because each one becomes a native pass. Lanes take cards from todo top to bottom.

## Lanes (all 8)
- Take work with `kb_claim_card`. If the claim fails, someone else holds that card: pick another one. Never work on an unclaimed card.
- Offline lanes claim only `offline` cards. Native lanes claim only `native` cards. `hard` cards go only to Sonnet and K3 lanes.
- When you finish a card, take the next one immediately.
- Every finished card gets a patch: `kb_attach` with `kind: "patch"` (git diff or format-patch output) and a `kb_comment` saying what changed and how you tested it. Then `kb_update_card` to `column: "review"`.
- If you're blocked: add the label `blocked`, comment exactly what is blocking you, and take another card. Don't wait.
- A new problem or follow-up becomes a new card (`kb_create_card`, column backlog, so triage labels it), not a side task.

## Native lanes: testing
- Each native lane has its own machine and never uses another: lane 1 → c1, lane 2 → c2, lane 3 → c3, lane 4 → c4.
- A native patch can't go to review without the test result from its machine in a card comment.

## Reviewers
- Native reviewer takes `native` cards in the review column; offline reviewer takes `offline` cards.
- Read the card (`kb_get_card`) and its patch (`kb_read_asset`), and check it against the card's description. For native cards, check the test result from c1-c4 is there.
- Accept: comment "accepted" and add the label `accepted`. The card stays in review for the merger.
- Reject: comment the concrete problems, remove the assignee and move the card back to todo.
- Second rejection of the same card: also add `hard`, so a Sonnet or K3 lane takes it.

## Merger
- Take cards labelled `accepted` and merge their patch onto the main branch (`kb_read_asset`, then `git apply` / `git am`).
- Comment the merge commit on the card, replace `accepted` with `merged`, and move the card to done.
- For a merged `offline` card, create the follow-up card that turns that pass into a native pass (label `native`, column todo, top of the column, linking the original card number).
- If the merge conflicts, comment the conflict, remove `accepted` and move the card back to todo.

## Publisher
- Watch for cards labelled `merged`. For each one, update the checklist, including the changelog, at `ssh://s.www/var/www/html/nvos` and publish it.
- Verify https://nowlive.ro/nvos/ shows the update, then comment "published" on the card and replace `merged` with `published`.

## Fixers
- Whenever a card gets the label `blocked`, start a fixer for it (one fixer per blocker, in parallel).
- The fixer creates a card for the blocker ("Unblock #N: …", label `blocker` plus `offline` or `native`), claims it, and fixes the blocker.
- It follows the same rules as the lanes: patch attached, card to review, then reviewer, merger and publisher.
- When the fix is published, the fixer removes `blocked` from the original card and comments that it is unblocked.

## Done when
Every card is in done with the label `published`, nothing is in backlog, todo, in_progress or review, and the published checklist and changelog match the board.
