
## Agents

| Role | Count | Model | Reasoning / thinking | Mode |
|---|---:|---|---|---|
| Triage | 1 | Codex gpt-6-luna | low | auto |
| Native lanes 1–4 | 4 | Codex gpt-6-luna | low | auto |
| Offline lane 5 | 1 | Kimi K3.1 Pro | thinking low | auto |
| Native reviewer | 1 | Codex gpt-6-luna | low | auto |
| Offline reviewer | 1 | Codex gpt-6-luna | low | auto |
| Merger | 1 | Codex gpt-6-luna | low | auto |
| Publisher | 1 | Codex gpt-6-luna | low | auto |
| Fixer | 1 per blocker | Codex gpt-6-luna | medium | auto |

Run all five lanes in parallel. Use Codex gpt-6-luna at low reasoning for the coordinator and any other role.

## Difficult work

- Start every native card with gpt-6-luna at low reasoning.
- If a lane determines that a card is very hard, consider gpt-6.1-terra at low reasoning for that card. Record the reason on the card.
- If gpt-6.1-terra fails to make progress, escalate that card to gpt-6.2-sol at low reasoning. Record what was tried and why it needs escalation.
- Keep the Kimi offline lane at K3.1 Pro, thinking low, mode auto.
- If a model is unavailable or reaches its usage limit, leave its affected work queued and report the limit.

## Board rules for all agents

- The board is the source of truth. Use the `t3-kb` MCP tools on the project board, which is the default.
- If MCP tools are unavailable, run the same tools as the shell command `t3-kb` from your working directory. For example, run `t3-kb kb_list_cards column=todo`. Run `t3-kb tools` to list the tools and their arguments.
- Always pass `cwd` as your working directory and set `agent` to your role and model, for example `native-1 gpt-6-luna`, `offline-5 kimi-k3.1-pro`, `reviewer-native gpt-6-luna`, `merger gpt-6-luna`, or `fixer-1 gpt-6-luna`.
- Start with `kb_context`, then `kb_list_cards`.
- Columns are backlog → todo → in_progress → review → done.
- Write progress, decisions and results as `kb_comment` on the card.
- Make routine decisions autonomously, record them in a card comment, and continue. Follow any applicable permission requirements.

## Triage

- Run first, then again whenever a new card appears.
- Label every card `offline` or `native`. Add `hard` to cards that need escalation under the difficult-work rules.
- Split a card that is too big into smaller cards.
- Move labelled cards from backlog to todo, with offline cards at the top.

## Priority

Prioritize offline passes so their native follow-ups can start promptly. Lanes take eligible cards from todo, top to bottom.

## Lanes

- Take work with `kb_claim_card`. If the claim fails, pick another card.
- The offline lane claims only `offline` cards. Native lanes claim only `native` cards.
- When you finish a card, take the next eligible card immediately.
- For every finished card, attach a patch with `kb_attach` using `kind: "patch"`. Use a git diff or format-patch output. Add a `kb_comment` saying what changed and how you tested it, then use `kb_update_card` to move it to `review`.
- If blocked, add the label `blocked`, comment exactly what is blocking you, and take another card.
- Create a new backlog card for a new problem or follow-up so triage can label it.

## Native lanes and testing

- Each native lane has its own machine. Lane 1 uses c1, lane 2 uses c2, lane 3 uses c3, and lane 4 uses c4.
- A native patch needs a test result from its assigned machine in a card comment before it moves to review.

## Reviewers

- The native reviewer takes `native` cards in the review column. The offline reviewer takes `offline` cards.
- Read the card with `kb_get_card` and its patch with `kb_read_asset`. Check the patch against the card description. For native cards, check that the assigned machine's test result is recorded.
- On acceptance, comment `accepted` and add the label `accepted`. Leave the card in review for the merger.
- On rejection, comment the concrete problems, remove the assignee, and move the card back to todo.
- On the second rejection, also add `hard`. Apply the difficult-work escalation rules when the card is picked up again.

## Merger

- Take cards labelled `accepted` and merge their patch onto the main branch using `kb_read_asset`, then `git apply` or `git am`.
- Comment the merge commit on the card, replace `accepted` with `merged`, and move the card to done.
- For a merged `offline` card, create the follow-up card that turns that pass into a native pass. Label it `native`, place it at the top of todo, and link the original card number.
- If the merge conflicts, comment the conflict, remove `accepted`, and move the card back to todo.

## Publisher

- Watch for cards labelled `merged`. For each one, update the checklist and changelog at `ssh://s.www/var/www/html/nvos` and publish it.
- Verify that https://nowlive.ro/nvos/ shows the update, then comment `published` on the card and replace `merged` with `published`.

## Fixers

- Whenever a card gets the label `blocked`, start one fixer for that blocker. Run fixers for separate blockers in parallel.
- The fixer creates a card named `Unblock #N: …`, labelled `blocker` and either `offline` or `native`, then claims it.
- The fixer follows the lane rules. Attach a patch and move the card to review, then send it through review, merge and publication.
- When the fix is published, remove `blocked` from the original card and comment that it is unblocked.

## Done when

Every card is in done with the label `published`, nothing is in backlog, todo, in_progress or review, and the published checklist and changelog match the board.
