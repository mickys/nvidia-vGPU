#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run publish_nvos.sh end to end against a throwaway checkout and a directory
that stands in for the web server. The site build, ssh and scp are replaced;
no network is used."""
import hashlib
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / "tools"
SCRIPTS = ("publish_nvos.sh", "check_nvos_placeholders.sh")

# Vite's stand-in: the page names the script and style sheet, only the script
# names the catalog, as in the real build.
FAKE_VITE = r"""#!/usr/bin/env python3
import sys
from pathlib import Path
out = Path(sys.argv[sys.argv.index('--outDir') + 1])
(out / 'assets').mkdir(parents=True, exist_ok=True)
page = Path('index.html').read_text()
(out / 'index.html').write_text(page + '<script src="./assets/matrix-Newjs_00.js"></script>'
    '<link href="./assets/matrix-Newcss00.css">\n')
(out / 'evidence.html').write_text(Path('evidence.html').read_text())
(out / 'assets/matrix-Newjs_00.js').write_text('fetch(new URL("catalog-New-cat0.json",u))\n')
(out / 'assets/matrix-Newcss00.css').write_text('@media print{}\n')
(out / 'assets/catalog-New-cat0.json').write_text('{}\n')
"""
FAKE_SSH = '#!/bin/sh\nshift\nprintf "%s\\n" "$1" >> "$FAKE_LOG"\nexec sh -c "$1"\n'
FAKE_SCP = r"""#!/bin/sh
[ "$1" = -p ] && shift
destination=${2#*:}
case $destination in
    *"${FAKE_FAIL_UPLOAD:-/nothing/}"*) exit 1 ;;
esac
cp -p "$1" "$destination"
case $destination in
    *"${FAKE_CORRUPT:-/nothing/}"*) echo corrupted >> "$destination" ;;
