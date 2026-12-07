# NVOS checklist site

The sources of <https://nowlive.ro/nvos/>: `index.html`, `evidence.html`,
`catalog.json` and the scripts and style beside them. `Changelog.md` is
published as it is.

## Release

Use the Rust `nvos` commands to prepare and inspect a release preview, apply
an approved preview to an isolated site copy, and report unreferenced assets.
See the [NVOS release rehearsal](../../tools/nvos/RELEASE.md) for commands and
prerequisites. Preview preparation rejects unresolved placeholders in pages
and their referenced assets.

The release rehearsal works on a prebuilt site copy. Deployment to
nowlive.ro, HTTPS verification and remote asset removal require a production
transport. Keep publication pending until the deployed files are verified.

Run the offline catalogue and release tests from the repository’s `tools/`
directory with `cargo test --offline --locked -p nvos`.

## Carried catalogue rows

`rounds nvos catalog generate` uses `catalog-carried-keys.txt` to enumerate
accepted evidence rows missing from the pinned generator inputs. Each sorted
line contains the exact API and row name separated by a tab. An unpinned
missing row is an error. When the generator produces a pinned row, generation
fails with “no longer carried” so the pin and its carry metadata can be removed
together.

The accepted evidence supplies the carried description and the five remaining
fields, in catalogue order (status, scope, layer, label and URL). Its `carry`
metadata places the row after a generated predecessor, or at the head when
`after` is null. The `order` number sorts rows sharing that predecessor.
