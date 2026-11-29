#!/bin/bash
# SPDX-License-Identifier: MIT
# Builds the NVOS checklist site from this checkout, publishes it, verifies the
# server and HTTPS copies, and removes assets the new site no longer references.
# See windrivers2/nvos/README.md.
set -euo pipefail

usage() {
    cat <<'EOF'
usage: publish_nvos.sh --work <directory under a tmp/ directory> [options]
  --dry-run      build and check everything; only list the server's assets and
                 report what would be uploaded and removed
  --keep-old     publish without removing unreferenced assets
  --host NAME    ssh destination (default s.www)
  --root PATH    site directory on that host (default /var/www/html/nvos)
  --url URL      public address of that directory (default https://nowlive.ro/nvos/)
  --lock FILE    publish lock (default .project-flock in the outermost tmp/
                 directory above --work)
EOF
}

work="" host=s.www site=/var/www/html/nvos url=https://nowlive.ro/nvos/ lock="" dry=0 prune=1
while [ $# -gt 0 ]; do
    case $1 in
        --dry-run) dry=1; shift ;;
        --keep-old) prune=0; shift ;;
        --work|--host|--root|--url|--lock)
            [ $# -ge 2 ] || { usage >&2; exit 2; }
            case $1 in
                --work) work=$2 ;; --host) host=$2 ;; --root) site=$2 ;;
                --url) url=$2 ;; --lock) lock=$2 ;;
            esac
            shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done
[ -n "$work" ] || { usage >&2; exit 2; }
# These reach a remote shell.
[[ $site =~ ^/[A-Za-z0-9_./-]+$ && $site != *..* && $site != / ]] ||
    { echo "refusing site path: $site" >&2; exit 2; }
[[ $host =~ ^[A-Za-z0-9_][A-Za-z0-9_.@-]*$ ]] || { echo "refusing host: $host" >&2; exit 2; }
url=${url%/}/

tools=$(dirname "$(realpath "$0")")
checkout=$(git -C "$tools" rev-parse --show-toplevel)
nvos=$checkout/windrivers2/nvos
run=$(realpath -m "$work")
case "$run/" in
    "$checkout"/*) echo "work directory must be outside the checkout: $run" >&2; exit 2 ;;
esac
case "$run/" in
    */tmp/?*/) ;;
    *) echo "work directory must be below a tmp/ directory: $run" >&2; exit 2 ;;
