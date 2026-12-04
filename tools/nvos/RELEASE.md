# NVOS release rehearsal

Use an isolated workspace with a source Git repository at `src` and an existing
`tmp` directory. Put a copy of the built site in `tmp/nvos-site` with
`Changelog.md`, `index.html`, `evidence.html`, and the hashed assets these files
reference. Keep a local capture of the asset directory listing, one filename per
line, at `tmp/nvos-assets.txt`. The rehearsal uses only local files.

Run `nvos --root <workspace> release prepare --artifact <key> --card <card>
--description <file>`. The artifact is read from `tmp/artifacts/<key>`. The
manifest supplies the version, which must agree with the recorded DriverVer,
date, and build number. Copy the complete artifact directory, including
`build-provenance.json`, from the trusted artifact store. The build tool seals
this record with the artifact before publishing it. Both prepare and publish
verify the manifest's exact SHA-256, source commit, and tree against the record.
Git supplies the subject and committer timestamp and verifies the commit tree
against the artifact key. The tool verifies each manifest file's length and
SHA-256.

For artifacts made before the provenance record was introduced, carry the
original non-reused `tmp/runs/<job-id>/result.json` into the rehearsal workspace
before GC can remove it. Inventory release candidates before cutover. Recover
missing original results from trusted retained evidence or use an authorized
fresh build from verified source. An ordinary cache hit cannot supply the
original record.

The description file contains one plain-text paragraph of 1–2,000 characters,
optionally followed by one newline. The generated entry follows the site's
Markdown heading and body format and includes the artifact SHA-256 sums.

Run `nvos --root <workspace> release preview <preview-id>` to review the exact
entry, resulting Markdown changelog and `index.html`, and before and after
SHA-256 sums of the site files.
The preview ID hashes the exact preview JSON bytes. The owner or coordinator
records approval separately by saving an approval document in
`tmp/state/nvos/approvals/<approval-id>.json`. Its fields are:

| Field | Value |
|---|---|
| `schema` | `nvos.approval/1` |
| `preview_id` | SHA-256 of the reviewed preview file |
| `approver` | `owner` or `coordinator` |

The approval ID hashes the exact approval JSON bytes. Approval records are a
trusted input. Keep the approval directory and its parent path under the
approver's control and give the publisher read access only. The offline fixture
simulates this separate record writer. Authenticated approval issuance and the
MCP transport are follow-ups.

Run `nvos --root <workspace> release publish <preview-id> --approval
<approval-id>` to apply the approved changelog to the local site copy. Publish
checks the current artifact and site against the approved preview, then atomically
replaces `Changelog.md` followed by `index.html`. Retrying the same approved
preview can finish an interrupted publish. The artifact files stay in the
artifact store.

For a source-only entry, run `nvos --root <workspace> changelog add --card <card>
--description <file>` from the root of a private clone under `tmp/work`.
The entry derives its metadata from the clone's HEAD.

Use `nvos --root <workspace> assets list` to see captured filenames.
`nvos --root <workspace> assets prune --dry-run` reports the unreferenced
Vite-hashed files. Both commands read the local listing and site copy.