esac
"""

OLD = ["catalog-Oldcat01.json", "matrix-Oldjs001.js", "matrix-Oldcss01.css"]
# Named by a published page, or not a hashed build file: never removed.
STAYS = ["catalog-Mention1.json", "catalog.json", "logo.png", "matrix-short.js",
         "catalog-toolong999.json", "matrix-Oldjs002.js.bak", "other-Abcdefgh.js"]


def run(*command, cwd=None, env=None):
    return subprocess.run(command, cwd=cwd, env=env, capture_output=True, text=True)


def snapshot(root: Path):
    return {str(p.relative_to(root)): (hashlib.sha256(p.read_bytes()).hexdigest(), p.stat().st_mode)
            for p in sorted(root.rglob("*")) if p.is_file()}


class World:
    def __init__(self, base: Path):
        self.base = base
        self.checkout = base / "checkout"
        nvos = self.checkout / "windrivers2/nvos"
        notes = self.checkout / "windrivers2/notes"
        tools = self.checkout / "windrivers2/tools"
        for directory in (nvos, notes, tools):
            directory.mkdir(parents=True)
        for name in SCRIPTS:
            shutil.copy2(TOOLS / name, tools / name)
        (nvos / "index.html").write_text("<p>index</p>\n")
        (nvos / "evidence.html").write_text("<p>evidence</p>\n")
        (nvos / "Changelog.md").write_text("kept for a link: catalog-Mention1.json\n")
        (nvos / "vite.config.js").write_text("export default {}\n")
        (notes / "plan5-g01-native-receipt-ledger.md").write_text("ledger\n")
        self.git("init", "-q")
        self.commit()

        self.site = base / "server/site"
        (self.site / "assets").mkdir(parents=True)
        for name in OLD + STAYS:
            (self.site / "assets" / name).write_text(name + "\n")
        (self.site / "catalog-RootOld1.json").write_text("outside assets\n")

        fakes = base / "fakes"
        fakes.mkdir()
        for name, text in (("vite", FAKE_VITE), ("ssh", FAKE_SSH), ("scp", FAKE_SCP)):
            (fakes / name).write_text(text)
            (fakes / name).chmod(0o755)
        self.log = base / "ssh.log"
        self.log.write_text("")
        self.env = dict(os.environ, NVOS_VITE=str(fakes / "vite"), NVOS_SSH=str(fakes / "ssh"),
                        NVOS_SCP=str(fakes / "scp"), FAKE_LOG=str(self.log),
                        NVOS_MIN_FREE_BYTES="0")
        self.work = base / "tmp/work"

    def git(self, *arguments):
        done = run("git", "-c", "user.name=test", "-c", "user.email=test@example.invalid",
                   *arguments, cwd=self.checkout)
        assert done.returncode == 0, done.stderr

    def commit(self):
        self.git("add", "-A")
        self.git("commit", "-qm", "site")

    def publish(self, *extra, work=None, **environment):
        return run(str(self.checkout / "windrivers2/tools/publish_nvos.sh"),
                   "--work", str(work or self.work), "--host", "fake", "--root", str(self.site),
                   "--url", f"file://{self.site}/", *extra, env=dict(self.env, **environment))

    def assets(self):
        return sorted(p.name for p in (self.site / "assets").iterdir())


def expect(done, code, text=""):
    assert done.returncode == code, (done.returncode, done.stdout, done.stderr)
    assert text in done.stdout + done.stderr, (text, done.stdout, done.stderr)


def with_world(case):
    with tempfile.TemporaryDirectory() as directory:
        case(World(Path(directory).resolve()))


def dry_run_changes_nothing(world):
    before = snapshot(world.site)
    done = world.publish("--dry-run")
    expect(done, 0, "DRY RUN COMPLETE")
    expect(done, 0, "would remove 3 files")
    expect(done, 0, "placeholder check: none found")
    assert (world.work / "logs/prune-list.txt").read_text().split() == sorted(OLD)
    assert snapshot(world.site) == before
    assert world.log.read_text() == f"cd '{world.site}/assets' && ls -1A\n"
    assert not (world.work / "PUBLICATION.json").exists()


def publish_verifies_then_prunes(world):
    expect(world.publish(), 0, "removed 3 unreferenced assets")
    new = ["catalog-New-cat0.json", "matrix-Newcss00.css", "matrix-Newjs_00.js"]
    assert world.assets() == sorted(STAYS + new)
    assert (world.site / "catalog-RootOld1.json").exists()
    for name in ["index.html", "evidence.html", "Changelog.md"] + ["assets/" + n for n in new]:
        assert (world.site / name).stat().st_mode & 0o777 == 0o644, name
    assert (world.work / "PUBLICATION.json").exists()
    uploads = (world.work / "logs/payload-files.txt").read_text().split()
    assert len(uploads) == 6
    # A second publish of the same site finds nothing more to remove.
    expect(world.publish(), 0, "removed 0 unreferenced assets")
    assert world.assets() == sorted(STAYS + new)


def keep_old_removes_nothing(world):
    expect(world.publish("--keep-old"), 0, "PUBLISHED")
    assert set(OLD) <= set(world.assets())
    assert "rm " not in world.log.read_text()


def placeholder_stops_before_the_server(world):
    (world.checkout / "windrivers2/nvos/evidence.html").write_text("<p>@COMMIT_ID@</p>\n")
    world.commit()
    before = snapshot(world.site)
    for extra in ((), ("--dry-run",)):
        done = world.publish(*extra)
        expect(done, 6, "publish stopped by the placeholder check")
        expect(done, 6, "evidence.html:1:@COMMIT_ID@")
    assert snapshot(world.site) == before and world.log.read_text() == ""


def failed_upload_or_verification_removes_nothing(world):
    for environment, code in (({"FAKE_FAIL_UPLOAD": "catalog-New"}, 7),
                              ({"FAKE_CORRUPT": "evidence.html"}, 1)):
        done = world.publish(**environment)
        expect(done, code)
        assert set(OLD) <= set(world.assets()), environment
        assert "rm " not in world.log.read_text()
        assert not (world.work / "PUBLICATION.json").exists()


def refuses_unsafe_inputs(world):
    expect(world.publish(work=world.checkout / "tmp/work"), 2, "outside the checkout")
    # Refused before anything is created there.
    expect(world.publish(work=Path("/nvos-publish-test/work")), 2, "below a tmp/ directory")
    assert not Path("/nvos-publish-test").exists()
    expect(world.publish("--root", "/"), 2, "refusing site path")
    expect(world.publish("--root", "/srv/x'; true '"), 2, "refusing site path")
    expect(world.publish("--host", "-oProxyCommand=x"), 2, "refusing host")
    (world.checkout / "windrivers2/nvos/Changelog.md").write_text("not committed\n")
    expect(world.publish(), 3, "uncommitted changes")
    assert world.log.read_text() == ""


def guard_fails_closed(world):
    guard = str(TOOLS / "check_nvos_placeholders.sh")
    empty = world.base / "empty"
    empty.mkdir()
    expect(run(guard, str(empty)), 2, "no files")
    expect(run(guard, str(world.base / "missing")), 2, "no files")
    (empty / "page.js").write_text("a@b.example @media @Mixed@\n")
    expect(run(guard, str(empty)), 0, "none found")
    (empty / "page.js").write_text("x" * 100000 + " @BUILD_TIME@\n")
    expect(run(guard, str(empty)), 1, "page.js:1:@BUILD_TIME@")


def main():
    cases = (dry_run_changes_nothing, publish_verifies_then_prunes, keep_old_removes_nothing,
             placeholder_stops_before_the_server, failed_upload_or_verification_removes_nothing,
             refuses_unsafe_inputs, guard_fails_closed)
    for case in cases:
        with_world(case)
    print(f"NVOS publish: {len(cases)} cases passed (dry run, prune, placeholder guard, refusals)")


if __name__ == "__main__":
    main()