esac
[ -n "$lock" ] || lock=${run%%/tmp/*}/tmp/.project-flock

# The site is built from nvos/ and one ledger in notes/. Both must match HEAD.
dirty=$(git -C "$checkout" status --porcelain=v1 --untracked-files=all -- \
    windrivers2/nvos windrivers2/notes/plan5-g01-native-receipt-ledger.md)
[ -z "$dirty" ] || { echo "uncommitted changes in the site sources:" >&2; echo "$dirty" >&2; exit 3; }
head=$(git -C "$checkout" rev-parse HEAD)

pub=$run/publish
logs=$run/logs
export TMPDIR=$pub/tmp TMP=$pub/tmp TEMP=$pub/tmp
export XDG_CACHE_HOME=$pub/cache XDG_CONFIG_HOME=$pub/config XDG_DATA_HOME=$pub/data
export npm_config_cache=$pub/cache/npm npm_config_logs_dir=$logs/npm npm_config_update_notifier=false
export PYTHONDONTWRITEBYTECODE=1
mkdir -p "$TMPDIR" "$XDG_CACHE_HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$pub/tool" \
    "$logs/npm" "$logs/http-bodies"
rm -rf --one-file-system -- "$pub/site-dist" "$pub/payload"
mkdir -p "$pub/site-dist" "$pub/payload/assets"
rm -f -- "$run/PUBLICATION.json" "$run/PAYLOAD.sha256"
echo "$head" > "$logs/published-src-head.txt"

exec 9>>"$lock"
flock -w 900 9 || { echo "publish lock is held: $lock" >&2; exit 75; }
available=$(df -B1 --output=avail "$run" | tail -1 | tr -d ' ')
run_bytes=$(du -sb "$run" | cut -f1)
printf 'available_bytes_before=%s\nrun_bytes_before=%s\n' "$available" "$run_bytes" \
    > "$logs/build-publish-resources.txt"
[ "$available" -ge "${NVOS_MIN_FREE_BYTES:-107374182400}" ] || { echo "too little free disk space" >&2; exit 5; }
[ "$run_bytes" -lt 10737418240 ] || { echo "work directory exceeds 10 GiB" >&2; exit 5; }

# NVOS_VITE, NVOS_SSH and NVOS_SCP let the tests replace the outside world.
if [ -n "${NVOS_VITE:-}" ]; then
    vite=("$NVOS_VITE")
else
    if [ ! -f "$pub/tool/node_modules/vite/bin/vite.js" ]; then
        nice npm install --prefix "$pub/tool" --cache "$npm_config_cache" --no-save \
            --package-lock=false vite@7.3.1 > "$logs/npm-install.log" 2>&1 ||
            { tail -20 "$logs/npm-install.log" >&2; exit 4; }
    fi
    vite=(node "$pub/tool/node_modules/vite/bin/vite.js")
fi
(cd "$nvos" && nice "${vite[@]}" build --base=./ --outDir "$pub/site-dist" --emptyOutDir \
    --config "$nvos/vite.config.js") > "$logs/site-build.log" 2>&1 ||
    { tail -20 "$logs/site-build.log" >&2; exit 4; }
[ -z "$(git -C "$checkout" status --porcelain=v1 --untracked-files=all -- windrivers2/nvos)" ] ||
    { echo "site build wrote into the checkout" >&2; exit 4; }
find "$pub/site-dist" -maxdepth 2 -type f -printf '%P\n' | sort > "$logs/site-dist-files.txt"
[ -f "$pub/site-dist/index.html" ] && [ -f "$pub/site-dist/evidence.html" ] ||
    { echo "site build is incomplete" >&2; exit 4; }
shopt -s nullglob
assets=("$pub"/site-dist/assets/catalog-*.json "$pub"/site-dist/assets/matrix-*.css \
    "$pub"/site-dist/assets/matrix-*.js)
[ ${#assets[@]} -eq 3 ] || { echo "expected three assets, found ${#assets[@]}" >&2; exit 4; }
cp "$pub/site-dist/index.html" "$pub/site-dist/evidence.html" "$pub/payload/"
cp "${assets[@]}" "$pub/payload/assets/"
cp "$nvos/Changelog.md" "$pub/payload/Changelog.md"
find "$pub/payload" -type f -printf '%P\n' | sort > "$logs/payload-files.txt"
[ "$(wc -l < "$logs/payload-files.txt")" -eq 6 ] || { echo "unexpected payload" >&2; exit 4; }
(cd "$pub/payload" && sha256sum Changelog.md assets/* evidence.html index.html) > "$run/PAYLOAD.sha256"
(cd "$pub/payload" && sha256sum -c "$run/PAYLOAD.sha256") > "$logs/payload-hash-check.txt"

# Nothing is uploaded past a placeholder.
"$tools/check_nvos_placeholders.sh" "$pub/payload" 2>&1 | tee "$logs/placeholder-check.txt" ||
    { echo "publish stopped by the placeholder check" >&2; exit 6; }

ssh_options=(-o BatchMode=yes -o StrictHostKeyChecking=yes -o UpdateHostKeys=no
    -o ControlMaster=no -o ControlPath=none)
remote() {
    if [ -n "${NVOS_SSH:-}" ]; then "$NVOS_SSH" "$host" "$1"
    else ssh "${ssh_options[@]}" "$host" "$1"; fi
}
upload() {
    if [ -n "${NVOS_SCP:-}" ]; then "$NVOS_SCP" -p "$1" "$host:$2"
    else scp -p "${ssh_options[@]}" "$1" "$host:$2"; fi
}

# Writes the unreferenced hashed assets, as the server lists them now, to
# $logs/prune-list.txt. The page names the script and style sheet, and only the
# script names the catalog, so every published file is searched.
plan_prune() {
    remote "cd '$site/assets' && ls -1A" > "$logs/remote-assets.txt"
    python3 -I - "$pub/payload" "$logs/remote-assets.txt" "$logs/prune-list.txt" <<'PY'
import re, sys
from pathlib import Path
payload, listing, output = map(Path, sys.argv[1:])
# Vite's names: base, a dash, eight hash characters. Nothing else is ever removed.
hashed = re.compile(r"(?:catalog-[A-Za-z0-9_-]{8}\.json|matrix-[A-Za-z0-9_-]{8}\.(?:css|js))")
files = [p for p in payload.rglob("*") if p.is_file()]
keep = {p.name for p in files if p.parent.name == "assets"}
for path in files:
    keep.update(hashed.findall(path.read_text(errors="replace")))
remote = listing.read_text().splitlines()
old = sorted(name for name in remote if hashed.fullmatch(name) and name not in keep)
output.write_text("".join(name + "\n" for name in old))
print(f"server assets: {len(remote)}; referenced by the new site: {len(keep)}; "
      f"unreferenced hashed files: {len(old)}")
PY
}

if [ "$dry" -eq 1 ]; then
    echo "DRY RUN: nothing on $host is changed"
    echo "would upload to $host:$site/:"
    sed 's/^/  /' "$run/PAYLOAD.sha256"
    plan_prune
    if [ "$prune" -eq 1 ]; then
        echo "would remove $(wc -l < "$logs/prune-list.txt") files from $site/assets/ (list: $logs/prune-list.txt)"
    else
        echo "--keep-old: nothing would be removed"
    fi
    echo "DRY RUN COMPLETE head=$head"
    exit 0
fi

: > "$logs/upload-assets.log"
# Pages last, so that they never name an asset that has not arrived.
upload_order=$( { grep '^assets/' "$logs/payload-files.txt"; grep -v '^assets/' "$logs/payload-files.txt" |
    grep -vx index.html; echo index.html; } )
while IFS= read -r rel; do
    upload "$pub/payload/$rel" "$site/$rel" >> "$logs/upload-assets.log" 2>&1 ||
        { echo "upload failed: $rel" >&2; exit 7; }
done <<< "$upload_order"
quoted=""
while IFS= read -r rel; do quoted+=" '$rel'"; done < "$logs/payload-files.txt"
remote "cd '$site' && chmod 644$quoted" > "$logs/remote-chmod.log" 2>&1
remote "cd '$site' && sha256sum$quoted" > "$logs/remote-sha256.txt"
remote "cd '$site' && stat -c '%a %n'$quoted" > "$logs/remote-modes.txt"

python3 -I - "$run" "$head" "$host:$site" "$url" <<'PY'
import hashlib, json, sys, urllib.request
from pathlib import Path
run, head, destination, base = Path(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
logs = run / 'logs'

def table(path):
    out = {}
    for line in path.read_text().splitlines():
        value, name = line.split(None, 1)
        out[name.removeprefix('./')] = value
    return out

expected = table(run / 'PAYLOAD.sha256')
remote = table(logs / 'remote-sha256.txt')
assert remote == expected, (remote, expected)
modes = table(logs / 'remote-modes.txt')
assert modes == {name: '644' for name in expected}, modes
results = []
for name, digest in sorted(expected.items()):
    url = base + name + ('' if base.startswith('file:') else f'?verify={digest[:16]}')
    request = urllib.request.Request(url, headers={
        'Cache-Control': 'no-cache', 'Pragma': 'no-cache', 'User-Agent': 'nvos-publish-verify'})
    with urllib.request.urlopen(request, timeout=30) as reply:
        body, status = reply.read(), reply.status
    (logs / 'http-bodies' / name.replace('/', '__')).write_bytes(body)
    actual = hashlib.sha256(body).hexdigest()
    assert status in (200, None) and actual == digest, (name, status, actual, digest)
    results.append({'file': name, 'url': url, 'http_status': status, 'sha256': actual, 'matches': True})
(logs / 'https-verification.json').write_text(json.dumps(results, indent=2) + '\n')
(run / 'PUBLICATION.json').write_text(json.dumps({
    'src_head': head, 'destination': destination, 'files': expected, 'remote_sha256_matches': True,
    'remote_modes': modes, 'https_hashes_match': True, 'verified_file_count': len(results)},
    indent=2) + '\n')
print(json.dumps({'src_head': head, 'files_verified': len(results), 'remote_hashes_match': True,
                  'https_hashes_match': True}))
PY

# Only after the new site is verified.
if [ "$prune" -eq 1 ]; then
    plan_prune
    if [ -s "$logs/prune-list.txt" ]; then
        # plan_prune admits only hashed names, so each line is a safe argument.
        remote "cd '$site/assets' && rm -f -- $(tr '\n' ' ' < "$logs/prune-list.txt")" \
            > "$logs/prune.log" 2>&1 ||
            { echo "published, but removing old assets failed; see $logs/prune.log" >&2; exit 8; }
    fi
    echo "removed $(wc -l < "$logs/prune-list.txt") unreferenced assets"
fi

rm -rf --one-file-system -- "$pub/site-dist" "$pub/tmp"
[ "$(du -sb "$run" | cut -f1)" -lt 10737418240 ] || { echo "work directory exceeds 10 GiB" >&2; exit 5; }
echo "PUBLISHED head=$head"
