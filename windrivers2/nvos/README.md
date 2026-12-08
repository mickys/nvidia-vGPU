# NVOS checklist site

The sources of <https://nowlive.ro/nvos/>: `index.html`, `evidence.html`,
`catalog.json` and the scripts and style beside them. `Changelog.md` is
published as it is.

## Publish

From a checkout whose `nvos/` is committed, with the work directory under the
workspace's `tmp/` and outside the checkout:

```sh
cd ~/.t3/worktrees/vgpu-drivers/src
root=~/.t3/worktrees/vgpu-drivers
run="$root/tmp/runs/publisher/$(date +%Y%m%d-%H%M%S)"

# 1. Build, validate the payload and read the server's asset listing.
systemd-run --scope --quiet --slice=vgpuwork.slice \
    nvos --root "$root" site publish --work "$run/dry-run" --dry-run

# 2. Publish from the committed checkout.
systemd-run --scope --quiet --slice=vgpuwork.slice \
    nvos --root "$root" site publish --work "$run/deploy"
```

The publisher uses Git, tar, Node.js, npm, OpenSSH and curl. npm installs
Vite 7.3.1 into the work directory. The SSH destination defaults to
`s.www` and requires an existing key and known-host entry. The options after
`site publish` select the SSH host (`--host`), its site directory
(`--root`, default `/var/www/html/nvos`), the public HTTPS base
(`--url`, default `https://nowlive.ro/nvos/`) and the local publish lock
(`--lock`, default `tmp/.project-flock`). Use a fresh work directory for
each attempt to preserve its evidence.

## What it does

1. Takes the publish lock, checks disk space and requires a clean `nvos/`
   subtree, receipt ledger and receipt index.
2. Builds the site from those committed inputs and checks the six payload
   files for placeholders. A token formed by surrounding uppercase letters
   or underscores with at signs blocks upload, including in the changelog.
3. Uploads the assets first and `index.html` last, sets mode 644 and verifies
   the server SHA-256 sums and modes. It downloads each file over HTTPS and
   checks the same SHA-256 sums. The receipt is `PUBLICATION.json` in the
   work directory. Checksums and verification evidence are under `publish/`.
4. Removes unreferenced Vite-hashed assets after verification. References
   can come from any of the six published files. The dry run records the
   candidates in `publish/prune-list.txt`. Use `--keep-old` to retain old
   assets for clients with cached pages.

Check an existing build with `nvos site check <directory>`. The release
rehearsal and production publisher tests use local files. Run
`cargo test --offline --locked -p nvos` from `tools/`.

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
