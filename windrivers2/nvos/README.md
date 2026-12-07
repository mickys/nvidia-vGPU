# NVOS checklist site

The sources of <https://nowlive.ro/nvos/>: `index.html`, `evidence.html`,
`catalog.json` and the scripts and style beside them. `Changelog.md` is
published as it is.

## Publish

From a checkout whose `nvos/` is committed, with the work directory under the
workspace's `tmp/` and outside the checkout:

```sh
cd ~/.t3/worktrees/vgpu-drivers/src
run=~/.t3/worktrees/vgpu-drivers/tmp/runs/publisher/$(date +%Y%m%d-%H%M%S)

# 1. Build and check everything. Changes nothing on the server.
systemd-run --scope --quiet --slice=vgpuwork.slice \
    windrivers2/tools/publish_nvos.sh --work "$run" --dry-run

# 2. Publish.
systemd-run --scope --quiet --slice=vgpuwork.slice \
    windrivers2/tools/publish_nvos.sh --work "$run"
```

It needs `git`, `node`, `npm`, `ssh` and `scp`, network access to the npm
registry (it installs the pinned Vite into the work directory), and an ssh host
named `s.www` with its key and known-host entry already set up. The script holds
no credentials. `--host`, `--root` and `--url` publish somewhere else; `--help`
lists every option.

## What it does

1. Stops if `nvos/` or the ledger note it reads differs from `HEAD`.
2. Takes `tmp/.project-flock`, checks free space and builds the site.
3. Runs `tools/check_nvos_placeholders.sh` on the six files to be uploaded. Any
   `@UPPER_CASE@` text stops the publish before anything is uploaded. This
   includes text that only talks about a placeholder, in the changelog too:
   write it another way.
4. Uploads the files (assets first, `index.html` last), sets mode 644, compares
   SHA-256 sums on the server, then downloads each file over HTTPS and compares
   again. Success is recorded in `PUBLICATION.json` in the work directory.
5. Only after that, removes old assets.

## Old assets

Every build gives `assets/catalog-*.json`, `matrix-*.js` and `matrix-*.css`
new hashed names. After a verified publish the script removes the files in
`assets/` that have such a name and that **no published file mentions**. The
pages name the script and style sheet, and only the script names the catalog, so
it searches all six files. Files with any other name, and everything outside
`assets/`, are never touched. The dry run writes the list it would remove to
`logs/prune-list.txt`; `--keep-old` skips the removal.

A browser that still holds the previous `index.html` asks for assets that are
now gone and shows a page without its data until it is reloaded.

## Check a page by hand

```sh
windrivers2/tools/check_nvos_placeholders.sh <directory of generated files>
```

The Rust release rehearsal (`cargo test --offline --locked -p nvos` from
`tools/`) covers the placeholder guard, the dry run and the removal rules
offline. This script stays the production publisher until a Rust transport
for upload, HTTPS verification and remote removal exists.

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
