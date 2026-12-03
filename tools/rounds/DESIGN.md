# `rounds`: design note and command contract (PT-01, card #443)

Status: contract v7.2, 2026-12-03 (v7.2 amends v7.1 for PT-39's generators, PT-07-1r review finding 3, PT-08-1,
PT-23-2, PT-06-2, PT-18-2, PT-19-5 and PT-20-3; revision 2 after review PT-01-9, revision 3 after review PT-01-10; see the changelog). Revised after reviews PT-01-1 (findings 1–30), PT-01-2 (B1–B9, N1–N15), PT-01-3
(B1, N1–N9), PT-01-4 (R1–R2, S1–S9, N1–N8), PT-01-5 (R1–R3, N1–N6), PT-01-6 (R1–R5, N1–N5) and PT-01-7 (F1–F4, N2, N3, N5), review PT-15-3 (findings 1, 3, 4, 6, 7), PT-19's contract
requests 1–5 and its three §9 questions of PT-19-2, PT-07's byte-identity, Clang and build-path findings (#449),
PT-06-1's contract questions, PT-20-1's contract questions and its review (findings 1, 6, 9), the v5 conformance list
of review PT-15-2, PT-18-1's recording plan, and the owner decisions of 2026-12-03 (section 15).

This note is the contract for the Process Tools cards PT-02 to PT-44. Builders do not add command names, arguments,
result fields, exit codes, statuses, file names or directory layouts unless they appear here. To change the contract,
send the request to the coordinator. The architect then amends this note in a new patch and adds a changelog line
(see the end of this note).

Rule for the whole process: **agents write code and tests only. The tool builds, installs, runs and returns results.**
The round loop has no hand-written run scripts and no interpreters.

## 0. Conventions

- **Workspace root** `W` = `/root/.t3/worktrees/vgpu-drivers` on `aiswarm`. `W/src` is the Git checkout and `W/tmp`
  holds all generated state.
- **Path forms.** Every path in this note that starts with `tools/`, `windrivers2/` or `changes/` is a *repository path*
  (relative to the checkout root). In `W/src` the file is at `W/src/<repo path>`. In a work clone it is at
  `<clone>/<repo path>`. Paths that start with `W/`, `tmp/` (meaning `W/tmp/`) or `/` are filesystem paths.
- **Edi** is the vGPU host. Its managed root is `/mnt/vgpu` (`windrivers2/notes/vgpu-rounds-spec.md`). Its slots are
  the domains `vgpu-round-c01`..`c04`, and its base builder is `vgpu-round-c00`.
- The words MUST and MUST NOT are binding. Everything else describes behaviour.
- Times are UTC in RFC 3339 form with a `Z` suffix and second precision (`2026-12-03T11:36:00Z`). Durations are integer
  milliseconds in fields ending `_ms` and integer seconds in fields ending `_s`.
- Digests are lowercase hex SHA-256 (64 characters) unless a field says otherwise. Git object IDs are the repository's
  40-character SHA-1 hex.
- "Refused (2)" means the command exits with code 2 (4.1) and prints the error object (4.0).

## 1. Workspace and layout

This section is the starting point for PT-02.

### 1.1 Cargo workspace

The Cargo workspace root is the repository directory `tools/` (owner decision, 2026-12-03). Both the `rounds` crates
and `nvos` are inside it. Cargo includes the absolute path of a package that lies outside the workspace root in
`-C metadata`, so such a package would not build reproducibly across checkout paths.

```
tools/                                Cargo workspace root
  Cargo.toml                          [workspace] members, [workspace.package], [workspace.lints], [profile.*]
  Cargo.lock                          committed
  rust-toolchain.toml                 compiler pin (1.3)
  .cargo/config.toml                  vendored source replacement, per-target linker (1.4, 1.5)
  rustfmt.toml                        edition = "2024", max_width = 120
  clippy.toml                         empty unless a lint needs configuration
  vendor/                             `cargo vendor --versioned-dirs` output, committed
  rounds/
    DESIGN.md                         this note
    config/rounds.toml                site configuration (5.1)
    config/timeouts.toml              the timeout table (8.4); values here are the defaults
    gate.toml                         gate suite declarations (6.4)
    risk.toml                         risk-class map (6.7)
    migration.toml                    migration ledger (12)
    bases/<recipe>.toml               guest base recipes (PT-29)
    crates/
      rounds-core/                    library: schemas, IDs and keys, hashing, atomic files, locks, process control
                                      with timeouts, admission, path guard, runner protocol codec, host-command
                                      replay layer, source generators (`gen`, 4.18, v7.2). Platform calls only in
                                      src/sys_unix.rs (1.4).
      rounds-cli/                     binary `rounds`: argument parsing and every command in section 4, including
                                      the `host` group run on Edi, `serve` and `mcp`
      rounds-runner/                  binary `rounds-runner.exe`: guest service (PT-19), Windows only
    tests/
      fixtures/<area>/                recorded inputs and outputs from the old tools (9.8); data only
  nvos/                               crate `nvos`, library and binary `nvos` (PT-40, PT-41)
```

`[workspace] members = ["rounds/crates/rounds-core", "rounds/crates/rounds-cli", "rounds/crates/rounds-runner", "nvos"]`.

The crate names are fixed: `rounds-core`, `rounds-cli`, `rounds-runner` and `nvos`. The binary names are `rounds`,
`rounds-runner` (`.exe` on Windows) and `nvos`. `rounds-core` compiles for both targets because the runner uses its
protocol codec and hashing.

Test layout:

- Unit tests sit in `#[cfg(test)] mod tests` beside the code.
- Integration tests are in `<crate>/tests/*.rs`.
- Fixtures are in `tools/rounds/tests/fixtures/<area>/`. A crate under `tools/rounds/crates/<crate>/` reaches them
  through `concat!(env!("CARGO_MANIFEST_DIR"), "/../../tests/fixtures/<area>/...")`. `nvos` keeps its fixtures in
  `tools/nvos/tests/fixtures/` and uses `concat!(env!("CARGO_MANIFEST_DIR"), "/tests/fixtures/...")`.
- Tests write only below `std::env::temp_dir()`. The gate points that at the job's scratch directory.
- A test does not use the network, Edi or a guest. Live checks are `rounds` commands, not tests.

Lints are set in `[workspace.lints]`, and every crate sets `[lints] workspace = true`:

```toml
[workspace.lints.rust]
unsafe_code = "deny"            # allowed only in the two files named in 1.4, each with #![allow(unsafe_code)]
unsafe_op_in_unsafe_fn = "deny"
[workspace.lints.clippy]
undocumented_unsafe_blocks = "deny"   # every unsafe block carries a `// SAFETY:` comment stating the invariant
all = { level = "deny", priority = -1 }
```

Warnings are errors. `-D warnings` is passed in `CARGO_ENCODED_RUSTFLAGS` (1.5), and the gate also runs
`cargo clippy ... -- -D warnings`. Lint levels in `[workspace.lints]` apply only to member crates. Cargo caps lints
for vendored dependencies, so they are unaffected either way.

The gate (suites `tool-lint` and `tool-tests`, 6.4) runs these commands:

- `cargo fmt --check`;
- `cargo clippy --offline --locked --all-targets --target <t> -- -D warnings`, for each of the two targets;
- `cargo test --offline --locked --target x86_64-unknown-linux-musl`, which covers every crate except `rounds-runner`;
- `cargo test --offline --locked -p rounds-runner --lib --target x86_64-unknown-linux-musl`, for the
  platform-independent parts of the runner, which are under `cfg(not(windows))` test shims.

### 1.2 Targets and why

| Output | Target triple | Linker | Why |
|---|---|---|---|
| `rounds`, `nvos` | `x86_64-unknown-linux-musl` | rustc default (self-contained musl CRT objects from `rust-std`) | Static binary. The same file runs on `aiswarm` and on Edi, whose userland and glibc version we do not control. |
| `rounds-runner.exe` | `x86_64-pc-windows-gnu` | `x86_64-w64-mingw32-gcc` (GCC 16 posix, binutils 2.47, installed) | The `-msvc` target needs the MSVC CRT import libraries (`msvcrt.lib`, `vcruntime.lib`, `ucrt.lib`). This machine does not have them. `tmp/toolchains/windows-10.0.26100.0` contains SDK and WDK headers and kernel libraries only, and we cannot fetch or redistribute Visual Studio libraries. mingw-w64 is installed, and `rust-std` for `windows-gnu` ships its own CRT start objects. |

**Windows import allowlist.** PT-02 checks with `x86_64-w64-mingw32-objdump -p rounds-runner.exe` that the runner
imports only these DLLs (case-insensitive):

- `KERNEL32.dll`, `ADVAPI32.dll`, `USERENV.dll`, `WTSAPI32.dll`;
- `USER32.dll`, `GDI32.dll` (screen capture, 9.4);
- `ntdll.dll`, `bcryptprimitives.dll`, `msvcrt.dll`, `WS2_32.dll`, `api-ms-win-core-synch-l1-2-0.dll`.

A new import needs a contract change. `libwinpthread-1.dll` and `libgcc_s_seh-1.dll` MUST NOT appear. Event logs,
driver install, device queries and traces use in-box Windows programs (9.4), so `SETUPAPI`, `CFGMGR32`, `NEWDEV` and
`WEVTAPI` are not imported. The mingw default C runtime is `msvcrt` (`-lmsvcrt` in the GCC specs), so `msvcrt.dll`
on the list is expected.

**Linux static check.** The musl target builds static PIE executables by default (`crt-static-default` and
`static-position-independent-executables` in its target spec). PT-02 checks two things:

- `readelf -d <binary>` lists no `NEEDED` entry;
- `file <binary>` reports `static-pie linked`.

### 1.3 Toolchain pin

`tools/rust-toolchain.toml`:

```toml
[toolchain]
channel = "1.100.0"
profile = "minimal"
components = ["rustfmt", "clippy"]
targets = ["x86_64-unknown-linux-musl", "x86_64-pc-windows-gnu"]
```

The project-local Rust toolchain is installed (decision D1, section 15):

```
W/tmp/toolchain/rust-1.100.0/rustup/          RUSTUP_HOME: toolchain 1.100.0 minimal + rustfmt, clippy;
                                              rust-std for x86_64-unknown-linux-gnu, -linux-musl, x86_64-pc-windows-gnu
W/tmp/toolchain/rust-1.100.0/MANIFEST         one line per file: "<sha256>  <mode>  <relpath>"; mode is 3 octal
                                              digits; relpath relative to rust-1.100.0/; sorted by relpath, C locale
W/tmp/toolchain/rust-1.100.0/MANIFEST.sha256  one line: the SHA-256 of MANIFEST = the Rust toolchain digest
                                              (33755cbf7411d8bbff756191f472ef94f7a2370593623e53262aa7e44eb4fb13)
```

- Every cargo invocation, by builders and by the tool, uses `RUSTUP_HOME=W/tmp/toolchain/rust-1.100.0/rustup`,
  `RUSTUP_TOOLCHAIN=1.100.0` and a per-job `CARGO_HOME`.
- Nothing installs into this directory or into `/root/.rustup`.
- The processes run as root, and root ignores file modes. Read-only is therefore enforced by verification, not by
  permissions. `rounds toolchain verify rust-1.100.0` recomputes every line of `MANIFEST`, checks that no file outside
  `MANIFEST` exists (except rustup's transient directories, 4.4), and compares the digest with `MANIFEST.sha256`. The tool runs this check before every tool build
  (`self install`, suites `tool-lint`/`tool-tests`) and refuses (2) on a mismatch:
  `refused: toolchain rust-1.100.0 modified: <relpath>`.

### 1.4 Vendoring, crates and `unsafe`

- `cargo vendor --versioned-dirs vendor/` output (at `tools/vendor/`) is committed. `tools/.cargo/config.toml`
  replaces `crates-io` with `vendored-sources` (`directory = "vendor"`).
- Every build and test runs with `--offline --locked`. Commands in this note always include both flags.
- **Approved crates**, with their dependency trees:
  - `serde` with `derive`, and `serde_derive`;
  - `serde_json`;
  - `toml`;
  - `sha2`;
  - `libc` (approved by the PT-01-2 review and the owner): std has no `statvfs` and no `kill` of a process group. The
    tool needs both, for disk limits (8.6, 8.7) and for killing a whole step (8.3, 8.4). `libc` is already vendored
    and locked as a transitive dependency, so adding it adds only a `Cargo.lock` edge;
  - `regex-syntax` 0.8 and `regex` 1.x (v7, PT-20-1 review finding 9c), with `regex`'s dependency tree
    (`regex-automata`, `aho-corasick`, `memchr`): the test-manifest patterns (6.9) are validated with `regex-syntax`
    and matched with `regex::bytes`, so validation and verdict share one dialect; a hand-written engine would be a
    second, untested dialect. Both are declared in `[workspace.dependencies]` of `tools/Cargo.toml` with default
    features, and `Cargo.lock` holds one `regex-syntax` (the one `regex` uses). `#![forbid(unsafe_code)]` holds in
    `regex-syntax`; the other three contain `unsafe` internally, which the workspace rule (no `unsafe` in our own
    code) does not cover.
  - `roxmltree` 0.20.0, default features (v7.2, PT-39): the Vulkan generators (4.18) read the 3.3 MB `vk.xml` and its
    supplement as a read-only tree with element order, attributes and text, as the legacy `ElementTree` code does; a
    hand-written XML reader would be an untested second parser. It has no dependencies and is
    `#![forbid(unsafe_code)]`. Only `rounds-core` uses it. PT-39 vendors exactly 0.20.0 (`tools/vendor/roxmltree-0.20.0/` with
    `.cargo-checksum.json` and the `Cargo.lock` entry), from a `.crate` copied into its run directory and checked
    against the crates.io index checksum (never by writing to `/root/.cargo`; if no verifiable copy exists, the
    coordinator fetches one), and shows both properties (`Cargo.lock` edges, the crate's `lib.rs`) and
    `cargo build --offline --locked`; if either property does not hold, PT-39 stops and reports.
- **Not approved**, with the replacements to use:
  - `clap`: the grammar in section 4 is fixed and exit code 64 must be exact, so `rounds-core::args` is a small
    hand-written parser.
  - `windows-sys`/`windows`: the runner declares the few Win32 functions it needs in `rounds-runner/src/win32.rs`, which
    avoids vendoring a very large crate.
  - `chrono`/`time`: `rounds-core::time` formats RFC 3339 UTC from `SystemTime`.
  - `tokio`/async: threads and blocking I/O only.
  - `flate2`/`png`: the screenshot PNG uses stored (uncompressed) deflate blocks, with CRC-32 and Adler-32 implemented
    in `rounds-core::png`.
- Any other crate needs a one-line justification in the handoff and a changelog line in this note.
- **`unsafe` is allowed in exactly two files.** Each has `#![allow(unsafe_code)]` at the top, and every block carries
  a `// SAFETY:` comment stating the invariant.
  - `tools/rounds/crates/rounds-core/src/sys_unix.rs`, under `cfg(unix)`. It calls exactly two `libc` functions
    (`statvfs`, `kill`), each behind a safe wrapper. Nothing else in the workspace calls `libc` directly.
    - `statvfs(path) -> {free_bytes, total_bytes}`.
    - `kill_group(pgid: i32, sig) -> Result<(), Errno>`, which calls `kill(-pgid, sig)`. It MUST return an error
      without calling `kill` when `pgid <= 1`, because `kill(-1, sig)` signals every process. Its `// SAFETY:`
      comment states that invariant, and a unit test covers `pgid` values 1, 0 and −5. Signal 0 is not used
      (v7.2 revision 3, N4: v7.2 r2 had allowed it for 9.8; 8.3 b and 9.8 test groups through `/proc`).
    - `raise_self(sig)` (v7.2 r2, the recorder of 9.8), which calls `kill(pid, sig)` with `pid` from
      `std::process::id()` (no `getpid` call); the same `kill` function, on the process's own PID only.
    - Another call (for example `getpgid` or `setsid`) needs a changelog line here that names its use.
  - `tools/rounds/crates/rounds-runner/src/win32.rs`, under `cfg(windows)`. It holds the Win32 declarations and calls.
  - Brief-common rule 3 carries the same limits.
- `flock` uses `std::fs::File::lock` (stable since Rust 1.89). Every step the tool starts gets its own process group
  with `std::os::unix::process::CommandExt::process_group(0)`, so its `pgid` equals the child's PID. Nothing
  daemonises, so `setsid` is not used.

### 1.5 Build settings and output paths

`[profile.release]`: `codegen-units = 1`, `lto = "fat"`, `opt-level = 2`, `debug = 0`, `strip = "symbols"`,
`panic = "abort"`, `incremental = false`.

`CARGO_ENCODED_RUSTFLAGS`, when set, replaces every `rustflags` from `.cargo/config.toml`. The tool and builders
therefore pass the **complete** per-target flag set in `CARGO_ENCODED_RUSTFLAGS`, one cargo invocation per target.
The values are joined with the 0x1f separator.

**This table is authoritative.** The `rustflags` in `tools/.cargo/config.toml` on main (`[build]` and per target) are
fallbacks for a bare `cargo build` without the variable. The tool always sets the variable, so it never uses them.
The fallback musl set adds `-C target-feature=+crt-static`. The musl target is static by default, and the PT-01-2
review measured identical `rounds`/`nvos` bytes with and without it. The config also carries `[source]` and
`[target.x86_64-pc-windows-gnu] linker = "x86_64-w64-mingw32-gcc"`, which the tool relies on.

| Target | Flags, in this order |
|---|---|
| `x86_64-unknown-linux-musl` | `-D` `warnings` `--remap-path-prefix=<T>=/tools` `--remap-path-prefix=<CARGO_HOME>=/cargo` |
| `x86_64-pc-windows-gnu` | `-D` `warnings` `-C` `target-feature=+crt-static` `-C` `link-arg=-static` `-C` `link-arg=-Wl,--no-insert-timestamp` `--remap-path-prefix=<T>=/tools` `--remap-path-prefix=<CARGO_HOME>=/cargo` |

- `<T>` is the absolute path of the `tools/` directory of the checkout being built, without a trailing slash.
- The remap target strings `/tools` and `/cargo` end up in the binary bytes. They MUST be exactly these strings.
- The gate's `tool-lint` suite checks the effective flags. It runs `cargo build -v` and compares every
  `rustc` line's flags for workspace crates with this table.
- `SOURCE_DATE_EPOCH=0` for tool builds. Driver builds are in 8.5.

Output paths. Nothing is ever written below `W/src/`.

| What | Path |
|---|---|
| Builder runs (PT-02 and later tool cards) | `CARGO_TARGET_DIR=W/tmp/runs/<lane>/<run-id>/target`, `CARGO_HOME=W/tmp/runs/<lane>/<run-id>/cargo-home` |
| Tool jobs that build the tool (gate suites, `self install`) | `W/tmp/jobs/<job-id>/scratch/target`, `.../scratch/cargo-home` |
| Installed tool | `W/tmp/tool/<tool-id>/`: `rounds`, `rounds-runner.exe`, `nvos`, `MANIFEST.json`, `config/` (1.6). Files and directories are mode 0555 (0444 for `config/` files and `MANIFEST.json`). |
| Current tool | `W/tmp/tool/current`, a symlink to `<tool-id>`. It is replaced atomically by renaming a new symlink over it. |
| Tool on Edi | `/usr/local/libexec/rounds/<tool-id>/rounds` and `/usr/local/libexec/rounds/current` (symlink). The old tool stays at `/usr/local/sbin/vgpu-rounds` until PT-43. |

`<tool-id>` is the Git tree ID of the repository subtree `tools` at the commit the tool was built from
(`git rev-parse <commit>:tools`). It covers the workspace, the vendored crates, the configuration and this note.
`MANIFEST.json` (`rounds.tool/1`) records `tool_id`, `commit`, `rust_toolchain` (digest), and the `sha256` and `bytes`
of each binary and each `config/` file.

`--version` prints `dev` instead of a tool ID when the binary was not built by `self install`. `self install` passes
the tool ID and commit as the build-time environment variables `ROUNDS_TOOL_ID` and `ROUNDS_TOOL_COMMIT`, which are
read with `option_env!`. Builder runs leave them unset, so their bytes differ from installed bytes only in these
strings.

**Determinism check (PT-02).** Build twice, from clean clones in two different directories under the run directory,
and compare the three binaries with `cmp`. Both builds must pass.

### 1.6 Where the installed tool reads its configuration

`self install <commit>` copies these files from the mirror at `<commit>` into `tmp/tool/<tool-id>/config/`. It uses
`git archive`, so nothing is checked out. The installed layout is flat, with these exact names:

| Repository path at `<commit>` | Installed path |
|---|---|
| `tools/rounds/config/rounds.toml` | `tmp/tool/<tool-id>/config/rounds.toml` |
| `tools/rounds/config/timeouts.toml` | `tmp/tool/<tool-id>/config/timeouts.toml` |
| `tools/rounds/gate.toml` | `tmp/tool/<tool-id>/config/gate.toml` |
| `tools/rounds/risk.toml` | `tmp/tool/<tool-id>/config/risk.toml` |
| `tools/rounds/bases/<name>.toml` | `tmp/tool/<tool-id>/config/bases/<name>.toml` |

Wherever this note writes `config/<file>`, it means this installed path.

- The tool reads its own configuration only from `tmp/tool/<tool-id>/config/` of the running binary. It never reads it
  from `W/src` or from a candidate tree.
- In particular, `risk.toml` and `gate.toml` are never read from the candidate tree, so a candidate cannot lower its
  own class or drop a suite. A candidate's edit to these files takes effect only after it is merged and the tool is
  reinstalled.
- Tree data are read from the tree being worked on, at the resolved tree ID: `windrivers2/profiles.toml`,
  `windrivers2/tests/*.test.toml`, `changes/<card>/` and `tools/rounds/migration.toml`.
- Nothing is cached between commands.

## 2. Identifiers and keys

| Name | Form | Regex | Notes |
|---|---|---|---|
| tree ID | Git tree of the whole repository | `^[0-9a-f]{40}$` | What every build, gate and review binds to. |
| commit | Git commit | `^[0-9a-f]{40}$` | Recorded alongside a tree, never used as a key. |
| card | board card number | `^[1-9][0-9]{0,5}$` | e.g. `443`. Printed `#443`. |
| profile | profile name | `^[a-z][a-z0-9-]{0,39}$` | From `windrivers2/profiles.toml` (6.6). |
| driver toolchain digest | SHA-256 of a driver toolchain MANIFEST | `^[0-9a-f]{64}$` | PT-07 (4.4). |
| Rust toolchain name | `rust-<version>` | `^rust-[0-9]+\.[0-9]+\.[0-9]+$` | 1.3. Its digest is in `MANIFEST.sha256`. |
| artifact key | SHA-256 of the key text | `^[0-9a-f]{64}$` | 2.1 |
| job ID | `<kind>-<yyyymmddThhmmssZ>-<8 hex>` | `^(build\|gate\|run\|merge\|base\|child\|self)-[0-9]{8}T[0-9]{6}Z-[0-9a-f]{8}$` | Unique. `kind` equals the result kind (6.1). `self` is `self install`. PT-15's runtime tests use the extra kind `test` (`JobKind::Test`, result kind `test` with an empty block), which exists only under `#[cfg(test)]`; the production regex above does not accept it. Kill and recovery tests need the job in a second process: the test re-executes its own unit-test binary (`std::env::current_exe()`, with `--exact <helper test name> --nocapture` and an environment variable naming the job) as the job process, so the `#[cfg(test)]` items exist on both sides. |
| slot | `c01`..`c04` | `^c0[1-4]$` | Domain `vgpu-round-<slot>`. The builder `c00` is not a slot. It appears only inside `rounds host base build`. |
| base ID | `b` + 4 digits | `^b[0-9]{4}$` | From the Edi ledger. |
| queue ref | `refs/queue/<card>/<n>` | `^refs/queue/[1-9][0-9]{0,5}/[1-9][0-9]{0,3}$` | `n` counts up per card from 1. |
| WIP ref | `refs/wip/<card>-<n>/<tree-id>` | `^refs/wip/[1-9][0-9]{0,5}-[1-9][0-9]{0,3}/[0-9a-f]{40}$` | 4.0 |
| review ID | `<tree-id>/<n>` | `^[0-9a-f]{40}/[1-9][0-9]{0,3}$` | `n` counts up per tree from 1. |
| reference capture key | SHA-256 of the capture key text | `^[0-9a-f]{64}$` | 2.2 |
| snapshot key | SHA-256 of `rounds-snapshot v1\nartifact <key>\nbase <base-id>\n` | `^[0-9a-f]{64}$` | PT-25 |
| test name | manifest name | `^[a-z0-9][a-z0-9_-]{0,63}$` | Unique across `windrivers2/tests/*.test.toml`. |
| suite case | `<suite>::<case>` | `^[a-z0-9-]+::[A-Za-z0-9_.:-]+$` | Gate case identity (6.4). |

### 2.1 Artifact key

The key is the SHA-256 of this UTF-8 text. Each line ends with `\n`, and there are no other bytes:

```
rounds-artifact-key v1
tree <tree-id>
profile <profile-name> <profile-digest>
toolchain <driver-toolchain-digest>
recipe <BUILD_RECIPE>
```

- `profile-digest` is the SHA-256 of the canonical profile text: `name=<n>\nrisk=<class>\n`, then one
  `switch <NAME>=<value>\n` line per declared switch, sorted by NAME in byte order. The description is excluded.
  - Only *declared* switches count. Makefile defaults are not part of the profile. They are fixed by the tree, which is
    already in the key.
- `BUILD_RECIPE` is a positive integer constant in `rounds-core::build`. It starts at `1`.
  - It MUST increase whenever the tool changes how it calls the build: the make argv, the environment (8.5), the
    selection of test programs (6.9), or the packaging or ISO steps.
  - PT-09 pins a golden test of the generated make argv and environment for a fixed tree, profile and toolchain. A
    change fails that test until the golden file and `BUILD_RECIPE` are updated in the same change.
- Version fields (2.3) are not in the key but are in the bytes. Reproducing a key's bytes therefore needs its
  `versions.jsonl` line, which is never removed (2.3).
- **Build identity (v6, review PT-01-5 R1).** Every byte of a driver build that is not a function of the tree, the
  profile, the toolchain and `BUILD_RECIPE` is a function of one allocation line of `versions.jsonl` (2.3), called the
  build's *identity*. The identity fixes, and nothing else may vary:
  - `WDDM_DRIVER_VER` and the file version (2.3);
  - `SOURCE_DATE_EPOCH` = the Unix time of `<date>T00:00:00Z` (8.5);
  - the catalogue GUID and generation time (4.4 "Deterministic catalogue");
  - the Authenticode signing time `-time <SOURCE_DATE_EPOCH>` (4.4 "Deterministic signing time");
  - the ISO label, the ISO volume dates and every file and directory time in the ISO (4.3 "ISO").

  A normal build of key K uses K's own identity. The `--compare` build of a candidate (4.3) uses the **base key's**
  identity, so that a change that does not touch the driver gives the same bytes. No other build borrows an identity.

### 2.2 Reference capture key (PT-26)

```
rounds-reference-key v1
test-binary <sha256 of the test program>
args <JSON array of the exact reference arguments (6.9)>
windows-build <major.minor.build.ubr>
reference <warp|basic-render>
device <adapter description>|<vendor-id hex4>|<device-id hex4>
session <system|interactive>
```

### 2.3 Version derivation (PT-06)

Version fields are part of the artifact manifest. The tool assigns them when it first builds a key and reuses them on
every rebuild of that key.

- **Registry.** `W/tmp/state/versions.jsonl` has one line per allocation, with fields `seq`, `date`, `n`, `key`,
  `tree`, `profile` and `allocated_utc`. Allocation happens under the lock `versions`. A key already in the registry
  reuses its line.
- **Retention.** `versions.jsonl` is never compacted, rewritten or removed, by `gc` or otherwise. It is the only record
  that lets a key be rebuilt to the same bytes after its artifact is gone.
- **Rule.** `date` is the later of the current UTC date and the greatest `date` already in `versions.jsonl`
  (clock-regression rule, v6: a backward clock correction never produces an earlier date; allocation continues that
  date's counter). `allocated_utc` stays the actual wall-clock time. When the two dates differ, the build result
  carries the infra event `clock-behind-registry` with `detail: {utc_date, registry_date}`. `n` is a per-date
  counter that starts at `N0 = 20000` and increases by 1. Because `SOURCE_DATE_EPOCH` follows `date` (8.5), the
  DriverVer date is never earlier than any file date the tool writes into the package or ISO; Microsoft requires the
  DriverVer date to be "the most recent date of any file in the driver package". The fields are:
  - `DriverVer = MM/DD/YYYY,YYYY.M.D.n` (the version part has no zero padding, matching today's INFs, for example
    `2026.12.3.6437`);
  - file version `YYYY.M.D.n`;
  - ISO label `OSVGPU_<YYYYMMDD>_<n>`, at most 32 characters.
  - The tool passes the version to the build as `WDDM_DRIVER_VER=<MM/DD/YYYY,YYYY.M.D.n>`. That variable is
    tool-owned (6.6).
- **Evidence for N0.** The hand-picked trial numbers in the tree's notes and in `tmp/` evidence go up to
  `2026.11.27.19431` (also `2026.11.28.17531` and the `2026.11.29.160xx` series). Built INFs under `tmp/` go up to
  `.19431`. The latest hand-picked date is 2026-12-03 (`2026.12.3.6437` and `2026.12.3.7380`). Every observed `n` is
  below 20000, so `N0 = 20000` stays clear of every hand-picked number.
- **Ordering.** Windows ranks driver packages by DriverVer date first, then by version. Two keys never share
  `(date, n)`. Microsoft requires each DriverVer version field to be "greater than or equal to zero and less than
  65535" (INF DriverVer directive), so `n` ranges from 20000 to 65534; allocating beyond `n = 65534` on one date is
  refused (2) with `refused: version counter exhausted for <date>` (v6, PT-06-1 question; v5 said 65535).
- **No old-route trials on live slots.** From the first live use (10.2), the old route builds no trial for a guest, so
  no hand-numbered package competes with a registry build. Ranking never decides what runs anyway: the runner always
  installs with the pinned forced installer (9.4 `install`), and the binding check (6.3) proves which binaries are
  loaded. The base recipe (4.12) MUST NOT carry an installed driver package, so a fresh child has none to compete
  with.
- **Reversibility.** `rounds build --which <version>` prints the key and the registry line.

## 3. Directory layout

### 3.1 On `aiswarm`, under `W/tmp/`

The tool owns only the paths in this table. It MUST NOT create anything else under `tmp/`. Old directories
(`lanes/`, `qualification-queue/`, `toolchains/`, `runs/<lane>/`, ...) stay untouched until PT-43.

```
tmp/
  mirror/vgpu-drivers.git/        bare mirror (PT-15). Heads: main. Queue refs: refs/queue/<card>/<n>.
                                  Work-in-progress trees: refs/wip/<card>-<n>/<tree-id> (4.0).
  work/<card>-<n>/                private clones (PT-15), one per `rounds work start`. Path printed on start.
  artifacts/<key>/                published artifacts, read-only (PT-09)
    manifest.json                 6.2
    package/                      signed driver package (INF, CAT, SYS, DLLs, pinned installer)
    tests/                        test programs (*.exe) and their manifests copied from the tree (6.9)
    iso/<label>.iso               install media
    symbols/                      PDBs
    build.log
  artifacts/references/<ref-key>/ reference captures (PT-26): capture.json + files
  toolchain/<digest>/             driver build toolchain, verified by MANIFEST (PT-07, 4.4)
  toolchain/<digest>.verified.json  stat cache of the last verification (4.4); rewritten atomically, not ledgered
                                  (it is a file beside a ledgered directory and is removed with it)
  toolchain/<digest>.partial.<job>/  import staging (ledger kind `toolchain-partial`), renamed when complete
  toolchain/rust-1.100.0/         Rust toolchain (1.3)
  tool/<tool-id>/, tool/current   installed tool (1.5, 1.6)
  cache/cc/<toolchain-digest>/    ccache directory for driver builds (PT-07, decision D8)
  jobs/<job-id>/                  live job state and scratch (3.3). Created at admission, removed when the job ends.
  runs/<job-id>/                  retained result and evidence (7). Kept while referenced (4.14).
  state/                          tool control state (3.2)
  rehearsal/<name>/               a complete rehearsal workspace root for PT-42 (`src/` clone of the mirror with no
                                  push URL, `tmp/`), used only as `--root` (4.0, 13). Ledger kind `work`.
```

- `tmp/runs/` holds the old lane run directories beside the new job directories. Job IDs (section 2) cannot collide
  with the old names, and the tool refuses an existing directory.
- `tmp/migration-helpers/<sha256>/<basename>` holds the preserved helper copies named by the migration ledger (12).
  It is not a tool directory. The tool reads it (`migration check`) and never writes or removes anything in it. It is
  not in the ledger, so `gc` cannot touch it.
- `tmp/cache/cc/` is shared between jobs. This deliberately departs from AGENTS.md's rule that "compiler caches [live]
  inside that run directory". The PT-07 card asks for a shared cache. PT-44 records the deviation in the new AGENTS.md.

### 3.2 `tmp/state/`

| File | Content | Writer |
|---|---|---|
| `ledger.jsonl` | Append-only record of every directory and ref the tool creates or removes under `tmp/`. Events (`op`): `intent`, `created`, `removing`, `removed`, `failed`, `card-done`. Fields: `seq` (int), `ts`, `op`, `kind`, `id`, then `path` or `ref`, then the optional `spec` (object, on `intent` of kind `job`: the **pending result envelope**, below), `keep` (bool, on `failed`: true means recovery leaves the path for the coordinator, 8.3 a), `bytes` (int, on `created` and `removed`, for `gc --report`) and `card` (on `card-done`). `kind` is one of `job`, `run`, `artifact`, `artifact-partial`, `toolchain-partial`, `reference`, `work`, `wip-ref`, `queue-ref`, `tool`, `toolchain`, `mirror`, `cache`. Temporary files are not ledgered (8.1). `gc` acts only on paths and refs named here. | every command, under lock `ledger` |
| (definition) | **Pending result envelope** (v4, PT-15 request 2). The `spec` of a job `intent`, and the content of `state/queue/<job-id>.json`, is a `rounds.result/1` object (6.1) holding every envelope field known at admission or submission: `schema`, `kind`, `job_id`, `created_utc`, `tool`, `caller`, `request` (the parsed argv), `inputs` and `admission` (null while queued), plus `priority` and `submitter` for queued jobs. The fields fixed at the end (`status`, `exit_code`, `summary`, `started_utc`, `finished_utc`, `timings`, `infra_events`, `evidence`, `binding`, the kind block) are absent. Recovery writes a result by adding them, so a pre-start result needs nothing else. | `run`, `queue`, `serve`, every job command |
| `versions.jsonl` | Version registry (2.3). Never removed. | `build` |
| `queue/<job-id>.json` | One file per waiting job (4.9): the pending result envelope (above) plus `queued_utc`. Removed at admission. | `run`, `queue`, `serve` |
| `slots/<slot>.json` | Slot record: `state` (`free`, `leased`, `needs-reset`, `quarantined`), lease job, base, last driver key, `edi_fingerprint` (10.2), quarantine record | scheduler |
| `custody.json` | `rounds.custody/1`: `{schema, taken_utc, agent, reason, edi_seq, slots: [..], builder: "c00"}`, written once by `custody take` (10.2). Guest commands are refused (2) while it is absent. | `custody take` |
| `host.json` | Host-wide state: `admission` (`open`, `stopped`), the stop record (8.8) | scheduler |
| `gate/<cache-key>.json` | Pointer to a gate pass: `{tree, key_text, job_id, status}`. Only `pass` entries are written. | `gate` |
| `reviews/<tree-id>/<n>.json` | Review records (6.5) | `review` |
| `queue-refs/<card>/<n>.json` | `rounds.queue-ref/1`: `{schema, ref, card, n, commit, tree, base_commit, submitter, state, state_reason (nullable), gate_job, reviews: [review_id,...], native_jobs: [job_id,...], merge_job (nullable)}`. `state` is the lifecycle only: `submitting`, `gated`, `merging`, `merged`, `returned`, `withdrawn` (4.6–4.8). Reviews and native runs are separate fields and never change `state`, except a `changes` verdict (→ `returned`). | `submit`, `review`, `run`, `merge` |
| `overrides/<tree-id>.json` | Owner risk override record (PT-14) | `review override` |
| `merge/<merge-job-id>.json` | Merge intent record (4.8, 8.3 e) | `merge` |
| `cards/<card>.json` | Last read board state of a card: `{card, column, read_utc}` (4.14) | `gc`, `result post` |
| `audit.jsonl` | One line per command: time, role, agent, card, job ID, argv, exit code | every command |
| `locks/<name>.lock` | `flock` targets (8.2) | every command |
| `rounds.sock` | `serve` request socket, mode 0600 (4.16) | `serve` |
| `tokens/<token-id>.json` | Role tokens, after PT-32 (5.3) | `serve` |
| `nvos/previews/`, `nvos/approvals/` | 4.17 | `nvos` |

### 3.3 `tmp/jobs/<job-id>/`

The tool creates this directory **at admission**, not at submission. A waiting job exists only as
`state/queue/<job-id>.json`. The creation order is:

1. Append a ledger `intent` (kind `job`).
2. `mkdir`, which is exclusive.
3. Create and lock `job.lock`.
4. Write `job.json` atomically.
5. Append the ledger `created` line.

Steps 1–5 run while the process holds the `scheduler` lock (admission, 8.6) (v7, review PT-01-6 R2).

```
job.lock          flock held by the owning process for the job's lifetime
job.json          the pending result envelope, the state machine (8.3) and `resources` (8.3 f), rewritten atomically
steps.jsonl       one line per step start and end, appended and fsynced. A start line for a step that runs a local
                  process carries {pgid, pid, starttime}: starttime is field 22 of /proc/<pid>/stat, read right
                  after spawn (8.3 b). Before the spawn, a `spawning` line {step, marker} is appended and fsynced;
                  the child gets ROUNDS_STEP=<marker> (= <job-id>:<step index>) in its environment, which its
                  descendants inherit. A host step also carries {edi_slot_lock: true|false} (10.1).
scratch/          TMPDIR=TMP=TEMP=scratch/tmp, WINEPREFIX=scratch/wine, CARGO_HOME, CARGO_TARGET_DIR,
                  build dirs, clones; logs/multicall.jsonl of a build (6.2, v7.2). Removed when the job ends,
                  whatever its status.
```

At the end of the job (v5, review PT-01-4 R1), the tool first stops every step process group that is still running
(a timed-out or cancelled step; normally none), with the group rules of 8.3 b step 1, so nothing writes into the job
directory any more. Then it:

1. rewrites `job.json` atomically with state `done:<status>` and **every end field of the result document** (6.1:
   `status`, `summary`, timings, `infra_events`, `evidence`, the kind block), so that `job.json` alone is enough to
   write `result.json`;
2. moves `steps.jsonl`, then `job.json`, into `tmp/runs/<job-id>/logs/` (each a `rename` on the same file system);
   `logs/job.json` therefore exists only when step 1 is complete and `steps.jsonl` has moved. Step 2 is idempotent
   (v6, review PT-01-5 N6): a source that is already gone while its destination exists is skipped; a source that is
   gone with no destination is `internal` (70);
3. stops Wine (`<toolchain>/bin/wineserver -k` with the job's `WINEPREFIX`, waited for up to 30 s, 8.3 b step 1) if
   the job had a `scratch/wine` copy, and removes `scratch/`. The tool may also stop Wine earlier (for example after a
   Wine step), but this stop at step 3 is never skipped (v6, review PT-15-2 conformance item 3);
4. writes `tmp/runs/<job-id>/result.json` (7.2) by **reading `logs/job.json` back from disk**, never from memory;
   if that file is missing or not in state `done:*`, the process exits `internal` (70), leaves `tmp/jobs/<job-id>/`
   in place and reports it in `status` (recovery then finds it, 8.3 b) (v6, review PT-15-2 conformance item 2);
5. removes `tmp/jobs/<job-id>/`.

Each move and removal is ledgered. Recovery (8.3 b) classifies a dead job by which of these steps completed, so a
kill at any point never rewrites a valid `result.json`. Recovered jobs end through the same steps 1–5.

**Ledger sequences of a job entry (v6, review PT-15-2 A4).** A job's ledger entry ends in exactly one of two ways:

- `intent, created, …, removing, removed`: the job started (`job.json` was written);
- `intent, failed`: the job never started (8.3 b case 5, or case 1 for a job without `created`). This includes a
  job killed between steps 4 and 5 above: a `job.json` in state `admitted` with no `created` line counts as no
  `job.json` (case 5), and its result carries `tool-recovered` with detail `before-start` (v7.1, reviews PT-01-7 F1
  and PT-15-3 finding 1). The removal of such a directory is covered by the open `intent` (8.3 a) and gets no
  `removing`/`removed` lines.

**One `removed` per entry (v7.1, review PT-15-3 finding 3).** Whoever removes a job directory (the owner's end step
5 or recovery) appends `removed` only if, under the same `ledger` acquisition, the entry's latest line is still
`removing`; otherwise it appends nothing. A removal that finds the path already gone counts as done. No entry
therefore has two `removed` lines.

`status` and `gc` accept both and nothing else; any other sequence is reported as `internal` in `status`.

### 3.4 On Edi

The existing managed root and its rules (`vgpu-rounds-spec.md`) stay. The port uses the same root, ledger format,
`config.json`, control files and audit. Everything the new tool adds under `/mnt/vgpu` is an Edi ledger entry with
`paths`, so the ported `audit` counts it as owned.

| Item | Path | Since |
|---|---|---|
| Managed root, ledger, bases, slots, evidence, dumps | `/mnt/vgpu/...` (unchanged) | existing |
| Custody record | Edi ledger event kind `custody`, id `custody/rounds`, op `created`, with `agent`, `reason`, `slots` and `"tool": "rounds"`. No file. (10.2) | PT-18 |
| Host evidence of a new-tool job | `/mnt/vgpu/evidence/jobs/<job-id>/<slot>/`, Edi ledger kind `evidence`, id `evidence/jobs/<job-id>`. The old layout `evidence/<rid>/<slot>` is for rounds, which the tool does not open after custody (10.2). The ported evidence expiry handles only `r<digits>` names the old way; `jobs/<job-id>/` is removed by `rounds host gc --apply` when aiswarm's `gc` has removed `tmp/runs/<job-id>/` (4.14), which passes the job IDs. | PT-18 |
| Slot child state while leased by the new tool | Edi ledger kind `child`, id `child/rounds/<slot>`, `paths` = `disk.qcow2`, `nvram.fd`, `tpm-state`, `work.qcow2` in the slot directory (first path is the disk, as the old audit expects), plus `slot` and `base` | PT-18 |
| Per-slot host lock | `flock` on the existing ledgered file `/mnt/vgpu/slots/<slot>/slot.json`, opened read-only. No new file. (10.1) | PT-18 |
| Snapshots | `/mnt/vgpu/bases/<base-id>/snapshots/<snapshot-key>/`, Edi ledger kind `snapshot`. They live inside their base's directory, so retiring a base removes them. | PT-25 |
| New tool binary | `/usr/local/libexec/rounds/<tool-id>/rounds`. One or two versions are kept. Deployed by `rounds self deploy-host`. | PT-18 |
| Runner channel socket | libvirt-generated path, read from the live domain XML (`virsh dumpxml` → `channel[target/@name='org.osvgpu.runner.0']/source/@path`) | PT-29 |
| SSH forced command | `command="/usr/local/libexec/rounds/current/rounds host --stdin-argv",no-pty,no-port-forwarding,no-agent-forwarding,no-X11-forwarding` in root's `authorized_keys`, for the tool's key only | PT-32 |
| Host journal | read through `journalctl` (PT-30); nothing is written | PT-30 |
| Read-only input roots | `/mnt/support/` (virtio-win and other support ISOs) | existing |

Slot and builder domain XML keeps what the old tool writes (`vgpu_rounds.py` `domain_xml`):

- the `virtio-serial` controller on bus `0x04`, with the guest agent on port 1;
- `<memballoon model='virtio'><stats period='5'/></memballoon>` on its own root port, bus `0x05`;
- `currentMemory` equal to `memory`.

PT-18 reproduces these byte for byte.

PT-29 adds one channel to slot and builder domains (decision D5). The builder gets it in `base build`'s domain XML;
each slot gets it by `rounds slot define <slot>` (4.11), which redefines the shut-off slot domain:
`<channel type='unix'><source mode='bind'/><target type='virtio' name='org.osvgpu.runner.0'/><address type='virtio-serial' controller='0' bus='0' port='2'/></channel>`.

- It has no `path`, so libvirt generates the socket path under its own directory, as it does for the guest agent.
  `/run/rounds/` is not needed. It is no longer part of D4.
- It adds no PCI function.

## 4. Commands

### 4.0 Global grammar and output

```
rounds --help | --version
rounds [--json] [--root <W>] <command> [<sub>] [args...]
nvos --help | --version
nvos [--json] [--root <W>] <command> [<sub>] [args...]
```

- **`--help` and `--version`** are global flags that take no command.
  - They print to stdout and exit 0.
  - `--help` prints the usage summary: one usage line per command, in the order of this section.
  - `--version` prints one line, `<binary> <crate version> (<tool-id or "dev">)\n`, for example
    `rounds 0.1.0 (3f2a…40 hex)`. With `--json` it prints `{schema:"rounds.version/1", binary, crate_version, tool_id
    (string or null), commit (string or null), rust_toolchain (string or null)}`.
  - A bare `rounds` or `nvos` with no command is a usage error: the usage line goes to stderr, exit 64.
- **`--root`** defaults to `$ROUNDS_ROOT`. Otherwise, when the running binary is `<R>/tmp/tool/<tool-id>/rounds`, it is
  `<R>`. Otherwise the command is refused (2). It is also refused (2) if `<root>/src/.git` or `<root>/tmp` is missing.
  `rounds host` ignores `--root` (10.1).
  - A root other than the running binary's own root `<R>` is a **rehearsal root**, allowed only below
    `<R>/tmp/rehearsal/` (refused (2) elsewhere). There, every `W/` path in this note means the rehearsal root,
    `[merge] push_remote` is treated as `""`, `result post` is off (as `--no-post`), and guest commands are refused (2).
- **Output documents.** With `--json`, stdout is exactly one JSON document followed by `\n`. It is one of these:
  - a result document `rounds.result/1` (6.1), for a job command that ran a job to an end status;
  - a pending document `{schema:"rounds.pending/1", job_id, exit_code: 7, state: "queued"|"admitted"|"running", queue_position (int or null)}`,
    for `--no-wait`, or for `result show` of an unfinished job;
  - an error document `{schema:"rounds.error/1", exit_code, name, reason, usage (string or null), job_id (string or null), detail (object or null)}`,
    for exit 2, 64 and 70 when no result document exists, and for exits 4 and 6 of **non-job** commands (v4, PT-15
    request 1): 4 when an external step of a non-job command times out or fails (`detail: {step, timeout_s or null}`,
    for example `work start`'s mirror fetch), 6 for a `work drop` conflict (`detail: {staged: [..], unstaged: [..],
    untracked: [..]}`). `name` is the exit name (4.1). `usage` is set for 64. `detail` is null unless stated here;
  - the command's listed output object, for non-job commands (each prefixed `rounds.<command>/1` in its `schema`
    field). Every such object carries `exit_code` (int) as its last field. This covers the non-zero exits of non-job
    commands that are verdicts rather than refusals: `migration check` 1 (with `failures: [{check, path, detail}]`),
    `result verify` 3 (with `bad: [{path, expected, actual}]`), `toolchain verify` 2 or 4 (with `mismatches: [..]`) and
    `gc` 4 (with `board_error`).

  Invariant: when the document has an `exit_code` field, the process exit code equals it. A job that reaches an end
  status always prints a result document, never an error document. A job refused before it was created prints an error
  document.
- Without `--json`, stdout is a short human summary. stderr carries progress, then one `refused: <reason>`,
  `usage: <usage line>`, `internal: <reason>` or `error: <reason>` line before a non-zero exit.
- **Caller identity.** Before PT-32, the caller sets the environment variables `ROUNDS_ROLE`
  (`worker|fixer|reviewer|coordinator|publisher|owner`), `ROUNDS_AGENT` (free text, for example `claude opus 5.5 G02`)
  and `ROUNDS_CARD` (card number, optional). After PT-32, the role and subject come from a token (5.3) and the
  variables are ignored.
  - A command the role may not call is refused (2): `refused: role <r> may not call <command>`.
  - Every command appends to `state/audit.jsonl`.
- **Waiting.** Job commands wait for the job to end by default.
  - `--no-wait` hands the job to the scheduler of `rounds serve` (4.16), prints the pending document and exits 7.
  - If `serve` is not running (no listener on `state/rounds.sock`), `--no-wait` is refused (2):
    `refused: no scheduler (rounds serve is not running)`. Nothing is queued in that case.
  - `rounds result show <job>` gives the result later.
- **Resolving `<tree>`.** Wherever a tree is accepted, the argument may be:
  - a 40-hex tree ID;
  - a commit ID, or `main`, resolved in the mirror;
  - a queue ref;
  - `.`, or a work-clone path. This means the index tree of that clone. Unstaged changes are refused as in 4.6 step 1.
    The tool writes the tree, wraps it in a commit whose parent is the clone's base commit, and pushes that commit to
    `refs/wip/<card>-<n>/<tree-id>` in the mirror, so that jobs can fetch it. Retention of WIP refs is in 4.14.

  The tool resolves the argument to a tree ID once and prints both.

### 4.1 Exit codes (all commands, `rounds` and `nvos`)

| Code | Name | Meaning |
|---:|---|---|
| 0 | `ok`/`pass` | Done; for a job, status `pass`. Also `--help` and `--version`. |
| 1 | `fail` | The job ran and its verdict is `fail` (a test or suite failed, a mutant survived, a test passed on base), or a non-job check's verdict is negative (`migration check`, `rounds gen` `differs`/`error`; v7.2). |
| 2 | `refused` | A rule, role, precondition or limit forbade it. Nothing was changed. |
| 3 | `invalid` | The job ran, but its result cannot be trusted: binding mismatch, unrecorded base, stale tree. |
| 4 | `infra` | Infrastructure failure: timeout of an external step, boot failure after retries, host command failure, lost guest, disk limit, tool crash recovery, push failure. |
| 5 | `quarantined` | The slot was quarantined during the job (Xid, foreign change, or uncertain guest state, 8.8). |
| 6 | `conflict` | `merge`: the rebase conflicted or changed the diff. `work drop`: unsubmitted work. |
| 7 | `pending` | Accepted and queued with `--no-wait`, or the job is still running (`result show`). |
| 64 | `usage` | Bad arguments, or no command. The usage line for the command is printed to stderr. |
| 70 | `internal` | A tool bug: a broken invariant or panic. Recorded with a backtrace in the job log when a job exists. |

The old `vgpu-rounds` exit 3 ("domain ended before the agent answered") becomes a retried boot event under PT-27
(4.11). It ends as `infra` (4) only after the retries.

### 4.2 `rounds work` (PT-15)

```
rounds work start <card> [--ref <queue-ref>]   -> {schema:"rounds.work/1", path, card, n, base_commit, base_tree}
rounds work status [<path>]                    -> {schema:"rounds.work-status/1", path, base_commit, head, staged:[..], unstaged:[..], untracked:[..]}
rounds work list                               -> {schema:"rounds.work-list/1", clones:[{path, card, owner, created_utc}]}
rounds work drop <path> [--discard]           -> {schema:"rounds.work-drop/1", path, card, n, discarded: bool, removed_bytes, exit_code: 0}
```

`discarded` is true when `--discard` removed changes that would otherwise have refused the drop. A refused drop (6)
prints the error document of 4.0 with the change lists in `detail`.

- **`start`.** Fetches `main` from `W/src` into the mirror, then clones the mirror into `tmp/work/<card>-<n>/` with
  `--no-hardlinks`. The clone is detached at `main`, or at the queue ref's commit when `--ref` is given (reviewers).
  - `n` is the next free number for that card.
  - The clone's Git config: `user.name`/`user.email` from 5.1, `gc.auto=0`, and a clone-local stash and reflog.
  - The clone has one remote, `origin`, which is the mirror. Its `pushurl` is `rounds-no-push://`, so a plain
    `git push` fails. Only `submit` writes queue refs.
  - The owner of the clone is the caller's `ROUNDS_AGENT` (or token subject). It is recorded in the ledger entry.
  - **Lock scope (v7.1, review PT-15-3 finding 4; replaces v7's "hold `scheduler` through the clone", which made
    every `scheduler` waiter wait a whole clone: 3.6–4.2 s each, about 23.6 s for the last of 8 concurrent starts
    against the 30 s limit).** The reservation has its own lock `work-<card>-<n>` (8.2). Under `scheduler`, `start`
    picks `n`, creates and takes `tmp/state/locks/work-<card>-<n>.lock` (`LOCK_NB`; held means another start took
    that `n`: try `n + 1`), appends the ledger `intent` (kind `work`), and releases `scheduler`. Holding only the
    reservation lock, it then takes `mirror`, then `src-main`, fetches `main` from `W/src`, releases `src-main`,
    clones, configures, appends `created`, and releases `mirror` and the reservation lock. Recovery treats a `work`
    `intent` without `created` like a job (8.3 a): it opens `work-<card>-<n>.lock` without `O_CREAT` and tries
    `LOCK_NB`; held means a live start (skip); free or `ENOENT` means dead, and recovery re-reads the ledger before
    acting (a `created` appended since its snapshot means skip). The lock file is removed (exact path) by `work drop`
    after `removed`, or by recovery after it appends `failed`. The fetch and clone keep their 300 s timeout (8.4).
    Measured on 2026-12-03: a `--no-hardlinks` clone of `W/src` (333 MiB `.git`) takes 0.35 s plus 0.22 s checkout
    (`tmp/runs/PT-01/r7-20261203T1740Z/logs/clone-measure.log`). `work list` takes only `ledger`.
- **`drop`.** Refused (6) when the clone has staged, unstaged or untracked non-ignored changes whose tree is not the
  tree of a submitted queue ref, unless `--discard` is given.
  - It removes exactly `tmp/work/<card>-<n>/`, which the ledger names.
  - It takes `ledger` only around its `removing` and `removed` appends (8.1); the change check (`git status`) and
    the removal run without it (v7.1, review PT-15-3 finding 6).
  - Only the owner of the clone or the `coordinator` may drop it.
- Agents edit files and run `git add <paths>` in their own clone. They never run `git worktree`, `reset`, `clean`,
  `stash` on shared repositories, or `push`.

### 4.3 `rounds build` (PT-05..PT-10)

```
rounds build <tree> --profile <name> [--verify-repro] [--no-wait]
rounds build --compare <base-tree> <tree> [--profile <name>]...    (default: every profile in <tree>)
rounds build --which <version>                                      -> {schema:"rounds.which/1", version, key, registry: {..}}
```

- **Reuse or build.** Returns the published artifact for the key, or builds it under the lock `artifact-<key>`. A
  second requester waits on the lock, then returns the published artifact. An unknown profile name is refused (2).
- **Writes.**
  - `tmp/jobs/<job>/scratch/` while building.
  - On success, `tmp/artifacts/<key>.partial.<job>/` (ledger kind `artifact-partial`), which is renamed to
    `tmp/artifacts/<key>/` and made read-only.
  - `tmp/runs/<job>/result.json` (kind `build`).
  - A registry line in `versions.jsonl`, on the first build of a key.
- **Reuse.** A reuse also writes a `build` result, with `artifact.reused = true` and no compile. It MUST return within
  1 s. A reuse does not verify the toolchain, because nothing is compiled.
- **What is built.** Two `make -C windrivers2` invocations, in this order, with the arguments golden-pinned by
  `BUILD_RECIPE` (2.1):
  1. the package: goal `wddm-trial-package` *alone*, because `Makefile:13–14` rejects any other goal when
     `OSVGPU_TRIAL_IDLE_FAULTS` is set;
  2. the test programs: one goal `../../build/<program>` for every distinct `program` named by a manifest in
     `windrivers2/tests/*.test.toml` of the tree (6.9), in the same `BUILD` directory. The goal is spelled with the
     same relative `BUILD` as the make argument (8.5, v7), never as an absolute path. This invocation is skipped when
     no manifest exists.

  Then the tool builds the ISO (below). Profile switches reach make as command-line arguments `NAME=value` (6.6), as
  do the tool-owned variables (8.5).
- **ISO (v6, review PT-01-5 R1; PT-09).** The tool copies the package directory to `<scratch>/iso-root/wddm/` and
  each test program to `<scratch>/iso-root/tests/<program>` (creating subdirectories for a `program` with `/`,
  6.9). Every file is a copy: a new regular file, never a hard link or symlink (v7, review PT-01-6 N1: `genisoimage`
  shares extents between hard-linked files, measured 120,220 differing bytes against copies). It sets the modification and access time of every file
  and directory below `<scratch>/iso-root/` (the root included) to `SOURCE_DATE_EPOCH`, and runs, from
  `<scratch>`:

  ```
  genisoimage -quiet -J -joliet-long -V <iso label> -creation-date <SOURCE_DATE_EPOCH> -o <scratch>/out.iso iso-root
  ```

  - **Joliet only, no Rock Ridge** (`-r`/`-R` are not passed). Rock Ridge records each file's access and
    status-change times, which the tool cannot fix (the build reads the files, and `ctime` cannot be set). Measured
    on 2026-12-03 (`tmp/runs/PT-01/r6-20261203T1615Z/logs/iso.log`): with fixed times and `-creation-date`, `-J`
    builds one second apart and from different absolute paths and inodes are byte-identical; `-J -r` and `-J -R`
    differ in 17 bytes of directory records. Windows reads the Joliet names.
  - `genisoimage` 1.1.11 (Debian `9:1.1.11-5`) does not read `SOURCE_DATE_EPOCH`. Its `-creation-date <epoch>`
    (Debian addition) sets the creation, modification and effective dates of every volume descriptor; without it,
    those dates are the current time (measured: 6 bytes differ).
  - The arguments are part of `BUILD_RECIPE`'s golden argv (2.1).
- **`--verify-repro`.** Builds the key a second time in a separate scratch directory with a different absolute path,
  with the same identity (2.1) and the same relative `BUILD=../../build` (8.5, v7), and compares every output under
  the rule in 6.2: every file byte-identical. The
  result is `pass` when the outputs are identical and `fail` otherwise.
- **`--compare` (v6, review PT-01-5 R1; PT-10).** For each profile:
  1. the base side is the base tree's key, built or reused as usual (its own identity, allocated if new);
  2. the candidate side is a **compare build**: the candidate tree with the same profile, toolchain and
     `BUILD_RECIPE`, built with the **base key's identity** (2.1: its `WDDM_DRIVER_VER`, `SOURCE_DATE_EPOCH`,
     catalogue GUID and signing time, ISO label). A compare build runs in its own scratch directory, allocates no
     version, is never published as an artifact and is never reused (it uses the same relative `BUILD=../../build`,
     8.5, so its scratch path is in no output); only its file list (`path`, `sha256`, `bytes`, `role`) is kept, in the `compare` block of the result (6.1) and in the evidence file
     `evidence/build/compare-<profile>.json` (7.1);
  3. every shipped file (6.2 `files[]`, the ISO included) is compared byte for byte; no normalisation applies.
     The **gated set** (v7, review PT-01-6 R3) is every file whose `role` is not `test` or `iso`, that is, the
     driver package. `test` files and the ISO are compared and listed too, but each `differs` entry carries `gated`
     (bool), and only `gated: true` entries can fail `default-unchanged` (6.8). The ISO is not gated because it
     contains the test programs; the package files inside it are gated as files.

  A difference is listed per path with both digests and `gated`. The result is `pass`, carrying the `compare` block.
  The gate (6.8 `default-unchanged`) turns a `gated: true` difference in a `gated = true` change into `fail`. Because a change that does not touch
  the driver builds the same bytes under the same identity, this is testable: PT-10's test builds a base tree and a
  candidate that differs only in a non-driver file (for example a file under `tools/`), and expects no difference;
  and a candidate with one changed driver source byte, and expects a difference in `osvgpu-wddm.sys`, the catalogue
  and the ISO; and a candidate that changes only a test program (one byte of a `windrivers2/tests/*.cpp` source
  named by a manifest), and expects `gated: false` differences only (the program under `tests/` and the ISO) and a
  `default-unchanged` pass (v7). The candidate's own artifact (with its own identity) is built separately when something needs it,
  never by `--compare`. The artifacts of the current `main` tree are kept as the usual compare base under the named
  retention exception D7-E1 (4.14).
- **Environment and toolchain.** The tool sets the build environment entirely (8.5). Before every compile, the driver
  toolchain is verified (4.4). A mismatch is refused (2): `refused: toolchain <digest> modified: <path>`.

### 4.4 `rounds toolchain` (PT-07)

```
rounds toolchain import <staging-dir> --system-list <file>   (coordinator) -> {schema:"rounds.toolchain/1", digest}
rounds toolchain verify [<digest>|rust-1.100.0]                            -> 0 if it matches, 2 otherwise
rounds toolchain list                                                      -> {schema:"rounds.toolchain-list/1", toolchains:[..]}
```

The driver toolchain has a copied part and a system part. Both are listed in its `MANIFEST`. `MANIFEST` uses the
format of 1.3, with a first field naming the line kind:

```
file    <sha256>  <mode>  <relpath>          a file copied into tmp/toolchain/<digest>/ (relpath below it)
system  <sha256>  <mode>  <abs path>         a file used in place from the system, hashed (symlinks resolved)
link    <target>          <abs path>         a symlink on the way to a system file, reproduced in the build view
host    -         -       <abs path>         a host file the build may read but whose bytes cannot change outputs (fixed list below), not hashed
```

Lines are sorted by kind, then path. The digest is the SHA-256 of `MANIFEST`. A `system` directory root in the
system list expands to one `system` line per regular file below it.

#### Copied part (`file`)

`toolchain import` copies these from `<staging-dir>` into `tmp/toolchain/<digest>/`:

- `sdk/` and `wdk/`: the SDK and WDK trees, today `tmp/toolchains/windows-10.0.26100.0/{sdk,wdk}` (206 MiB with
  `generate-cat-file/`). Their subdirectories are those named by `make.env` there (8.5 gives the variables).
- `generate-cat-file/`: `gencat.sh`, `generate-cat-file` and `strip-pe-image` (the kit's copy, without `.git/` and
  `test/`).
- `shader-compiler/`, the inputs of the package's compiler staging, in this fixed layout:

  | Path below `shader-compiler/` | Read by `stage_shader_compiler.py` as | SHA-256 for the first import | Source (read-only, under `tmp/runs/`) |
  |---|---|---|---|
  | `build/mesa-nak-windows/src/nouveau/compiler/osvgpu-shader-compiler.dll` | payload (BUILD_ROOT) | `5a9323ede05632b0bb75d2c61bafa34de74fff4e0a765b4d3cc0604594b999e9` | `F280b/20261203T085939Z/compiler/` (built from main after #280, exports ordinal 13 `osvgpu_compile_tessellation_pair`) |
  | `build/mesa-source/docs/license.rst` | notice | `0d1a0472ecc81830e75c20d59b0ea02841e3db21255e0ebad97ab682c54d6615` | `G03/release-357/compiler/mesa-source/` (Mesa 26.3.0) |
  | `build/mesa-source/licenses/**` (7 files, 72 KiB) | notices | as in that tree | same |
  | `vkd3d/COPYING`, `vkd3d/LICENSE`, `vkd3d/AUTHORS` | notices (VKD3D_REPO) | `1f69abfa…`, `dc626520…`, `0ce4d5c7…` | `G01/api-d3d-stream-output-05/deps/vkd3d-repo/` (commit `cf315f98`) |
  | `libvkd3d-shader-1.dll` | payload (VKD3D_DLL) | `3e47384c307e8b913fbd1f0d3971842b4c5e082b4acca093fcafb47d0ef66e90` | `F01/goal7-card382/subrun-20261202-01/smoke/candidate/` |
  | `libgcc_s_seh-1.dll` | payload (GCC_RUNTIME_DLL) | `bdbc26d5c3f3585a245dcf2103e58357e51e96788c3595a3baac48b61b5d7514` | same |
  | `libwinpthread-1.dll` | payload (found by `x86_64-w64-mingw32-gcc-posix -print-file-name=…`) | `6149ed2d8778bcb937711df21ae244b680b63f2dde34bc4be756866fdf033f41` | same |

  Only `license.rst` and `licenses/` of the 430 MiB Mesa tree are copied, because staging reads nothing else from it.
  Measured on 2026-12-03 (`tmp/runs/PT-01/r4-20261203T1300Z`): a `wddm-trial-package` build of base `26ec255bb`
  with exactly this layout produced an `osvgpu-compiler-notices.txt` byte-identical to trial 2800's
  (`2fbf3b09…`, which used the full Mesa tree).
- `wine-base/`, the read-only Wine base prefix that `toolchain import` creates itself (below).
- `SYSTEM-VERSIONS` (below).
- **Not in the toolchain:** `extra.mk` and the `windres` wrapper. `extra.mk` held two switch registrations
  (`override SYS_FEATURE_SWITCHES += OSVGPU_INTERNAL_D3D12`, `override UMD_FEATURE_SWITCHES +=
  OSVGPU_INTERNAL_GPUMMU`) that main now has in `windrivers2/mk/trial-switches.mk:147–197`; it is obsolete. The
  `windres` wrapper only added preprocessor arguments; the tool passes them through `WINRC` (8.5). No toolchain
  input changes compile lines outside the profile digest.

**Runtime DLL decision (architect, v4).** The package ships the trial-proven runtime DLLs above, not the system
mingw copies (`/usr/x86_64-w64-mingw32/lib/libwinpthread-1.dll` `c2285f99…` from `mingw-w64-x86-64-dev` 14.0.0-1,
`/usr/lib/gcc/x86_64-w64-mingw32/16-posix/libgcc_s_seh-1.dll` `d914edf7…`), so that the default package stays
byte-identical to the old route (brief rule 6). Every trial since 2026-11-27, including release 357 and trial 2800,
used `6149ed2d…` and `bdbc26d5…` as its staging **inputs** (the package carries Authenticode-signed copies of them,
whose digests differ, for example trial 2800 `wddm/` `f23f13ec…` and `fc905208…`). `libgcc_s_seh-1.dll` reaches staging as an argument. `libwinpthread-1.dll` is
found by the staging script through `x86_64-w64-mingw32-gcc-posix -print-file-name=libwinpthread-1.dll`, and GCC's
cross driver ignores `LIBRARY_PATH` and `COMPILER_PATH` (measured). The tool therefore answers that one query itself:
the job creates `scratch/bin/x86_64-w64-mingw32-gcc-posix` as a symlink to the running `rounds` binary, and `scratch/bin`
comes first on the build `PATH` (8.5). Invoked under that name (multicall mode `pthread-query`, like `deny-stub` in
6.4), `rounds` does exactly this:

- argv exactly `["-print-file-name=libwinpthread-1.dll"]`: print `<toolchain>/shader-compiler/libwinpthread-1.dll`
  and a newline, exit 0;
- any other argv: print `rounds pthread-query: unexpected call: <argv>` to stderr and exit 127, so an unexpected
  caller fails the build visibly.

No recipe calls `x86_64-w64-mingw32-gcc-posix` by name except the staging script (`Makefile` and `mk/` checked on
the base; `WINRC` names the toolchain copy by absolute path, 8.5). This is compiled tool code with a unit test, not a
wrapper script. It is removed when the staging script is ported (its ledger owner) and the port reads the path
directly.

**Shader compiler DLL and the tree.** `osvgpu-shader-compiler.dll` is built from `windrivers2/src/compiler/**` and
`src/shader.c` of the tree plus Mesa, outside the driver build (meson, Rust, 430 MiB of source). The toolchain pins a
prebuilt DLL. The staging script checks its exports against `REQUIRED_EXPORTS`, so a tree whose compiler ABI moves
past the pinned DLL fails the package build (status `fail`, as the old route would). Moving the DLL forward is a new
`toolchain import` by the coordinator with a rebuilt DLL and its source recorded. Building the compiler inside
`rounds` is not in any card's scope; the coordinator may open one.

#### System part (`system`, `link`, `host`)

These files are used in place, because the distribution owns them. `--system-list` names absolute paths of programs,
single files and directory roots.

**Library closure (v5, review PT-01-4 S2).** `toolchain import` adds the shared-library closure of **every ELF file
of the system part**: programs, single files, and every regular file below a directory root (Python's
`lib-dynload/*.so`, `ossl-modules/*.so`, Wine's `x86_64-unix/*.so`, `gconv/*.so` and the rest), not only programs.
The tool computes it itself, without `ldd` or the loader: `rounds-core::toolchain::elf` reads the ELF64
little-endian header, `PT_DYNAMIC`, `DT_NEEDED`, `DT_RUNPATH` and `DT_RPATH`, and resolves each needed name in this
order: `DT_RUNPATH` (or `DT_RPATH` when there is no `DT_RUNPATH`) with `$ORIGIN` expanded; then the fixed
directories `/usr/local/lib/x86_64-linux-gnu`, `/usr/local/lib`, `/usr/lib/x86_64-linux-gnu`, `/usr/lib`; then the
needing file's own directory (Wine's unix modules need `ntdll.so` from their own directory, which the running loader
already has). The closure is transitive. Each resolved library becomes a `system` line (its real path) plus `link`
lines for the symlinks on the way. A needed name that does not resolve makes import refuse (2), naming the file and
the name. Measured on 2026-12-03 (`tmp/runs/PT-01/r5-20261203T1555Z/logs/v5-viewlist.json`): 447 ELF files in the
v5 system part; the program-only closure has 34 libraries, the all-ELF closure 201, none unresolved. 167 libraries
are added only by the all-ELF closure (`logs/v5-closure-extra.txt`), for example `libsqlite3.so.0` (Python's
`_sqlite3`) and `gconv/libJIS.so` (v6, review PT-01-5 N1: `libbz2` and `liblzma` are already in the program closure
through `genisoimage` → `libmagic`). The 201 include every library of the reviewer's list of 157
(`tmp/runs/REVIEW-PT/PT-01-4/r1-20261203T1530Z/logs/module-deps-outside-program-closure.txt`). Libraries that a
program only `dlopen`s by name (Wine's optional font, sound, display and TLS libraries) are not in the closure and do
not exist in the view; the Wine measurement below passes without them.

- **Programs** (measured as executed by a `wddm-trial-package` build of base `26ec255bb` on 2026-12-03, plus the
  programs other goals and the tool suites need):
  - build: `make`, `dash` and `sh` (`/bin/sh` → `dash`; v5, needed by every recipe and by Wine's wrapper scripts),
    `bash`, `basename`, `cat`, `cmp`, `cp`, `cut`, `dirname`, `env`, `getopt`,
    `mkdir`, `mv`, `rm`, `sed`, `sha1sum`, `sha256sum`, `sort`, `tee`, `tr`, `wc`, `test`, `printf`, `true`, `false`;
  - compilers: `clang`, `clang++`, `lld-link` (`/usr/lib/llvm-21/bin/{clang,lld,llvm-readobj}` resolved), host `gcc`,
    `g++`, `cc` and `ld` (`/usr/bin/x86_64-linux-gnu-gcc-16` and `/usr/bin/x86_64-linux-gnu-ld.bfd` resolved);
    `x86_64-w64-mingw32-{gcc,g++,gcc-posix,g++-posix,as,ld,ld.bfd,objdump,strip,windres}` and the same set for
    `i686-w64-mingw32-`;
  - signing and packaging: `openssl`, `osslsigncode`, `genisoimage`, `isoinfo`, `isovfy`;
  - `python3` (`/usr/bin/python3.14`) until PT-43; `ccache`;
  - Wine (v5, review PT-01-4 S3, measured below): `wine`, `wineserver`, `wineboot`, and the names Debian's wrapper
    chain runs by `PATH`: `wine-stable`, `wine64-stable`, `wineserver-stable`. The chain is `wine` →
    `/etc/alternatives/wine` → `/usr/bin/wine-stable` (`sh -e`, sources `/usr/lib/wine/wine-prefix`) →
    `/usr/bin/wine64-stable` (`sh -e`) → `/usr/lib/x86_64-linux-gnu/wine/wine`; `wineserver` →
    `wineserver-stable` (sources `wine-prefix`) → `/usr/lib/wine/wineserver64` →
    `/usr/lib/x86_64-linux-gnu/wine/wineserver`; `wineboot` → `/etc/alternatives/wineboot` → `wineboot-stable` →
    `/usr/libexec/wine/apploader` (`sh -e`, runs `basename`, `cut`, then `exec wine-stable` by `PATH` name). Every
    link on the way is a `link` line; `apploader` and the three `*-stable` scripts are `system` lines.
  - `cc` and `ld` are also what Rust's musl target links through (1.2). The reviewer measured `linker 'cc' not
    found`, then `cannot find 'ld'`; with `cc` and `ld` alone next to the Rust `bin/`, a musl build links (measured
    again in this run). The tool suites therefore use this toolchain's `bin/` (8.5).
- **Directory roots** (hashed file by file): `/usr/lib/gcc/x86_64-w64-mingw32/16-posix/`,
  `/usr/lib/gcc/i686-w64-mingw32/16-posix/`, `/usr/x86_64-w64-mingw32/`, `/usr/i686-w64-mingw32/`,
  `/usr/share/mingw-w64/` (the mingw headers the `include/` symlinks point to), `/usr/lib/llvm-21/lib/clang/`
  (clang's resource directory), `/usr/lib/python3.14/` (without `__pycache__/` and `site-packages/`),
  `/usr/include/vulkan/` and `/usr/include/vk_video/` (`libvulkan-dev` 1.4.363.0; `VULKAN_HEADERS=/usr/include`
  reaches nothing else, measured), `/usr/lib/x86_64-linux-gnu/gconv/` (charset modules that `cc1` and `windres`
  load), `/usr/lib/x86_64-linux-gnu/ossl-modules/`, `/usr/lib/x86_64-linux-gnu/wine/`, `/usr/share/wine/`.
- **Data files read by absolute path** (single `system` lines):
  - `/usr/share/doc/gcc-mingw-w64-base/copyright` (`87eb47f8…`) and `/usr/share/doc/mingw-w64-x86-64-dev/copyright`
    (`43270e85…`): copied into the shipped `osvgpu-compiler-notices.txt` by `stage_shader_compiler.py:78,84`, which
    skips a missing one *silently*;
  - `/usr/share/vulkan/registry/vk.xml` (`VK_REGISTRY`, the `VK_REGISTRY ?=` line, `Makefile:1560` at `0baec4d00`, goal `vulkan-unsupported-table`);
  - `/etc/ssl/openssl.cnf`, `/etc/ssl/certs/ca-certificates.crt` (read by `openssl`/`osslsigncode`);
  - `/usr/lib/locale/locale-archive`, `/usr/share/zoneinfo/Etc/UTC`;
  - `/usr/lib/python3/dist-packages/distutils-precedence.pth` and `/usr/lib/python3/dist-packages/_distutils_hack/`
    (Python's `site` reads them; Python runs without `-I` in recipes) until PT-43;
  - `/usr/lib/wine/wine-prefix` (v5: sourced by `wine-stable` and `wineserver-stable`).
- **Wine measurement (v5, S3).** Recorded in `tmp/runs/PT-01/r5-20261203T1555Z/logs/`: first unrestricted with
  fanotify (`wine-opens.txt`, `wineboot --init` with the 8.5 overrides, then `make test-umd` with
  `WINDOWS_TEST_RUNNER=wine`, both exit 0), then in a `bwrap` view generated from the v4 list and from this list
  (`view-v4.log`, `view-v5.log`, `test-umd-view-v5.log`). With the v4 list, `wineboot` is not found (exit 127) and
  `wineserver` cannot source `wine-prefix`. With this list, `wineboot --init`, `wineserver --wait` and `make test-umd`
  exit 0, and the test prints the same results as unrestricted (only timestamps and the build path differ). Files Wine
  opened unrestricted but which are **deliberately absent** from the view: fontconfig configuration and fonts
  (`/etc/fonts/`, `/usr/share/fontconfig/`, `/usr/share/fonts/`, `/var/cache/fontconfig/`), `/etc/hosts`,
  `/etc/host.conf`, `/etc/resolv.conf`, `/run/udev/data/*`, `/var/lib/dbus/machine-id`, `/usr/share/mime/globs` and
  the `dlopen`-only libraries; Wine runs without them, and `Fontconfig error: Cannot load default config file` on
  stderr is expected. `/tmp` is not needed (Wine 11's server directory is under `$TMPDIR`).
- **Absolute paths in the Makefile.** `-I/usr/x86_64-w64-mingw32/include/ddk`, `WIN_KERNEL32_IMPORT` and
  `/usr/x86_64-w64-mingw32/lib/libmsvcrt.a` (`Makefile:138–326`) are inside the mingw root above.
- **`link` lines.** The merged-`/usr` links `/bin → usr/bin`, `/sbin → usr/sbin`, `/lib → usr/lib`,
  `/lib64 → usr/lib64`, the ELF interpreter link `/usr/lib64/ld-linux-x86-64.so.2`, the `/etc/alternatives/*` links
  that resolve listed programs, and every other symlink met while resolving a listed path.
- **`host` lines** (fixed list, nothing else may be `host`): `/etc/ld.so.cache`, `/etc/passwd`, `/etc/group`,
  `/etc/nsswitch.conf`. They are read (by the loader and by `getpwuid` in Python and OpenSSL) but cannot change
  outputs, and they change for reasons unrelated to the build.
- `SYSTEM-VERSIONS` in the copied part records, per program, `"<abs path>  <version line>"` (`<prog> --version`,
  first line; `openssl version` for `openssl`), sorted. GNU make ≥ 4.4 is required (`mk/check-host-test.mk` relies on
  4.4 passing command-line variables to `$(shell)`); `toolchain import` refuses an older make.

#### Required content

`toolchain import` refuses (2) a staging directory or system list that lacks any of: the copied paths above (the
`shader-compiler/` table exactly, with the listed digests unless `--shader-compiler-note <text>` records why they
differ), every program in the list above, `cc`, `ld`, both mingw copyright files, both Vulkan header roots, `vk.xml`,
`/etc/ssl/openssl.cnf` and `/usr/lib/wine/wine-prefix`, or whose library closure has an unresolved name. The refusal
names each missing path. This catches a missing *file*, not only a missing
program.

#### The build view (every driver build and driver gate suite)

`PATH` restriction alone finds missing programs only. Every process that uses the driver toolchain (driver builds,
4.3; gate suites with `needs` other than `rust`; the completeness proof) therefore runs inside a file-system view in
which **only manifest entries exist**:

```
bwrap --die-with-parent --unshare-net --unshare-ipc --unshare-uts --proc /proc --dev /dev
      --symlink <target> <p>     for every `link` line outside a root, shallowest path first
      --ro-bind <root> <root>    for every directory root (one bind per root)
      --tmpfs <dir>              for every excluded directory below a root (v5: each `__pycache__/` and
                                 `site-packages/` below /usr/lib/python3.14/), so excluded files do not exist
      --ro-bind <p> <p>          for every `system` and `host` path that is not below a root
      --ro-bind <toolchain> <toolchain>
      --ro-bind <rounds-exe> <rounds-exe>   the running `rounds` binary (v5, R2)
      --bind <scratch> <scratch> --bind <tmp/cache/cc/<digest>> <same>
      --chdir <scratch>/src/windrivers2 -- <command>
```

- `bwrap` is `/usr/bin/bwrap` from `bubblewrap` 0.13.1 (installed). It is itself a `system` line, run outside the
  view. The argument list is generated by `rounds-core::toolchain::view_args`, passed on a file descriptor
  (`--args <fd>`), and golden-tested. No `--new-session`: the step's process group (3.3, 8.3 b) contains `bwrap`
  and everything below it.
- **The `rounds` binary in the view (v5, review PT-01-4 R2).** The multicall links in `<scratch>/bin`
  (`x86_64-w64-mingw32-gcc-posix`, `osvgpu-catgen`, `osvgpu-sign` (v6), `osvgpu-gen` (v7.2, 4.18); `deny-bin/` for `make-test`, 6.4) point to
  the running `rounds` binary, so `view_args` takes its path as an argument (`rounds_exe: &Path`) and binds it read-only at the same path.
  It is a static binary (1.2), so nothing else is needed. In production the path is `std::env::current_exe()`
  canonicalized, which is `tmp/tool/<tool-id>/rounds`. PT-07's integration tests pass `env!("CARGO_BIN_EXE_rounds")`
  (the test build's binary under `CARGO_TARGET_DIR`); the golden test of `view_args` uses the placeholder
  `/ROUNDS-EXE`. A test runs `x86_64-w64-mingw32-gcc-posix -print-file-name=libwinpthread-1.dll` inside the view and
  expects the pinned path.
- **Argument limit.** `bwrap` refuses more than 9,000 arguments (`Exceeded maximum number of arguments 9000`,
  measured), which is why roots are bound as directories, not file by file. The v5 list measured 1,621 arguments
  (14 root binds, 52 masks, 271 single binds, 212 links outside roots; v6, review PT-01-5 N2). `view_args` fails
  with `internal` (70) above 8,000.
- A file the manifest does not list does not exist inside the view, so a missing file fails the build with
  "No such file or directory", whether a program or a script opens it.

#### Completeness proof (PT-07 "Done when")

1. **Restricted build.** For every profile of the tree, the package and test-program invocations (4.3) succeed inside
   the view.
2. **Identity with an unrestricted build.** The same tree and profile is built once more with the same environment and
   `PATH` and the same build identity (2.1), but *without* the view (the ordinary root file system). Every shipped
   output (6.2 `files[]`, the catalogue and the ISO included) must be byte-identical between the two under the 6.2
   repro rule (exact bytes, no normalisation; v6, review PT-01-5 R1). This catches files that a script skips
   silently when missing (the two copyright notices).
3. **Wine in the view (v5, S3).** `toolchain import`'s `wineboot --init` runs inside the view (it already does, see
   "Wine base prefix"), and the proof also runs one `needs wine` gate suite, `test-umd`, inside the view with the
   job's private prefix copy (8.5). Both must exit 0.
4. **Mutants (shown failing in the handoff).** (a) Drop `/usr/share/doc/mingw-w64-x86-64-dev/copyright` from the
   list: step 2 fails on `osvgpu-compiler-notices.txt`. (b) Drop `/usr/include/vulkan/`: step 1 fails to compile.
   (c) Drop `cc`: the tool-suite musl link of `self install` fails. (d) Change one byte of a copied file: `verify`
   refuses. (e) Drop `wine-stable`: step 3 fails. (f) (v6) Make `osvgpu-sign` omit `-time`, or `osvgpu-catgen` omit
   `-G`: step 2 fails on the signed files or `osvgpu-wddm.cat` (the two builds run at different seconds; the proof
   makes sure they do).
   - **How mutants (a)–(c) and (e) are made (v5, review PT-01-4 S1).** `toolchain import` would refuse these lists
     (required content), so the mutants do not go through import. The proof takes the imported toolchain's
     `MANIFEST`, removes the line or lines of the mutant (for a root, every line below it), and passes the edited
     manifest to `view_args` directly (`Manifest::parse` and `view_args` do not check required content; only
     `import` and `verify` do). The build then runs in that view. Mutant (d) uses `verify` on a real toolchain copy
     in the run directory.
   - Separately, a unit test per required path shows that `import` refuses a list without it and names the path.
5. PT-07 also scans the Makefile, `mk/*.mk` and every script the Makefile runs (`python3 tools/*.py`, `gencat.sh`)
   for absolute paths (`/usr/…`, `/etc/…`, `/bin/…`, `/opt/…`) and lists each hit in its handoff with the manifest
   line that covers it.
6. **Evidence of the final layout (review PT-01-4 N3).** The proof logs the SHA-256 of every `shader-compiler/` file
   of the toolchain it ran with, so the evidence names the passing layout, not an earlier one.
The measurements behind these lists are `tmp/runs/PT-01/r4-20261203T1300Z/logs/outside.txt` (833 paths outside
`tmp/` opened or executed by the package build, recorded through fanotify in a private mount namespace) and, for Wine
and the library closure, `tmp/runs/PT-01/r5-20261203T1555Z/logs/` (v5).

#### Host packages (owner policy: installed globally on demand)

Measured on aiswarm, 2026-12-03 (package → programs, version). All are installed:
`clang-21`, `lld-21` (21.1.8); `gcc-16-x86-64-linux-gnu` (host `gcc`, `cc`; 16.2.0); `binutils-x86-64-linux-gnu`
(`ld`, `readelf`; 2.47.50); `gcc-mingw-w64-x86-64-posix`, `g++-mingw-w64-x86-64-posix`, `gcc-mingw-w64-i686-posix`,
`g++-mingw-w64-i686-posix`, `binutils-mingw-w64-x86-64`, `binutils-mingw-w64-i686` (GCC 16.2.0, windres);
`mingw-w64-x86-64-dev` 14.0.0-1; `gcc-mingw-w64-base`; `osslsigncode` 2.14; `openssl` 3.6.5; `ca-certificates`;
`wine` (wine-11.0); `make` 4.4.1; `ccache` 4.14.3; `genisoimage` 1.1.11 (`9:1.1.11-5`: `genisoimage`, `isoinfo`,
`isovfy`); `bubblewrap` 0.13.1; `libvulkan-dev` 1.4.363.0 (Vulkan headers, `vk.xml`); `coreutils`, `util-linux`
(`getopt`), `sed`, `dash`, `bash`, `python3.14-minimal` (until PT-43), `git` 2.53.0, `openssh-client`, `file`.

#### Wine base prefix

`toolchain import` creates `<staging>/wine-base/` with the system `wine` of the manifest:
`WINEPREFIX=<staging>/wine-base WINEDLLOVERRIDES="mscoree,mshtml=d" WINEDEBUG=-all wineboot --init`, then
`wineserver --wait`, both inside the build view and under the 600 s import step timeout. The overrides skip Wine Mono
and Gecko, which no build or test uses. The prefix is then hashed into the copied part like any other file, so the
toolchain pins it. Each job that needs Wine gets a private **full copy** (8.5); there is no overlay. PT-07 records the
base prefix size in the toolchain list output (today's full `/root/.wine`, with Mono and Gecko, is 1.3 GiB on this
ext4 filesystem, which has no reflink). The measured `wddm-trial-package` build runs no Wine program.

#### Restricted `PATH`, verification, current toolchain

- **Restricted `PATH`.** `tmp/toolchain/<digest>/bin/` contains one symlink per `system` program and per copied
  program. Driver builds run with `PATH=<scratch>/bin:<toolchain>/bin` (8.5); `<scratch>/bin` holds only the
  multicall links `osvgpu-catgen`, `osvgpu-sign` (v6), `osvgpu-gen` (v7.2, 4.18) and `x86_64-w64-mingw32-gcc-posix`,
  which resolve inside the view because the running `rounds` binary is bound there (v5, R2).
- **Verification.** `toolchain verify` rehashes `file` and `system` lines, checks every `link` target, checks that
  `host` paths exist, and checks that no extra file exists in the copied part **or below a system directory root**
  (v5, review PT-01-4 N1: a file added to a root after import, outside the excluded directories, fails `verify`;
  the excluded directories are masked in the view, so their content is never visible).
  - To keep it fast, the tool keeps `tmp/toolchain/<digest>.verified.json` (3.1): per file, `(size, mtime_ns,
    ctime_ns, inode, sha256)`. A file whose stat tuple is unchanged is not rehashed. `ctime` cannot be set by a user,
    so any write is noticed.
  - Before every compile, the build runs this verification.
- **Current toolchain.** Named in 5.1 (`[toolchain] driver = "<digest>"`).
- **Import staging.** `toolchain import` writes `tmp/toolchain/<digest>.partial.<job>/` (ledger kind
  `toolchain-partial`), then renames it to `tmp/toolchain/<digest>/` (kind `toolchain`).
- **Import lock (v7.2, review PT-07-1r finding 3).** `toolchain import` does **not** take `mirror`: it reads no Git
  repository and updates no ref, and holding `mirror` for up to 3,600 s would make any `work start` or merge that
  waits on `mirror` fail after its 300 s limit (8.2). It holds the lock `toolchain` instead, for the whole command:
  1. it takes `scheduler` (8.2) and runs recovery (8.3), as every `scheduler` user does;
  2. still holding `scheduler`, it takes `toolchain` with `LOCK_NB`, then releases `scheduler`. Recovery handles
     `toolchain-partial` entries only under `scheduler`, so a held `toolchain` here means another import, or a
     `gc --apply` removing toolchains. The import releases `scheduler` and is refused (2):
     `refused: toolchain lock held (another import or gc)`. Nothing has been created at that point (v7.2 revision 2,
     review PT-01-9 R2);
  3. it holds `toolchain` through the staging copy, the Wine base step, hashing and the publish rename, and releases
     it on exit (the kernel releases it if the process dies). It holds no other lock except `ledger` around each
     append.

  What `toolchain` protects is the live import's partial and scratch directories against recovery (8.3 a skips
  kinds `toolchain-partial` while `toolchain` is held), and the publish rename against `gc --apply` (4.14). Builds and
  `toolchain verify` do not take it: they read only published toolchain directories, which an import never changes
  (8.1 directory publish: an existing `<digest>/` means the import reuses it and removes its own partial).
- **`gencat.sh`** (165 lines of bash) is what the build runs through `OSVGPU_CATGEN` today. Its ledger helper row is
  on main, owned by PT-07 (12.2). The Makefile's default `OSVGPU_CATGEN ?= vendor/generate-cat-file/gencat.sh`
  (`Makefile:411`) names a path that does not exist in the tree (`windrivers2/vendor/` is absent), so a build without
  an override stops at `test -x "$(OSVGPU_CATGEN)"` (`Makefile:488`). `gencat.sh` reaches `wddm-package` only through
  an `OSVGPU_CATGEN` override, as `windres` reached it only through `WINRC` (v6). The tool therefore **always passes
  `OSVGPU_CATGEN` explicitly** as a make argument (8.5), and PT-09's golden argv test asserts it is present; the
  toolchain's `generate-cat-file/` is never found through the Makefile default. PT-07 replaces it before
  PT-43: `rounds-core::catgen` ports its logic, and the tool exposes it as a multicall name. The job creates
  `scratch/bin/osvgpu-catgen` as a symlink to the running `rounds` binary and passes
  `OSVGPU_CATGEN=<scratch>/bin/osvgpu-catgen`. Invoked under that name, `rounds` accepts exactly the argument
  grammar the Makefile uses (`-o <out> -h <hwid> -O <os> -A <os-attr> <files>...`, `Makefile:519` and `:949`; any
  other argv: exit 127 with `rounds osvgpu-catgen: unexpected call: <argv>` on stderr) and runs the catalogue
  generator with the deterministic `-G` and `-T` below (copied `gencat.sh` before the port, `generate-cat-file`
  after it). A change to `catgen` increments `BUILD_RECIPE`.
- **Deterministic catalogue (v6, review PT-01-5 R1; PT-07).** `generate-cat-file` seeds the catalogue GUID from
  `time(NULL)` when `-G` is absent (`generate-cat-file.c:1006`), and `Makefile:519` passes no `-G`, so two builds of
  the same tree give different catalogues (PT-07 measured `b2ef328f…` and `94fdb280…`, #449). The generation time
  is already fixed today: `gencat.sh:71` defaults to `-T 230823140713Z`. The tool passes both, derived from the
  build identity (2.1):
  - `-G <guid>`: take the first 16 bytes of SHA-256 of the UTF-8 text
    `rounds-cat-guid v2\n<WDDM_DRIVER_VER>\n<basename of -o>\n` (v7, review PT-01-6 N2; the exact make value, for
    example `12/03/2026,2026.12.3.20000`, and the `-o` argument's last path component, for example
    `osvgpu-wddm.cat.unsigned` at `Makefile:519`; the WGL catalogue at `:949` names another file, so the two
    catalogues of one DriverVer never share a GUID. v6's `v1` text had no basename); set byte 6 to `0x40 | (b6 & 0x0F)` (version 4)
    and byte 8 to `0x80 | (b8 & 0x3F)` (variant 1, as `validate_GUID_str` requires); print the 16 bytes in order as
    lowercase hex in the 36-character form `8-4-4-4-12`. DriverVer is unique per allocation (2.3), so two
    allocations never share a GUID, and a compare build (4.3) reproduces the base's GUID.
  - `-T <yymmddHHMMSSZ>`: `SOURCE_DATE_EPOCH` formatted in UTC (`generate-cat-file`'s format, `:995`), for example
    `261203000000Z`.
  - The multicall inserts `-G` and `-T` itself; the Makefile line is unchanged. The multicall exists from PT-07's
    first patch, in two stages: **before the `catgen` port**, it checks the argv grammar above and runs
    `bash <toolchain>/generate-cat-file/gencat.sh -G <guid> -T <time> <the Makefile's arguments>` (the copied script
    accepts both, `gencat.sh:75`; `bash`, `getopt` and `sha1sum` stay in the system part); **after the port**, it
    runs `generate-cat-file` directly with the same two arguments. Both stages give the same bytes; PT-07 shows it
    by building one tree with each. So `OSVGPU_CATGEN` is always `<scratch>/bin/osvgpu-catgen` (8.5), and the
    catalogue is deterministic from PT-07's first patch.
  - Measured on 2026-12-03 (`tmp/runs/PT-01/r6-20261203T1615Z/logs/catsign.log`): `gencat.sh` without `-G` one
    second apart differs; with `-G <derived>` and `-T 261203000000Z` it is byte-identical.
- **Deterministic signing time (v6, review PT-01-5 R1; PT-07).** `osslsigncode sign` writes the current time as the
  signed `signingTime` attribute, so every signed PE file and the signed catalogue differ from run to run (PT-07
  measured `c9a1a062…` and `76035cbf…` one second apart, #449). osslsigncode 2.14 accepts `-time <unix-time>`. The
  tool passes `OSVGPU_SIGN=<scratch>/bin/osvgpu-sign`, a third multicall link to the running `rounds` binary
  (mode `sign`). Invoked under that name, `rounds`:
  - first argument `sign`: runs `<toolchain>/bin/osslsigncode sign -time <SOURCE_DATE_EPOCH> <the remaining
    arguments>`; an argv that already contains `-time` is refused (exit 127 with
    `rounds osvgpu-sign: unexpected call: <argv>` on stderr);
  - first argument `verify`: runs `<toolchain>/bin/osslsigncode` with the arguments unchanged;
  - anything else: exit 127 with the same message.

  It passes stdin, stdout, stderr and the exit status through. `OSVGPU_SIGN` is already a Makefile variable
  (`Makefile:407`, every call is `$(OSVGPU_SIGN) sign …` or `$(OSVGPU_SIGN) verify …`), so **no Makefile change is
  needed** for determinism. Measured (`logs/catsign.log` above): signed PE files and signed catalogues with the
  same `-time` one second apart are byte-identical; without `-time` they differ; `osslsigncode verify -catalog`
  passes on the result; the catalogue's `signingTime` is `261203000000Z`. The test leaf and CA are valid from
  2026-11-27T03:04:43Z (`windrivers2/keys/`); `osslsigncode` signs and verifies with a `-time` before that date as
  well (measured), and Windows checks a signature without a timestamp against the current time, so no clamp is
  needed.
- **Makefile and rule 6 (v6).** The determinism fixes above need no Makefile change. If PT-07 or PT-08 find a
  further source of nondeterminism that only a Makefile change can fix, the change is allowed under the same
  condition as `Makefile:518`: a coordinator decision on the card, and evidence that the **unsigned driver
  binaries** stay byte-identical to the base (the rule-6 comparison set below, built with and without the change).
- **Rule-6 comparison set (brief rule 6, v6).** What "the `default` build byte-identical to its base" compares
  depends on what exists:
  - **With PT-10's `rounds build --compare`** (4.3): every shipped file, the catalogue and ISO included, byte for
    byte under the base's identity. This is the rule from the moment `--compare` is accepted.
  - **Before that (hand comparison by `make`):** build base and candidate in separate directories with the same
    `WDDM_DRIVER_VER=<fixed value>` and `SOURCE_DATE_EPOCH`, with the same `BUILD` spelling on both sides (relative
    `BUILD=../../build` from the `windrivers2` directory of each checkout, 8.5, v7), goal `wddm-trial-package`, and
    `sha256sum`:
    1. the unsigned PE outputs in `$(BUILD)`: `osvgpu-wddm.sys`, `osvgpu-wddm-umd.dll`, `osvgpu-vulkan-icd.dll`
       (inputs of the three signing calls);
    2. every file of `$(OSVGPU_PACKAGE_DIR)` **except** the signed files (`osvgpu-wddm.sys`, `osvgpu-wddm-umd.dll`,
       `osvgpu-vulkan-icd.dll`, each file of `$(OSVGPU_COMPILER_DLLS)`) and `osvgpu-wddm.cat`. This includes
       `osvgpu-wddm.inf`, the JSON manifest, `osvgpu-compiler-notices.txt`, the helper programs and the certificates.

    The signed files and the catalogue are excluded only because the legacy calls are nondeterministic; the
    compiler DLLs are the toolchain's pinned inputs. No ISO exists on the legacy route.
- **Rust toolchain.** It is not imported. It was installed once (D1) and is verified with
  `rounds toolchain verify rust-1.100.0`. That check ignores entries below `rustup/tmp/` and `rustup/downloads/`,
  where rustup creates and removes transient files during use. Every other extra file fails it.

### 4.5 `rounds gate` (PT-12, PT-13, PT-10)

```
rounds gate <tree> [--base <tree>] [--card <card>] [--suite <name>]... [--no-cache] [--no-wait]
```

- Runs every suite in `gate.toml` (6.4), or only the named suites. A run restricted with `--suite` is never cached and
  cannot satisfy `submit`, `merge` or `run`. Bounded parallelism follows 8.6.
- **Cache key.** The SHA-256 of this text:

  ```
  rounds-gate v2
  tree <tree-id>
  tool <tool-id>
  rust-toolchain <rust toolchain digest>
  toolchain <driver toolchain digest>
  base <base tree-id or "none">
  card <card or "none">
  ```

  - `tool <tool-id>` covers the gate's own code (builtin suites), `gate.toml` and `timeouts.toml`. All of them are in
    the `tools` subtree of the installed tool (1.6). Installing a new tool therefore invalidates every cached pass.
    There is no separate gate recipe number.
  - The card and base are in the key because the change-dependent suites read `changes/<card>/` and compare against
    the base.
- A cached `pass` returns at once with `cache.hit = true`. Failures are never cached.
- **Change-dependent suites** run when `--card` is given and `changes/<card>/change.toml` exists in the tree:
  `fails-on-base`, `mutants` and `default-unchanged` (6.8). They need `--base`. `submit` and `merge` always pass
  `--card` and `--base`.
- A suite whose `needs` are not available is `skipped-missing`, which makes the gate `fail`. Availability is decided
  once per gate job, before any suite runs, from the current driver toolchain (5.1) after it verifies (4.4):

  | `needs` | Available when |
  |---|---|
  | `host` | always |
  | `wdk` | the copied part has `sdk/` and `wdk/` with at least one file each |
  | `wine` | the system part lists `wine` and `wineserver`, and the copied part has `wine-base/system.reg` |
  | `mingw` | the toolchain `bin/` has `x86_64-w64-mingw32-gcc` and `x86_64-w64-mingw32-windres` |
  | `rust` | `rounds toolchain verify rust-1.100.0` passes |

  A toolchain that fails to verify is a refusal (2) of the whole gate, not `skipped-missing`.
- **Writes.** `tmp/runs/<job>/result.json` (kind `gate`), the per-suite logs under `evidence/gate/<suite>/`, and
  `state/gate/<key>.json` on pass.
- **Exit codes.** 0 pass, 1 fail, 2 refused (unknown suite or tree, toolchain modified), 4 infra (disk limit, a
  toolchain that cannot be read, or a recovered crash).

### 4.6 `rounds submit` (PT-16)

```
rounds submit --title <text> [--card <card>] [--path <work-clone>]
   -> {schema:"rounds.submit/1", ref, commit, tree, base_commit, gate_job}
```

Run it inside a work clone, or name one with `--path`. The card defaults to the clone's card. The title is 1–100
characters, a single line.

1. Refused (2) if the clone has unstaged changes to tracked files or untracked non-ignored files. It lists them. The
   agent stages or deletes them; the submission is exactly the index.
2. Writes the index tree, then creates one commit on the clone's base. The message is in the fixed format (4.8),
   with the trailers `Rounds-Card`, `Rounds-Base` and `Rounds-Submitted-By`.
3. Runs `rounds gate <tree> --base <base-tree> --card <card>`. If the gate does not pass, the exit code is the gate's
   and no ref is written.
4. Under the lock `mirror`:
   1. Allocate `n`.
   2. Write `state/queue-refs/<card>/<n>.json` with state `submitting`, the commit and the gate job.
   3. Push the commit to `refs/queue/<card>/<n>`.
   4. Rewrite the state to `gated`.

   Recovery for a kill between these steps is in 8.3 (e).

The commit is the handoff. No patch file is made.

### 4.7 `rounds review` (PT-16, PT-14)

```
rounds review <ref> --verdict accepted|changes --findings <file>   -> {schema:"rounds.review-ack/1", review_id}
rounds review show <ref|tree>                                      -> {schema:"rounds.review-list/1", reviews:[6.5 ...]}
rounds review override <tree> --reason <text>                      (owner only)
```

- Stores `state/reviews/<tree>/<n>.json` (6.5) for the tree of `<ref>`. The findings file is copied into the record,
  so it is not referenced by path. It is UTF-8 Markdown of at most 64 KiB.
- The reviewer MUST NOT be the submitter. They are compared by `ROUNDS_AGENT` or by token subject.
- A review binds to the tree. A new tree needs a new review. `merge` carries a review over a rebase only under 4.8.
- `override` records an owner decision that lets a high-risk tree *run on a guest* without a review (PT-14). It never
  stands in for a merge review.
- The review ID is appended to the queue ref's `reviews`. Verdict `accepted` leaves `state` unchanged. Verdict
  `changes` sets `state` to `returned` (reason `review <review-id>`).
- Exit 0. Refused (2) if the ref is unknown, its state is `submitting`, `merging`, `merged` or `withdrawn`, the
  reviewer is the submitter, or the role is wrong.

### 4.8 `rounds merge` (PT-17)

```
rounds merge <ref> [<ref>...]        (coordinator; several refs form one train, merged in the given order)
rounds merge --push                  (coordinator; retries the push of the current main, step 5)
```

**Precondition, for each ref.** The ref's state is `gated`, and the latest review record for the ref's exact tree has
verdict `accepted`. Native runs of the ref (`native_jobs`) neither block nor satisfy this. Otherwise the merge is
refused (2) before anything changes. An owner override (4.7) does not satisfy this precondition.

For each ref in order:

1. **Rebase** the queue commit onto the current mirror `main`, in a scratch clone.
   - A conflict exits 6. The ref is returned to its author: the state becomes `returned`, with the reason.
   - **Diff identity.** The reviewed diff and the rebased diff are compared with
     `git diff --binary <parent> <commit> | git patch-id --verbatim`.
     - The patch IDs ignore line numbers and `index` lines but keep whitespace. A rebase over unrelated changes to the
       same file therefore keeps its identity.
     - A binary file whose pre-image changed on `main` gets a different binary delta, and so a different patch ID.
       That case is treated as `changed diff`.
     - Different patch IDs exit 6 with `changed diff`, and the ref is returned.
   - A rebase with an identical patch ID keeps its `accepted` review. A new review record is written for the new tree
     with `carried_from` set to the old review ID.
2. **Gate** the exact merged tree (cached). Any status other than `pass` stops the train. The failing ref stays
   `gated`, with `state_reason = "merge-gate-failed: <gate job-id>"`; refs after it are untouched. The author fixes
   it by a new submit (the old ref is then `withdrawn`).
   - For a train of more than one ref, the tool then bisects by gating prefixes of the train and reports the first
     failing ref. Refs before it may be merged in a rerun.
3. **Commit** with this message format:

   ```
   <Area>: <title from submit> (#<card>)

   Queue: refs/queue/<card>/<n> (<short commit>), tree <short tree> on <short parent>.
   Review: <review-id> <verdict> by <reviewer agent>.
   Gate: <gate job-id> pass.
   Native: <run job-id> <status> on <slot>, or "offline only (needs-native)".

   Co-Authored-By: <attribution from 5.1 for the submitting agent's model>
   ```

   `<Area>` is the text of the submit title before its first `: `. A title without `: ` is refused (2) at `submit`.
4. **Update main.** Write `state/merge/<job>.json` (`{ref, new_commit, main_before, step}`), then set the ref's
   state to `merging` (in that order, each atomically). Then, under the locks `mirror` and `src-main` (taken in that
   order, 8.2; v7.1, review PT-01-7 F2):
   1. Update the mirror `main` with a compare-and-swap against `main_before`.
   2. In `W/src`, run `git fetch <mirror> main` and `git merge --ff-only FETCH_HEAD`. A dirty, unrelated working-tree
      file in `W/src` is left alone. A non-fast-forward is refused (2), and the mirror `main` stays at the new commit.
5. **Push (decision D3).** Run `git -C W/src push origin <new main commit>:refs/heads/main`. The push is never forced.
   - A rejection or timeout gives `infra` (4) with the infra event `push-failed`. `pushed` is false, and the merge
     itself stands.
   - `rounds merge --push` retries the push of the current `main` alone.
   - `[merge] push_remote = "origin"` (5.1). An empty value disables pushing.

**Writes.** A `merge` result (kind `merge`, 6.1), the queue-ref state `merging` and then `merged`, the new `main` ref,
and the review records carried over.

**Exit codes.** 0, 1 (gate fail), 2, 4, 6.

### 4.9 `rounds run` (PT-21..PT-28)

```
rounds run <tree> --tests <name>[,<name>...] | --card <card>
           [--profile <name>] [--slot c0N] [--cold] [--priority <0-9>] [--no-post] [--no-wait]
rounds run --batch <ref> <ref> [<ref>...] [--priority <0-9>] [--no-wait]
```

- **Test selection.** `--card <card>` selects every manifest whose `cards` list contains the card. Without
  `--profile`, each test's manifest profile applies. Tests needing different profiles become separate jobs. The
  command waits for all of them and prints `{schema:"rounds.result-list/1", exit_code, results:[6.1 ...]}`. Its
  exit code is the worst of the members, in the order of 6.1.
- **Refusals before queueing (2).**
  - The tree's risk class is high (6.7) and there is neither an `accepted` review nor an owner override for exactly
    that tree.
  - The tree has no gate `pass` under the current tool, Rust toolchain and driver toolchain, with any card or base.
  - An unknown test or profile is named.
  - Custody has not been taken (`state/custody.json` is absent, 10.2).
- `--cold` forbids snapshot use (PT-25). `--slot` pins a slot and is coordinator only. `--no-post` is coordinator only.
- **Steps.** Each step has the timeout and failure status given in 8.4.
  1. Admission (8.6).
  2. Artifact (`build`).
  3. Slot lease (one of `c01`..`c04`; all are in the tool's custody, 10.2).
  4. Child reset, or snapshot restore.
  5. Media insert and install (runner `install`).
  6. Cold restart: clean stop, then start.
  7. Runner hello.
  8. Binding check (PT-11).
  9. For each test: plan steps (6.9 `steps`), then the reference (cached, PT-26), then the test, then its collectors.
  10. Ring log and event log collection.
  11. Child stop.
  12. Evidence pull.
  13. Result write.
  14. Card post (PT-34), unless `--no-post` is given.
  15. Slot release.
- **`--batch` (PT-28).**
  - The listed accepted refs are combined into one tree by successive rebase in a scratch clone (timeout 8.4
    `--batch` combine). A conflict is refused (2) and the pair is named.
  - The batch runs the union of the refs' tests. On a non-pass test, the tool bisects the refs automatically and
    reruns until it isolates the candidate at fault.
  - The result's `batch` block attributes each test to a candidate.
  - High-risk refs are refused in a batch.
- **Writes.** `tmp/state/queue/<job>.json` while waiting; `tmp/jobs/<job>/` from admission; `tmp/runs/<job>/` (7); the
  slot record; and, when the tree is a queue ref, the job ID appended to its `native_jobs` (the state is unchanged).
- **Exit codes.** 0, 1, 2, 3, 4, 5, 7.

### 4.10 `rounds queue` (PT-22)

```
rounds queue [list] [--all]                -> {schema:"rounds.queue/1", waiting:[..], running:[..], finished:[..] (with --all)}
rounds queue priority <job> <0-9>          (coordinator)   9 runs first; default 5; FIFO within a priority
rounds queue cancel <job>                  (coordinator; or the submitting agent while the job is waiting)
```

- A cancelled waiting job is removed. Its `state/queue/<job>.json` is replaced by a `cancelled` line in `audit.jsonl`,
  and no result is written.
- A cancelled running job stops at the next step boundary. It ends as `infra` with the infra event `cancelled`, after
  evidence collection.

### 4.11 `rounds child` and `rounds slot` (PT-18, PT-27, PT-30)

```
rounds child reset|start|stop|status <slot> [--hard (stop only)] [--require-clean (stop only)]   (coordinator)
rounds child runner-check <slot> [--package <artifact-key>] [--cycle]                              (coordinator, 9.7)
rounds slot define <slot>                                                                          (coordinator, PT-29)
rounds slot status [<slot>]                                                                        (any role)
rounds slot quarantine-release <slot> --reason <text>                                              (coordinator)
rounds custody take --reason <text>                                                                (coordinator)
rounds custody show                                                                                (any role) -> {schema:"rounds.custody-show/1", taken: bool, custody: <state/custody.json> | null, exit_code: 0}
rounds host-admission resume --reason <text>                                                       (coordinator)
```

- `child` commands call `rounds host child ...` on Edi over SSH (10.1). They exist for the coordinator and for drills.
  Workers get guests only through `run`. Each is a job of kind `child` and writes a `child` result.
- **Boot retries (PT-27).** `child start` contains the retry.
  - `boot-retry`: a start attempt ended with the domain shut off before the agent answered (the old exit 3). The
    attempt is captured (the QEMU log tail and the domain state reason) and retried.
  - `first-boot-failed`: the first start after a reset kept the domain running, but no agent or runner answered within
    the start timeout (#221). The domain is captured (screenshot through `virsh screenshot`, QEMU log), hard-stopped and
    retried.
  - At most `boot_retries = 2` retries in total. After that the command exits 4.
- **`slot define`** (PT-29) runs `rounds host slot define <N>`, which redefines the shut-off, child-free slot domain
  with the current domain XML (3.4, including the runner channel) and keeps its UUID, as the deployed tool's
  redefine does. It is a job of kind `child` (`action: "define"`) and needs custody.
- **Quarantine.** A slot in `quarantined` refuses leases until `quarantine-release`. That command records the reason,
  agent and time in the slot record and in `audit.jsonl`.
- **Host admission.** `host-admission resume` reopens admission after a host-wide stop (8.8).
- **Custody.** `custody take` and `custody show` are defined in 10.2. `child reset|start|stop|runner-check`, `slot define`,
  `base build|publish` and `run` are refused (2) until custody has been taken: `refused: custody not taken (10.2)`. The read-only
  `child status` and `slot status` work without custody.

### 4.12 `rounds base` (PT-18, PT-29)

```
rounds base build --recipe <name> [--publish]     (coordinator)   recipe from config/bases/<name>.toml (1.6)
rounds base publish <base-id>                     (coordinator)
rounds base list                                  (any role)      -> {schema:"rounds.base-list/1", bases:[..]}
```

The recipe pins all of the following:

- the Windows build;
- the update settings;
- the virtio-win ISO path under `/mnt/support/` and its digest, giving the balloon driver and `BalloonService`;
- the runner tool ID, with the runner installed as service `RoundsRunner`;
- the test-signing settings;
- autologon of the local test account. Interactive `exec` needs a logged-on console user;
- fast startup off.

A base carries **no** driver package (2.3).

`base build` runs on the builder domain `c00`, which borrows c01's mdev (as in the installed tool). It is refused (2)
unless custody is taken, c01 is not leased to any other job, and the `vgpu-round-c01` domain is shut off. The
scheduler marks c01 `leased` to the base job for its duration, so no run job takes c01 meanwhile.

The base build writes `base.json` on Edi, including `recipe_sha256`, `components` and `runner_tool_id`. It also writes
a kind `base` result on aiswarm. The memory rule stays: `currentMemory` equals `memory`, and the balloon device has
statistics on (3.4).

### 4.13 `rounds result` (PT-34)

```
rounds result show <job>
rounds result diff <job-a> <job-b>        -> {schema:"rounds.result-diff/1", tests:[{name, a, b}], binding:{..}, judged:[..]}
rounds result post <job> [--card <card>]  (coordinator, and the tool itself; agents never post result comments by hand)
rounds result verify <job>                -> schema check plus every evidence digest; 0 or 3
```

- `post` writes one generated comment through `t3-kb` on the card (7.3) and attaches `result.json`. It is refused (2)
  for a run result without a binding block.
- `show` of an unfinished job prints the pending document and exits 7.

### 4.14 `rounds gc` (PT-33): retention by reference (decision D7)

```
rounds gc [--apply] [--report]
```

- Without `--apply`, `gc` prints the removals it would make and the reason for each. With `--apply`, it removes them.
- Only paths and refs named in `state/ledger.jsonl` are touched. It acts on exact paths only, with no globs.
- There is **no age-based retention**. Retention follows references only.

**At job end (not `gc`).** Everything the job does not need is removed at once by the job itself:

- `scratch/`, with its build trees, Wine prefix, clones and copies;
- `tmp/jobs/<job>/`.

**What remains.** `tmp/runs/<job>/` (result and evidence), artifacts, reference captures, snapshots, WIP refs and work
clones. Each is kept while at least one *live reference* holds it. A live reference is one of:

1. a non-Done card, held through any of:
   - a result posted to that card (7.3);
   - the caller card of an open or recent job (`caller.card`);
   - a queue ref of that card that is not `merged` or `withdrawn`;
   - a review record of a tree of such a queue ref;
2. an open job: queued, admitted or running;
3. for an artifact: a kept run that used it; or a live snapshot;
4. for a snapshot: its artifact being kept *and* its base being live in the Edi ledger;
5. for a reference capture: a kept run that used it;
6. for a WIP ref: a kept run or a gate pointer naming its tree;
7. for a work clone: its card not being Done, or the clone holding unsubmitted changes;
8. for a driver toolchain: a kept artifact built with it (a rebuild and `--verify-repro` of that key need it),
   being named in 5.1, or having been imported by a `toolchain import` job whose `caller.card` is not Done (its
   result names the digest; v7.2 revision 3, F6, PT-33). An import with `caller.card` null has no such reference, so
   the coordinator imports with `ROUNDS_CARD` set to the card that will name the digest in 5.1.

**Toolchain removal (v7.2).** `gc --apply` removes toolchain directories in one batch. It takes `toolchain` with
`LOCK_NB` before the first removal and releases it after the last one. It releases `toolchain` before it takes any
other lock except `ledger`, in particular before the mirror maintenance. If `toolchain` is held, this run removes no
toolchain directory and continues with the rest.

**Named exception D7-E1 (owner, 2026-12-03): the compare base.** The artifacts of the mirror's current `main` tree,
one per profile built for it, and the `build` results that produced them are kept *while that tree is the mirror's
`main`*. They are the usual base of `build --compare` and the gate's `default-unchanged`. When `main` moves, the
exception moves to the new tree, and the old tree's artifacts and results fall back to the ordinary references
above. This is the only retention that is not a card or job reference besides the "never removed" list below.

A run with no card (`caller.card` null, for example a coordinator's `child status`, or a `base` result) has no
reference once it has finished. It is removable at the next `gc --apply`. A base's own record is its `base.json` on
Edi, which lives as long as the base.

**Trigger.** `gc --apply` runs from the `[[schedule]]` entry `gc-daily` (5.1) once `serve` exists (PT-22). Until
then it is a coordinator duty after each card moves to Done.

**How `gc` learns that a card is Done.**

- At `gc` time it reads each referenced card's column from the board, with `t3-kb kb_get_card card=<n>` (argv and
  board from 5.1 `[board]`). It records `{card, column, read_utc}` in `state/cards/<card>.json`.
- The card is Done when its column is `done`. On that first observation, `gc` appends a ledger line `card-done`
  (`{card, read_utc}`).
- A card with a `card-done` ledger line counts as Done from then on, even if it is later reopened. A reopened card
  creates fresh references through new jobs.
- If the board cannot be read (non-zero exit, a timeout of 60 s, or unparsable output), `gc` treats every card as not
  Done, removes nothing that a card holds, and exits 4. It never guesses.

**When a card is Done**, `gc --apply` removes the things that card was the last live reference for:

- its run directories;
- the artifacts that only those runs used;
- its snapshots, through `rounds host` on Edi;
- its WIP refs;
- its clean work clones;
- its `state/gate/*.json` pointers whose job directory is removed.

Anything still referenced by another non-Done card stays until that card is Done too.

**What survives a Done card.** The permanent record is on the card itself: the generated result comment (7.3) and the
attached `result.json` for every posted run. For merged work there is also the merge commit message (4.8). After
`gc`, `result show` of a removed job is refused (2) with `removed by gc; see the card comment`.

**Never removed by `gc`:** `state/versions.jsonl`, `state/ledger.jsonl`, `state/audit.jsonl`, `state/reviews/`,
`state/queue-refs/`, `state/custody.json`, the installed tool referenced by `tool/current` and the previous one, and
toolchains named in 5.1. `tmp/migration-helpers/` is not in the ledger, so `gc` cannot see it (3.1).

**Mirror maintenance.** After removing refs, `gc --apply` runs `git -C tmp/mirror/vgpu-drivers.git gc --prune=now`
under the lock `mirror`. Nothing else runs `git gc` on the mirror (`gc.auto=0`).

**`--report`** prints `tmp/` use by category (the rows of 3.1) from the sizes recorded in the ledger. It does not walk
the whole tree.

### 4.15 `rounds migration` (PT-03, PT-43)

```
rounds migration check [--cutover] [--tree <tree>]   -> 0 if every check in 12.3 passes, 1 otherwise, listing each failure
rounds migration list [--open] [--tree <tree>]       -> {schema:"rounds.migration-list/1", rows:[..]}
```

- `check` is the structural check (12.3). Rows with status `open` are allowed.
- `check --cutover` is the PT-43 check. It also fails while any row is unresolved (12.3).
- Both read `tools/rounds/migration.toml` from the tree given with `--tree <tree>` (default `main`).

### 4.16 Other commands

| Command | Role | Purpose |
|---|---|---|
| `rounds version` | any | Same as `--version`. |
| `rounds status` | any | Slots (state and custody), queue summary, admission numbers and disk. |
| `rounds self install <commit>` | coordinator | **PT-12.** A job of kind `self`: builds the tool from the commit (both targets), copies the configuration (1.6) into `tmp/tool/<tool-id>/`, and switches `current`. It writes a `self` result. |
| `rounds self deploy-host` | coordinator | Copies the current Linux binary to Edi (`/usr/local/libexec/rounds/<tool-id>/`), verifies its digest there, and switches the Edi `current` link. |
| `rounds serve` | system | The daemon (see the split below). Listens on `tmp/state/rounds.sock` (mode 0600). One instance; it holds the lock `serve`. |
| `rounds mcp` | system | MCP stdio adapter (decision D2). It exposes every command of section 4 except `host`, `serve` and `mcp` as an MCP tool named `<command>_<sub>` (for example `work_start`, `build`, `result_show`), with a JSON Schema per tool generated from the grammar here, and returns the same JSON documents. It forwards to `serve` and is refused (2) when `serve` is not running. |
| `rounds host <...>` | Edi only | 10.1 |

**`serve` is delivered in parts:**

- **PT-22** delivers `serve`: the socket, the scheduler (queue, admission, slot leases), recovery at start (8.3), and
  the `[[schedule]]` runner. `[[schedule]]` entries in 5.1 are commands that `serve` runs daily at a fixed UTC time,
  as the coordinator role.
- **PT-08** adds the schedule entry for the repro check, `rounds build main --profile default --verify-repro`.
- **PT-33** adds the schedule entry `gc-daily` (`rounds gc --apply`).
- **PT-30** adds the Xid watcher (8.8), which runs inside `serve` while any job holds a slot.
- **PT-34** adds the retry of failed result posts.
- **PT-32** adds credentials (the Edi SSH key), role tokens and their authentication on the socket.
- Before PT-32, `serve` runs as root like the CLI, and the socket accepts the caller's environment identity.

### 4.17 `nvos` (PT-40, PT-41)

This is a separate binary in the same workspace. It uses the same global options, the same exit-code table (4.1) and
the same caller identity rules.

```
nvos catalog generate [--check] [--path <work-clone>]   -> regenerates windrivers2/nvos/catalog.json in the work clone; --check compares bytes (PT-40)
nvos release prepare --artifact <key> --card <card>... --description <file>   -> {schema:"nvos.preview-ref/1", preview_id}
nvos release preview <preview-id>                       -> shows the exact entry and files to publish
nvos release approve <preview-id>                       (owner or coordinator) -> {schema:"nvos.approval/1", approval_id}
nvos release publish <preview-id> --approval <approval-id>
nvos changelog add --commit <commit> --card <card> --description <file>   (in a work clone; the result is submitted like any change)
nvos assets list
nvos assets prune --dry-run
```

- `catalog generate` runs in a work clone (the current directory or `--path`). It is refused (2) when the directory is
  `W/src` or not a work clone.
- Title, date (`git show -s --format=%cI`), commit, version and file digests are derived, never typed.
- The description file is the only free text. It is limited to 2,000 characters and validated against the template in
  PT-41.
- Previews are stored at `tmp/state/nvos/previews/<preview-id>.json`, and approvals at
  `tmp/state/nvos/approvals/<approval-id>.json`. Publishing is outward-facing.
- `assets prune` has no non-dry-run form until the owner decides on the unreferenced assets.
- PT-41 may add fields to the preview document as an amendment to this note.

### 4.18 `rounds gen`: source generators (PT-39; v7.2)

A **generator** turns checked-in inputs, and optionally files of the driver toolchain's system part, into one text
file that a build compiles. Each one is a Rust function in `rounds-core`. It is reached in two ways that share one code
path:

- a build step, the multicall `osvgpu-gen`, which make calls (below). This is how generators run in the round loop; no
  interpreter runs;
- the command `rounds gen`, for an agent that changed a generator's input and needs the checked-in output rewritten in
  its work clone. The agent never edits a generated file by hand, and never runs the legacy script.

**Code location.** Module `rounds-core::gen` (`tools/rounds/crates/rounds-core/src/gen/`):

- `mod.rs`: the registry `GENERATORS` (one entry per row of the table below, in table order), the `Generator` trait
  (`name()`, `kind()`, `generate(&Inputs) -> Result<Vec<u8>, GenError>`), the canonical-output assertion, the
  atomic write (8.1) and the byte comparison;
- `vulkan_registry.rs`: the shared model of `vk.xml` plus supplement (the legacy `Registry` class, `prune`, `closure`,
  `choose`, `vulkan_api`), used by both Vulkan generators;
- one file per generator, named after it with `-` replaced by `_` (`vulkan_unsupported.rs`,
  `vulkan_catalog_sweep.rs`).

The CLI part is `rounds-cli/src/gen.rs`. `GenError` carries the legacy message text; it is a property of the inputs
(exit 1), never a panic. XML is read with `roxmltree` (1.4, v7.2); JSON with `serde_json`.

**Generator table.** This table is the contract. A new generator is a new row here (a contract change), a module, a
Makefile recipe using `$(OSVGPU_GEN)`, and fixtures. After PT-43 no Makefile recipe runs a script. The generators of
this table are PT-39's: the two Vulkan registry generators and, from v7.2 revision 2 (review PT-01-9 R6, F3),
`windrivers2/tools/extract_gl_fragment.py` and `windrivers2/tools/record_vulkan_argv.py` (rows `gl-fragment` and
`vulkan-icd-argv`). Other recipe scripts that write a build input are ported by the card that owns their ledger row
(12.2), not as rows here unless an amendment adds them: `windrivers2/tests/extract_stop_callbacks.py`,
`extract_present_callbacks.py`, `extract_c6_types.py`, `extract_c6_render.py` and `extract_c6_queue.py` (`c-test`,
PT-38), and `windrivers2/tools/gen_windows_version.py` (PT-06). `nvos catalog generate` (4.17) is a separate command.
(v7.2 revision 3, N2.)

| Name | Legacy script (until PT-43) | Multicall argv after the name (= the legacy argv) | Output | Kind |
|---|---|---|---|---|
| `vulkan-unsupported` | `windrivers2/tools/gen_vulkan_unsupported.py` | `[--check] <vk.xml> <commands.txt> <table.inc>`; the supplement is `<dirname of commands.txt>/vulkan_registry_supplement.xml` when that file exists, as in the legacy script | `windrivers2/tests/vulkan_unsupported_table.inc` | `checked-in` |
| `vulkan-catalog-sweep` | `windrivers2/tools/gen_vulkan_catalog_sweep.py` | `<catalog.json> <vk.xml> <supplement.xml> <out>` | `$(BUILD)/vulkan_catalog_sweep.inc` | `build` |
| `gl-fragment` (v7.2 r2) | `windrivers2/tools/extract_gl_fragment.py` | `--source <cpp> --output <out>`, exactly in this order and spelling (the Makefile's form; no `=` forms, no abbreviations) | `$(BUILD)/production_gl_fragment.h` | `build` |
| `vulkan-icd-argv` (v7.2 r2) | `windrivers2/tools/record_vulkan_argv.py` | `--output <out> -- <token>...`, exactly this form (zero or more tokens) | `$(BUILD)/vulkan-icd-argv.record.new` (the recipe's `$@.new`; the recipe's `cmp`/`mv` stays in make) | `build` |

For `rounds gen` and the gate, the inputs are fixed: `<vk.xml>` is `/usr/share/vulkan/registry/vk.xml` (the
Makefile's `VK_REGISTRY` default, the `VK_REGISTRY ?=` line (`Makefile:1560` at `0baec4d00`), a `system` line of the driver toolchain, 4.4);
`<commands.txt>` is `windrivers2/tests/vulkan_unsupported_commands.txt`; `<supplement.xml>` is
`windrivers2/tests/vulkan_registry_supplement.xml`; `<catalog.json>` is `windrivers2/nvos/catalog.json`. Before it
reads `vk.xml`, the tool checks the file's SHA-256 against that `system` line of the current driver toolchain (5.1);
a mismatch is refused (2): `refused: toolchain <digest> modified: <path>`. For `gl-fragment`, `<cpp>` is
`windrivers2/src/um/osvgpu_gl_icd.cpp`. `vulkan-icd-argv` has no file input: its input is the make-expanded
`$(vulkan_icd_compile_args)`, so `gen-parity` does not cover it; its real-input proof is the build itself, because
its output ships in the `default` package as `VULKAN-ICD-ARGV` (`Makefile:478`, v7.2 revision 3, nit 1), so 6.8 `default-unchanged` and
PT-39's byte-identity comparison (brief rule 6) cover it.

`windrivers2/tools/gen_wsi_profile_table.py` is **not** a generator (v7.2). It has no caller. It is an 18-line filter
that wrapped six named lines of a registry sweep in `#ifndef OSVGPU_INTERNAL_VULKAN_GDI_PRESENT`, and that sweep's
generator is not in the tree (`git log --all --diff-filter=D` names none). Its one output,
`windrivers2/tests/vulkan_unsupported_commands.inc`, is maintained as source and compiled by the Vulkan tests
(`tests/vulkan_unsupported_checks.hpp:48`). Its ledger row becomes `dest_kind = "obsolete"` (12.2).

**Specification of each generator.** The legacy script at the commit the PT-39 patch is based on is the
specification of its output bytes and of its error cases. Where this note and the script differ, the script wins until
PT-43, and the note is amended. Points a port must keep:

- `sorted()` on names is code-point order, which is byte order of the UTF-8 text (Rust `Ord` on `str`).
- Document order: the supplement's `commands` and `extensions` children that the registry lacks are appended after
  the registry's own children of the same section (legacy `add_missing`), so they come last in every "registry
  order" list (`providers`, extension iteration).
- The header line of `vulkan-unsupported` carries `VK_HEADER_VERSION` from the last matching `define` type of the
  merged document, and the supplement comment line is present only when the supplement added at least one element.
- `vulkan-catalog-sweep` writes C string literals with `json.dumps` escaping. A port refuses as a `GenError` any name
  that contains a byte outside `0x20..0x7E`, `"` or `\`, so that plain quoting equals the legacy escaping; the real
  inputs contain none (shown by `gen-parity`, 6.4).
- Legacy `fail()` messages and `ValueError`/`assert` failures become `GenError`s whose text is the comparable legacy
  message defined below.
- `gl-fragment` (v7.2 r2, review PT-01-9 F3). The source is read as UTF-8 text with Python's universal newlines
  (`\r\n` and a lone `\r` become `\n`). `start` is the index of `        const char source[] =` (eight spaces)
  searched from the index of `bool initialize_draw(`; `end` is the index of `        if (shader) {` (eight spaces)
  searched from `start`. In `text[start:end]` the tokens are found left to right with the alternation
  `"(?:\\.|[^"\\])*"` | `//[^\n]*` | `/\*.*?\*/` (`.` matches `\n`; the first alternative that matches at a position
  wins, as in Python `re`); only the string tokens are kept, each decoded as a JSON string (JSON escapes only: `\"`,
  `\\`, `\/`, `\b`, `\f`, `\n`, `\r`, `\t`, `\uXXXX` with surrogate pairs), and concatenated. If the result does
  not contain both `cbuffer Fragment` and `float4 blend_rgba_ps`, the error is
  `Production fragment source was not identified`. The output is the bytes
  `static const char production_gl_shader[] = `, then the shader in Python `json.dumps` form (`ensure_ascii=True`:
  enclosing `"`; `"` → `\"`, `\` → `\\`; `\n`, `\r`, `\t`, `\b`, `\f` for those controls; every other code point
  outside `0x20..0x7E` (so `0x7F` and every non-ASCII code point too) as `\uXXXX` with lowercase hex, a non-BMP code
  point as a surrogate pair; `/` unescaped (v7.2 revision 3, N1)), then `;\n`. The legacy script creates the output's parent directory; the
  multicall does the same. A string token that is not a valid JSON string (for example a C escape `\x41`) is a
  `GenError`; its message is not compared and it is not a required fixture.
- `vulkan-icd-argv` (v7.2 r2). The output is the ASCII line `[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n`, then one line
  `<byte length in decimal>:<lowercase hex of the token's UTF-8 bytes>\n` per token, in argv order. A token that is
  not valid UTF-8 is a `GenError` (legacy: `UnicodeEncodeError`; this case is not a required fixture and its message
  is not compared). The legacy script does not create the parent directory (the recipe's `mkdir -p` does); the
  multicall does not either.

**Comparable legacy message (v7.2 r2, review PT-01-9 R7).** The comparable legacy message of a failing legacy run is:
- for `fail()`, the stderr text without the `gen_vulkan_unsupported: ` prefix and the final newline;
- for an uncaught exception, the text after the first `: ` on the last stderr line (after the exception's possibly
  qualified name). For the catalogue sweep's `ValueError((name, kind))` this is Python's tuple repr,
  `('<name>', '<kind>')` or `('<name>', None)`; for `gl-fragment`'s missing markers it is `substring not found`, and
  for its fragment check `Production fragment source was not identified`. The port produces that exact text.

`expected.err` holds this comparable message, not the raw stderr. `RECORDING.txt` keeps the raw stderr's SHA-256.
`gen-parity` compares the same extraction. A `GenError`'s text is the comparable message.

**Canonical output bytes** (every generator): the bytes `generate()` returns, exactly. They MUST be non-empty, valid
UTF-8 with no byte `0x0D` and no BOM, use `\n` line endings, and end with exactly one `\n`. `mod.rs` asserts this
after every `generate()`; a violation is a tool bug (70), never written. No normalisation is applied when comparing:
`--check` and the gate compare the file's bytes with the generated bytes. (The legacy `--check` reads in text mode
and accepts CRLF; the port does not. This is accepted as stricter, and `gen-parity` compares generated outputs, not
check verdicts.) An output is written atomically (8.1, temporary file in the output's directory, `rename`); on any
error nothing is written. The legacy catalogue-sweep script opened its output first and could leave a truncated file.

**Multicall `osvgpu-gen` (the build step).** The job creates `<scratch>/bin/osvgpu-gen` as a symlink to the running
`rounds` binary, beside `osvgpu-catgen` and `osvgpu-sign` (4.4), and passes `OSVGPU_GEN=<scratch>/bin/osvgpu-gen` as a
make argument to **every** make invocation it runs: both `rounds build` invocations (4.3) and every `make` gate suite
(6.4) (8.5). Invoked under that name, `rounds`:

- takes the generator name as its first argument and the rest exactly as in the table (the legacy argv). Any other
  argv, a `build`-kind generator given `--check`, or an unknown name: exit 127 with
  `rounds osvgpu-gen: unexpected call: <argv>` on stderr;
- reads the inputs from the paths given (make resolves them relative to `windrivers2/`), without the toolchain digest
  check: inside the build view, the system part is verified before the build (4.4);
- writes: exit 0, nothing on stdout (also where the legacy script printed: `gl-fragment` printed the resolved
  output path; make logs only, and `gen-parity` does not compare stdout); `--check`: exit 0 (nothing on stdout; the
  legacy `--check` printed `table matches the registry`) when the named file's bytes equal the generated bytes, else exit
  1 with `rounds osvgpu-gen <name>: <output> differs` on stderr; a `GenError`: exit 1 with
  `rounds osvgpu-gen <name>: <message>` on stderr; an I/O error: exit 1 with `rounds osvgpu-gen <name>: <path>:
  <error>`; a broken canonical-output invariant: exit 70.

The job creates the `osvgpu-gen` link for every job that runs make, gate jobs included. The link is used by absolute
path, so it works under `deny-bin` as well (v7.2 r2, review PT-01-9 R3). `osvgpu-gen` does not read
`ROUNDS_DRIVER_TOOLCHAIN` (8.5) and needs no toolchain.

**Makefile (PT-39; the side-by-side form until PT-43).** PT-39 adds the line `OSVGPU_GEN ?=` and changes exactly the
recipe lines of the targets `vulkan-unsupported-table`, `vulkan-unsupported-table-check` and
`$(VULKAN_CATALOG_TABLE)` (`Makefile:1565`, `:1568`, `:1575` at `0baec4d00`), and, for the v7.2 r2 rows, the recipe
lines of `$(BUILD)/production_gl_fragment.h` and `$(BUILD)/vulkan-icd-argv.record` (`Makefile:1854` and `:1047` at
`0baec4d00`; the latter keeps its `@` prefix), so that the program is chosen by the variable and the argv is
unchanged:

```make
OSVGPU_GEN ?=
vulkan-unsupported-table:
	$(if $(OSVGPU_GEN),$(OSVGPU_GEN) vulkan-unsupported,python3 tools/gen_vulkan_unsupported.py) "$(VK_REGISTRY)" tests/vulkan_unsupported_commands.txt $(VULKAN_UNSUPPORTED_TABLE)
vulkan-unsupported-table-check:
	$(if $(OSVGPU_GEN),$(OSVGPU_GEN) vulkan-unsupported,python3 tools/gen_vulkan_unsupported.py) --check "$(VK_REGISTRY)" tests/vulkan_unsupported_commands.txt $(VULKAN_UNSUPPORTED_TABLE)
$(VULKAN_CATALOG_TABLE): ...unchanged prerequisites...
	@mkdir -p "$(@D)"
	$(if $(OSVGPU_GEN),$(OSVGPU_GEN) vulkan-catalog-sweep,python3 -B tools/gen_vulkan_catalog_sweep.py) nvos/catalog.json "$(VK_CATALOG_REGISTRY)" tests/vulkan_registry_supplement.xml "$@"
$(BUILD)/production_gl_fragment.h: ...unchanged prerequisites...
	$(if $(OSVGPU_GEN),$(OSVGPU_GEN) gl-fragment,python3 -B tools/extract_gl_fragment.py) --source src/um/osvgpu_gl_icd.cpp --output $@
$(BUILD)/vulkan-icd-argv.record: FORCE
	@mkdir -p "$(BUILD)"
	@$(if $(OSVGPU_GEN),$(OSVGPU_GEN) vulkan-icd-argv,python3 tools/record_vulkan_argv.py) --output "$@.new" -- $(vulkan_icd_compile_args)
	@cmp -s "$@.new" "$@" && rm -f "$@.new" || mv -f "$@.new" "$@"
```

A hand-run `make` (no `OSVGPU_GEN`) keeps the legacy route; the tool always passes the variable, so the round loop
runs no interpreter for these steps. The `default` package does not depend on the two Vulkan registry outputs or
on `production_gl_fragment.h` (no `wddm-trial-package` prerequisite reaches them); it does contain
`vulkan-icd-argv.record` (as `VULKAN-ICD-ARGV`). PT-39's handoff shows the rule-6 comparison set (4.4) unchanged, and
`$(BUILD)/vulkan_catalog_sweep.inc`, `$(BUILD)/production_gl_fragment.h` and `$(BUILD)/vulkan-icd-argv.record`
byte-identical with and without `OSVGPU_GEN`. PT-43 deletes the `python3` branches, the `$(if …)` and the two
`tools/*.py` prerequisites of `$(VULKAN_CATALOG_TABLE)` (`tools/gen_vulkan_catalog_sweep.py`,
`tools/gen_vulkan_unsupported.py`; `Makefile:1573` at `0baec4d00`) and the `tools/extract_gl_fragment.py`
prerequisite of `$(BUILD)/production_gl_fragment.h` (`Makefile:1853`), leaving `$(OSVGPU_GEN) <name>`; otherwise
make stops with "No rule to make target" once the scripts are deleted (v7.2 r2, review PT-01-9 F4). Adding
`OSVGPU_GEN` to the make arguments changes the golden argv. Whichever of PT-09 and PT-39 lands second adds
`OSVGPU_GEN` to PT-09's golden argv test. If PT-09 is already on main, the PT-39 patch also increments
`BUILD_RECIPE` (2.1) (v7.2 r2, review PT-01-9 R5).

**Command.**

```
rounds gen list                                     -> {schema:"rounds.gen-list/1", generators:[{name, kind, output, legacy (string or null)}], exit_code: 0}
rounds gen <name> [--check] [--path <work-clone>]   -> {schema:"rounds.gen/1", name, mode, path, output, sha256, bytes, status, error, exit_code}
```

- `<name>` must be a `checked-in` generator. A `build` generator is refused (2): `refused: generator <name> writes a
  build output; it runs only inside a build`. An unknown name is refused (2).
- It runs in a work clone (the current directory or `--path`), and is refused (2) when the directory is `W/src` or not
  a work clone (4.2), the same rule as `nvos catalog generate` (4.17). It reads the inputs and writes the output in
  that clone's working tree. Staging the result is the agent's `git add`.
- Fields: `mode` is `"write"` or `"check"`; `path` the clone; `output` the repository path; `sha256` and `bytes`
  describe the generated bytes (null when `status` is `"error"`); `status` is one of `written` (write, file changed),
  `unchanged` (write, file already equal; the file is not rewritten), `matches` (check, equal), `differs` (check, not
  equal or missing), `error` (a `GenError`); `error` is the message (string) or null.
- Exit codes: 0 for `written`, `unchanged`, `matches`; 1 for `differs` and `error` (verdicts, printed as the output
  object, 4.0); 2 refused (above; toolchain modified); 4 an I/O error on an input or the output (error document,
  `detail: {step: "gen", timeout_s: null}`) or the 120 s timeout (8.4); 64 usage; 70 internal.
- It is not a job: no `tmp/jobs/`, no ledger entry (the output is a file of the clone). It appends to `audit.jsonl`
  (4.0).

**Gate.** Two builtin suites (6.4): `generated` checks every `checked-in` output of the tree against its generated
bytes; `gen-parity` (until PT-43) proves the port against the legacy script on the tree's real inputs, for every
generator with a legacy script and file inputs, `build` kind included (`vulkan-icd-argv` is proven by the build,
above).

**Proof before cutover** (testing rule 3; ledger rows to `verified`):

1. **Recorded fixtures**, `tools/rounds/tests/fixtures/gen/<name>/<case>/`: input files (`.xml`, `.txt`, `.json`; a
   reduced `vk.xml` may be edited by hand, as data), and either `expected` (the legacy output bytes) or `expected.err`
   (the legacy stderr) with `expected.exit`. Every expected file is recorded by running the legacy script with
   `python3 -B` from `windrivers2/tools/` of the base checkout; `RECORDING.txt` in each generator's directory lists the
   exact command, the base commit and the SHA-256 of each recorded file. Each generator has at least one output case
   and the error cases its legacy script can reach with small inputs (for `vulkan-unsupported`: a duplicate command, a
   command not in the registry, a Vulkan 1.0 command, an unknown extension in `depends`, more than `MAX_PROVIDERS`
   providers; for `vulkan-catalog-sweep`: an extension of a type other than `device`/`instance`, and one without a `type`; for
`gl-fragment`: a missing `bool initialize_draw(` marker, a missing end marker, a fragment without `cbuffer Fragment`;
for `vulkan-icd-argv`: no error case, and output cases with zero tokens and with a token containing a space and a
non-ASCII character). Unit tests in
   `rounds-core` run `generate()` on each case and compare bytes or message.
2. **Real inputs**, in the gate on the candidate tree: `generated` passes (the checked-in
   `vulkan_unsupported_table.inc` was written by the legacy script; legacy `--check` passes on main `6eb5592b4`), and
   `gen-parity` passes for every generator it covers; `vulkan-icd-argv` is proven by the byte-identical
   `default` package (above).
3. **Determinism**: a test runs each generator twice on the same fixture from two different working directories and
   compares bytes.
4. **Mutants**: at least two per generator, each caught by a fixture case (for example: providers in sorted instead
   of document order; the supplement line printed unconditionally; `choose` without the name tie-break).
5. The ledger rows move to `ported` when the patch merges, and to `verified` with `evidence` naming the gate job on
   `main` in which `generated` and `gen-parity` passed.

## 5. Configuration, roles and access

### 5.1 `tools/rounds/config/rounds.toml` (checked in)

```toml
schema = 1
[edi]
ssh_host = "edi"                 # ssh alias; credentials live with `serve` after PT-32
root = "/mnt/vgpu"
tool_dir = "/usr/local/libexec/rounds"
slots = ["c01", "c02", "c03", "c04"]
input_roots = ["/mnt/support"]   # read-only roots the host group may read (10.1)
[toolchain]
driver = "<digest>"
rust = "rust-1.100.0"
[budget]
cpu_percent_max = 85
mem_percent_max = 85
job_dir_gib_max = 10
free_gib_min = 100
build_jobs = 4                   # -j for make and cargo
admitted_grace_s = 60            # 8.6
disk_poll_s = 10                 # 8.7
[git]
user_name = "mickys"
user_email_from = "src"          # copied from W/src git config, never written here
[merge]
push_remote = "origin"           # decision D3; "" disables pushing
[board]
t3kb = "/usr/local/bin/t3-kb"
board = "thread"
thread_id = "e2857922-27e2-4c38-9b68-5e682ab9f7be"
cwd = "/root/.t3/projects/vgpu-drivers"
agent = "rounds"                 # the agent name the tool posts as
[[schedule]]                     # run by `serve` (4.16)
name = "repro-main-default"
at_utc = "03:00"
argv = ["build", "main", "--profile", "default", "--verify-repro"]
[[schedule]]
name = "gc-daily"                # 4.14 trigger
at_utc = "04:00"
argv = ["gc", "--apply"]
[attribution]                    # model name -> Co-Authored-By line
```

- **Board argv.** `t3-kb` is called with the environment variable `T3_KB_THREAD=<thread_id>` and the arguments
  `<tool> card=<n> board=<board> thread_id=<thread_id> cwd=<cwd> agent=<agent> ...`.
  - `kb_get_card` is used for reads (4.14) and `kb_comment`/`kb_attach` for posts (7.3).
  - The output is JSON. The tool reads only `column` (and the card number to check it).
  - PT-34 records the real exchanges as fixtures (9.8).

### 5.2 Roles and the commands each may call

| Command | worker | fixer | reviewer | coordinator | publisher | owner |
|---|:-:|:-:|:-:|:-:|:-:|:-:|
| `work start/status/list/drop` (start `--ref` included) | ✓ | ✓ | ✓ | ✓ | | ✓ |
| `build` (all forms), `gate` | ✓ | ✓ | ✓ | ✓ | | ✓ |
| `submit` | ✓ | ✓ | | ✓ | | ✓ |
| `run` (no `--slot`, no `--no-post`) | ✓ | ✓ | ✓ (rerun) | ✓ | | ✓ |
| `review` (verdict) | | | ✓ | | | ✓ |
| `review show` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `review override` | | | | | | ✓ |
| `merge`, `merge --push` | | | | ✓ | | ✓ |
| `queue list`, `result show/diff/verify`, `status`, `version`, `slot status`, `custody show`, `base list`, `toolchain verify/list`, `gc` (dry run), `gc --report`, `migration *` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `queue cancel` of the caller's own waiting job | ✓ | ✓ | ✓ | ✓ | | ✓ |
| `queue priority`, `queue cancel` (any job), `run --slot/--no-post`, `result post` | | | | ✓ | | ✓ |
| `child *`, `slot quarantine-release`, `custody take`, `host-admission resume`, `base build/publish`, `self *`, `gc --apply`, `toolchain import` | | | | ✓ | | ✓ |
| `gen <name>` (with or without `--check`; writes only in a work clone, 4.18, v7.2) | ✓ | ✓ | ✓ | ✓ | | ✓ |
| `gen list` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `nvos catalog generate`, `nvos changelog add` (both write only in a work clone; the result is submitted like any change) | ✓ | ✓ | ✓ | ✓ | | ✓ |
| `nvos release prepare/preview`, `nvos assets list`, `nvos assets prune --dry-run` | | | | ✓ | ✓ | ✓ |
| `nvos release approve` | | | | ✓ | | ✓ |
| `nvos release publish` | | | | | ✓ after an approved preview | ✓ |

- A fixer has the worker's rights. The separate role exists so that attempts can be counted on the card.
- The sole merger X01 runs with the coordinator role while merging.
- `serve`, `mcp` and `host` are not called by agents. `host` is reachable only through the forced command after PT-32.

### 5.3 Access (PT-32, decision D2)

- Before PT-32, the CLI runs jobs in-process, or hands them to `serve` with `--no-wait`. It uses the caller's SSH access
  to Edi.
- After PT-32, the CLI and `rounds mcp` are clients of `rounds serve`.
  - `serve` runs under a dedicated account and owns the dedicated Edi SSH key, which has a forced command (D4, 3.4).
  - It holds role tokens in `tmp/state/tokens/` (mode 0600), one random 32-byte token per role per agent session.
  - A token file holds `{role, subject, issued_utc, expires_utc}`.
- Agents use the MCP server. The CLI remains for the coordinator, for tests and for agents without MCP.
- Every request is logged in `audit.jsonl` with caller, card and job ID.

## 6. Schemas

Every JSON document has a `schema` string `"<name>/<major>"`. A reader MUST refuse a major it does not know. Additive
fields do not change the major; they get a changelog line here. Objects are serialised with fields in the order listed
here, maps as sorted objects, two-space indentation and a trailing newline, so the same content gives the same bytes.

### 6.1 Result document `rounds.result/1`

The `rounds.result/1` writer lives in `rounds-core::result`. PT-15 delivers it with the envelope, as part of the job
runtime (13.1). Each card adds its own kind-specific block: PT-09 `build`, PT-12 `gate`, PT-17 `merge`, PT-18 `base`
and `child` (PT-19 adds `runner_check`, 9.7), PT-21 `run`, and PT-12 the `self` block with `self install` (4.16). PT-11 adds the rule that a `run` result with a
null `binding` cannot be written (6.3). PT-34 adds `post`, `show`, `diff` and `verify`.

The common envelope is used for every kind:

| Field | Type | Notes |
|---|---|---|
| `schema` | string | `"rounds.result/1"` |
| `kind` | string | `gate`, `build`, `run`, `merge`, `base`, `child`, `self`. `build --verify-repro` is a `build` with a `repro` block. |
| `job_id` | string | Section 2 |
| `status` | string | `pass`, `fail`, `invalid`, `infra`, `quarantined`. A refusal produces an error document (4.0), not a result. |
| `exit_code` | int | 4.1 |
| `summary` | string | One line, at most 200 characters, generated |
| `created_utc`, `started_utc`, `finished_utc` | string | |
| `tool` | object | `{tool_id, commit, binary_sha256, rust_toolchain}` |
| `caller` | object | `{role, agent, card}`. `card` may be null. |
| `request` | object | Parsed arguments, as given |
| `inputs` | object | `{tree, commit (nullable), base_tree (nullable), profile (nullable), toolchain}` |
| `admission` | object | `{checked_utc, cpu_percent, mem_percent, mem_available_gib, free_gib, job_dir_gib_max, waited_ms, planned: {cpus, mem_gib}, recent_admitted: [job_id,...], edi: object or null}` (8.6) |
| `timings` | object | `{total_ms, steps: [{name, started_utc, duration_ms, status}]}` |
| `infra_events` | array | `[{kind, at_utc, step, detail, evidence (nullable path)}]`. `kind` is one of `boot-retry`, `first-boot-failed`, `timeout`, `host-command-failed`, `runner-lost`, `cancelled`, `tool-recovered`, `admission-wait`, `xid-known`, `disk-limit`, `push-failed`, `foreign-change`, `host-instability`, `install-error`, `orphan-killed`, `clock-behind-registry` (v6, 2.3; informational, it never changes the status). |
| `evidence` | array | `[{path, sha256, bytes, kind}]`. `path` is relative to `tmp/runs/<job>/`. `kind` is one of `log`, `capture`, `eventlog`, `dump`, `ringlog`, `screenshot`, `collector`, `journal`, `report`, `trace`, `other`. |
| `binding` | object or null | Required non-null for `run`; null for the others (6.3) |
| kind-specific block | object | Exactly one of `gate`, `build`, `run`, `merge`, `base`, `child`, `self`, named after the kind |

`admission.edi` is `{checked_utc, slot, mem_available_gib, slice_cpu_quota, slice_cpu_period, slice_memory_max_gib,
planned_vcpus_total, planned_mem_gib_total, gpu_free_mib, disk_free_gib}`, or null for jobs that do not start a guest.

`gate` block:

```
{ "cache": {"key", "key_text", "hit": bool, "source_job"},
  "suites": [{ "name", "needs": [..], "status": "pass|fail|skipped-missing|timeout",
               "duration_ms", "log": {"path","sha256"},
               "cases": {"total","passed","failed"} | null,
               "failed_cases": ["<suite>::<case>", ...] }],
  "fails_on_base": [{"case", "status_on_base": "fail|fail-build|pass", "accepted": bool}] | null,
  "mutants": [{"name", "test", "applied": bool, "caught": bool}] | null,
  "default_unchanged": {"declared_gated": bool,
                        "differs": [{"path","base_sha256","candidate_sha256","gated": bool}],
                        "accepted": bool} | null,
  "case_compare": {"python_only": [..], "c_only": [..], "disagree": [..],
                   "mutants": [{"mutant", "python_case", "c_cases": [..],
                                "outcome": "agree|c-stricter|c-weaker|survived-both"}]} | null }
```

A gate `pass` requires every suite to be `pass`. A `timeout` suite is `fail`, and so is a `skipped-missing` suite.

`build` block:

```
{ "artifact": {"key","key_text","path","manifest_sha256","reused": bool,
               "versions": {"driver_ver","file_version","iso_label"}},
  "repro": {"checked": bool, "identical": bool, "outcome": "identical|masked-codeview|different",
            "differences": [{"path","sha256_a","sha256_b","unsigned_sha256_a","unsigned_sha256_b",
                             "masked": bool, "masked_sha256_a","masked_sha256_b"}]} | null,
  "compare": [{"profile","base_key","base_identity": {"seq","driver_ver","source_date_epoch"},
               "candidate_tree","files": [{"path","sha256","bytes","role"}],
               "differs": [{"path","base_sha256","candidate_sha256","gated": bool, "masked": bool}]}] | null }
```

v7.2 (PT-08-1): `repro.outcome`, and `masked` on every `differences` and `differs` entry (`false` except under the
CodeView mask of 6.2); `masked_sha256_*` are `null` except on the signed SYS entry under 6.2's mask, where they are
the masked digests of the two unsigned images (6.2 step 1). `outcome` is `identical` when
`identical` is true, `masked-codeview` under 6.2's mask, otherwise `different`.

v6 (review PT-01-5 R1): `repro.differences` and `compare[].differs` are objects (v5 had paths only), so a
difference names both digests; `unsigned_sha256_*` are `null` for files that are not signed PE files.
`compare[].files` is the compare build's file list (4.3 `--compare`; the compare build is never an artifact, so this
is its only record). A path present on one side only is a difference with `null` on the other side. v7 (review
PT-01-6 R3, R4): every `differs` entry carries `gated` (4.3 `--compare` step 3: true for every role except `test`
and `iso`); `default_unchanged.differs` uses the same entry shape, and `default_unchanged.accepted` is false exactly
when `declared_gated` is true and some entry has `gated: true`. `case_compare.mutants` has one entry per mutant
run by `case-compare`, with the outcome of 6.4 "Direction".

`run` block:

```
{ "slot", "base_id", "snapshot": {"key","used": bool} | null, "cold": bool,
  "tests": [{ "name", "manifest_sha256", "session", "profile",
              "reference": {"kind": "warp|basic-render|none", "capture_key": str|null, "reused": bool},
              "status": "pass|fail|invalid|infra|quarantined|not-run",
              "exit_code": int|null, "expected_exit": int, "exit_line_ok": bool, "attempt": int,
              "judged_lines": [{"pattern","line","reference_line": str|null,"ok": bool}],
              "unmatched_patterns": [..],
              "duration_ms", "evidence": [path,...] }],
  "collectors": [{"name","version","status","outputs":[path,...]}],
  "ring_log": {"path","sha256","events": int} | null,
  "batch": {"refs":[..], "attribution": [{"test","ref"}], "bisect_steps": int} | null,
  "quarantine": {"reason": "xid|xid-unattributed|foreign-change|uncertain-guest", "xid": int|null, "pid": int|null, "mdev": str|null, "journal": path|null} | null }
```

The run status is the worst test status, ordered `quarantined > invalid > infra > fail > pass`. A test that did not run
because of an earlier status is `not-run` and does not change the order.

`merge` block: `{refs: [{ref, old_tree, new_tree, patch_id, review_id, carried_review: bool, gate_job, commit}], main_before, main_after, pushed: bool}`.

`base` block: `{base_id, recipe, recipe_sha256, components: {windows_build, virtio_win, balloon_driver, runner_tool_id}, gate: {...as recorded in base.json}}`.

`child` block: `{slot, action: "reset|start|stop|status|runner-check|define", domain_state_before, domain_state_after, attempts: int, host_exit: int, runner_check: {cases: [{name, status: "pass|fail|skipped", detail: str|null, duration_ms}], hello: object} | null}`. `runner_check` is non-null only for `runner-check` (9.7).

`self` block: `{commit, tool_id, binaries: [{name, sha256, bytes}], config: [{name, sha256}], switched_current: bool}`.

### 6.2 Artifact manifest `rounds.artifact/1`

```
{ "schema", "key", "key_text", "tree", "commit", "profile": {"name","digest","switches":{..},"risk"},
  "toolchain", "recipe", "source_date_epoch",
  "versions": {"driver_ver","file_version","iso_label","seq","date","n"},
  "files": [{"path","sha256","bytes","role": "sys|umd|exe|inf|cat|pdb|iso|installer|test|other",
             "unsigned_sha256": str|null}],
  "build_log": {"path","sha256"}, "built_utc", "duration_ms" }
```

Repro rule (PT-08; v6, review PT-01-5 R1): two builds of the same identity (2.1) are identical when every
`files[].sha256` matches, for every role, `cat` and `iso` included. There is no normalisation: the catalogue GUID
and time and the signing time are fixed by the identity (4.4), and the ISO times by 4.3 "ISO". `unsigned_sha256`
(the SHA-256 of a signed PE file with the Authenticode certificate table and the PE checksum zeroed; `null` for
other files) is recorded for diagnosis only: a difference report shows whether two PE files differ only in their
signature. It never makes two builds identical. `repro.signature_rule_applied` is removed from the `build` block
(it was always false once signing is deterministic). PT-08's test builds one key twice in two scratch paths at
least one second apart and requires every file identical; its mutants make the `osvgpu-sign` multicall drop
`-time`, and make the ISO step skip the time fixing, and each must fail `--verify-repro`.

**Symbol-enabled profiles: the CodeView mask (v7.2, PT-08-1; coordinator decision 2026-12-03).** With
`OSVGPU_KMD_SYMBOLS=1` the linker gives the PDB the absolute build paths and a path-dependent GUID; the age stays 1.
PT-08-1 measured that the unsigned SYS then differs only in the 16-byte GUID of its CodeView `RSDS` record (PT-08-1
measured 8 of the 16 GUID bytes differing), and the signed SYS, the catalogue, `SHA256SUMS` and the ISO differ only as
a result. Driver build flags do not change outside PT-31 without owner sign-off, so for a profile whose switches set
`OSVGPU_KMD_SYMBOLS=1` (6.6), and only there, the repro check (`--verify-repro` and the `--compare` file pairs, 4.3)
accepts exactly this difference (v7.2 revision 2, review PT-01-9 R1):

1. **SYS image.** The mask needs both sides built in the job's scratch: always true for `--verify-repro` (4.3); in
   `--compare` only when the base key was built, not reused, in the same job. A reused base side keeps neither the
   unsigned SYS nor `logs/multicall.jsonl`, so its entries stay `masked: false` (they never gate:
   `default-unchanged` compares only `default`, 6.8) (v7.2 revision 3, N7). On a side built in the job's scratch,
   the unsigned linker output `<scratch-x>/build/osvgpu-wddm.sys` exists. Each has exactly one debug directory entry of type
   `IMAGE_DEBUG_TYPE_CODEVIEW` whose record starts with `RSDS`, at the same file offset on both sides. The two
   unsigned files MUST have the same length and the same bytes except the 16 GUID bytes at record offset 4.
   `masked_sha256_a`/`_b` are the SHA-256 of each unsigned file with those 16 bytes zeroed (equal under this rule,
   recorded for diagnosis). The age (record offset 20) and the PDB file name that follows are not masked.
2. **Files derived from the SYS.** The signed SYS, the catalogue (`cat`), `SHA256SUMS` and the ISO (`iso`) are each
   made again, **for each side**, in the job's scratch from that side's own inputs, by the step the build ran:
   - `osvgpu-sign` for the SYS;
   - `osvgpu-catgen` then `osvgpu-sign` for the catalogue;
   - for `SHA256SUMS`, the `sha256sum` text format over `DRIVER-VER`, `select.exe` and the package files in C-locale
     glob order;
   - the 4.3 ISO step with its fixed times.

   Each re-made file MUST be byte-identical to that side's file. Together with step 1 and item 4, this proves that
   the two sides' derived files differ only through the SYS and the PDB, without parsing a signature, a catalogue or
   an ISO. For this purpose the `osvgpu-catgen` and `osvgpu-sign` multicalls append their exact argv and working
   directory (relative to `<scratch>/src/windrivers2`) to `<scratch>/logs/multicall.jsonl` during every build (PT-07
   records them, PT-08 replays them).
3. **PDB.** The `pdb` file of that SYS is recorded with both digests and not compared (it carries the absolute
   paths).
4. **Everything else** is compared exactly as above. Any other difference makes the files different. So does a
   missing, second or differently placed `RSDS` record, or a failure of step 1 or 2.

When the only differing files are the signed SYS, the PDB, the catalogue, `SHA256SUMS` and the ISO, and steps 1 and
2 hold, `repro.outcome` is `"masked-codeview"` (6.1) and the verdict is `pass`. `identical` stays `false`. Those
entries keep both raw digests, carry `masked: true`, and on the signed SYS entry also `masked_sha256_a`/`_b` of
step 1. In `--compare`, such entries carry `masked: true` and never fail `default-unchanged`. The `default` profile
sets no symbols, so it is unaffected and stays exact. PT-31 may later make the PDB and its GUID deterministic; it
then removes this mask with a contract change. PT-08's tests for the mask include three mutants, each of which MUST
give `different`: side B's SYS signed without `-time`; side B's catalogue corrupted by one byte; one extra differing
byte of the unsigned SYS outside the GUID.

### 6.3 Binding block (PT-11)

```
{ "artifact_key", "tree", "profile",
  "binaries": [{"role": "sys|umd|exe|runner", "guest_path", "sha256", "expected_sha256", "match": bool}],
  "driver_store_path",                       // read from the device, not assumed
  "runner": {"tool_id", "sha256"},
  "base_id", "base_recorded": bool,
  "windows_build",                           // "10.0.26100.<ubr>"
  "host": {"nvidia_driver_version", "vgpu_manager_version", "mdev_type"},
  "reference_capture_keys": [..],
  "tree_is_ancestor_of_candidate": bool | null,
  "checked_utc" }
```

The run is `invalid` in any of these cases:

- any `match` is false;
- `base_recorded` is false;
- the artifact tree differs from the requested tree.

The result writer refuses to finish a `run` result whose `binding` is null: it ends the job `internal` (70) instead.
So no run result without a binding block can exist or be posted; `result post` checks it again (4.13).

`tree_is_ancestor_of_candidate` is computed when the result is shown or diffed against a later candidate. It is false
when the result's tree is no longer an ancestor of, or equal to, that candidate.

### 6.4 Gate suites, `tools/rounds/gate.toml` (PT-12)

```toml
schema = 1
[[suite]]
name = "make-test"           # ^[a-z0-9-]+$
needs = ["host"]             # subset of host, wine, wdk, rust, mingw
make = ["-C", "windrivers2", "test"]   # the make arguments; or `cargo = [...]` or `builtin = "<name>"`
timeout_s = 1800
results = "exit"             # exit | rounds-ctest | cargo-test
```

These suite names are fixed:

- `make-test`, `wddm-check`, `test-umd` and `present-pitch` (target `test-wddm-present-pitch`);
- `python-tests`, until PT-43;
- `generated` and, until PT-43, `gen-parity` (v7.2, 4.18), both `builtin`, entries below;
- `c-tests` (PT-37+), `tool-lint` and `tool-tests` (1.1, 1.5);
- `manifests`, which validates every `*.test.toml` and `profiles.toml`, checks each manifest's make target (6.9), and
  checks switch names (6.6);
- `migration-ledger`, which is `rounds migration check` (12.3);
- `case-compare` (PT-38), `fails-on-base`, `mutants` and `default-unchanged`;
- `script-ban`, after PT-43.

`builtin` suites are implemented in the tool. The tool sets `BUILD`, `TMPDIR`, `WINEPREFIX` and the toolchain
variables (8.5). A suite cannot set its own environment, and no suite command passes through a shell.

**Generator suites (v7.2, 4.18).**

```toml
[[suite]]
name = "generated"
needs = ["host"]
builtin = "generated"
timeout_s = 300
results = "exit"
[[suite]]
name = "gen-parity"          # removed by PT-43 with `python-tests`
needs = ["host"]
builtin = "gen-parity"
timeout_s = 600
results = "exit"
```

- `generated`: for every `checked-in` generator, generates from the gated tree's inputs (4.18 fixed inputs, `vk.xml`
  from the verified driver toolchain) in memory and compares with the tree's output file. It fails on any `differs`
  or `error`. Its log `evidence/gate/generated/generated.json` is
  `{schema:"rounds.gen-check/1", outputs:[{name, output, expected_sha256 (null if missing), actual_sha256 (null on error), status, error}], exit_code}`
  with the 4.18 `status` values.
- `gen-parity`: for every generator with a legacy script and file inputs (every row except `vulkan-icd-argv`, 4.18), runs the legacy script (`python3 -B <script> <the table
  argv>`, from `<scratch>/src/windrivers2`, output into `<scratch>/gen-parity/<name>/legacy`) and `generate()` on the
  same inputs, and compares bytes. A legacy failure and a Rust `GenError` with the same comparable message (4.18)
  agree; anything else
  fails. Its log has the same shape with `expected_sha256` = legacy, `actual_sha256` = Rust.
- Both run without `make`, so `OSVGPU_GEN` does not apply. PT-12 adds the entries; PT-39 implements the builtins
  (`rounds-core::gen`) and PT-12 wires them, in whichever order they land (as for `c-tests`, 13).

**Host-only isolation for `make-test` (PT-12, from the PT-04-2 review).** The static `check-host-test` guard can be
evaded, so the `make-test` suite also runs with `PATH=<scratch>/deny-bin:<toolchain>/bin` and no `WINEPREFIX`.
`deny-bin/` holds symlinks to the running `rounds` binary named `wine`, `wine64`, `wineserver`, every
`x86_64-w64-mingw32-*` program of the toolchain, `clang` and `clang++`. Invoked under one of those names, `rounds`
(multicall mode `deny-stub`) does this:

- for `clang`/`clang++`: if any argument is `-target`/`--target` followed by, or equal to, a value containing
  `windows`, `win32` or `mingw`, deny; otherwise `exec` the toolchain program of the same name with the same
  arguments;
- for every other name: deny.

Deny means: append `{name, argv}` to `<scratch>/deny.jsonl`, print `rounds deny-stub: <name> is not allowed in
make-test` to stderr and exit 127. The suite fails if `deny.jsonl` is non-empty, whatever make's exit code.
PT-04's `mk/check-host-test.mk:27` pattern is also widened by PT-12 to catch `clang -target x86_64-pc-win32`.

The C test result format (`rounds-ctest`, PT-37) puts one line per case on stdout, then a final summary line:

```
CASE <case-name> PASS
CASE <case-name> FAIL <one-line reason>
SUITE <suite-name> total=<n> passed=<n> failed=<n>
```

Other lines are ignored. A missing `SUITE` line makes the suite fail. Case names keep the Python test names
(`test_xxx`), so that coverage can be compared.

**The `c-tests` suite (v5, PT-37-1 contract requests 1–4).**

- **Make target (request 1).** The phony target `test-c` runs only the C host-test binaries. PT-37 defines it once
  in the fragment `windrivers2/mk/host-tests/000-c-tests.mk` (the Makefile already includes `mk/host-tests/*.mk`,
  `Makefile:1900`, so the Makefile is not edited). Each C test fragment registers its binary three ways: `test:
  $(BUILD)/<bin>` and `HOST_TEST_CASES += <bin>` as today (so `make test` still runs it), plus `test-c:
  $(BUILD)/<bin>` and `C_HOST_TEST_CASES += <bin>`. The `test-c` recipe first prints `SUITES <n>`, where `<n>` is
  `$(words $(C_HOST_TEST_CASES))`, then runs each `$(host-test-<bin>)` in list order, one after the other. The
  suite entry, added by whichever of PT-12 and PT-37 lands second (13):

  ```toml
  [[suite]]
  name = "c-tests"
  needs = ["host"]
  make = ["-C", "windrivers2", "test-c"]
  timeout_s = 600
  results = "rounds-ctest"
  ```

  `c-tests` runs under the same host-only isolation as `make-test` (deny stubs, no `WINEPREFIX`, above), and
  PT-37 adds `test-c` to the goals that `mk/check-host-test.mk` audits.
- **Several binaries (request 2).** Every binary prints its own `CASE` lines and then exactly one `SUITE` line. The
  `SUITE` name is the binary's Python module name without `c_` (`test_wddm_resource_handles` for
  `c_test_wddm_resource_handles`), unique within `c-tests`. The gate parses the output and fails the suite unless:
  the `SUITES <n>` line is present; exactly `n` `SUITE` lines with distinct names follow it; each has
  `total = passed + failed` and `total` equal to the number of `CASE` lines since the previous `SUITE` line; the
  sum of `failed` is 0; and make exits 0. The gate result carries the summed counts and one entry per suite.
  **Runner self-test (v7.1, PT-37-2 question; review PT-01-7 opinion).** A suite whose name starts with
  `test_ctest_` is the runner's own self-test: it has no Python counterpart (its `SUITE` name is the binary name
  without `c_`), its cases are listed only in `case-compare`'s `c_only` (not a `case-compare` failure), and it must pass like any other suite. Its
  shape is one binary `c_test_ctest_runner` (SUITE `test_ctest_runner`) whose cases run inner failing and hanging
  probes (a hung case, a signal, fork-then-return, fork-then-fail) through `ctest_run_case` in a child with stdout
  and stderr captured, and assert the timeout, the signal kill and that no descendant survives; no inner `CASE` or
  `SUITE` line reaches the gate's stdout. There are no expected-failure suites.
  **C-only infrastructure suites (v7.2, review PT-23-2 finding 3).** The rule generalises: a `test-c` suite that tests
  test infrastructure and ports no Python module (today `test_native_harness`, PT-23-2) is declared in
  `windrivers2/tests/host/case-map.toml` as

  ```toml
  [[c_only]]
  suite = "test_native_harness"     # the SUITE name; for such a suite, the binary name without a `c_` prefix if any
  reason = "PT-23 native probe harness self-test; no Python counterpart"   # non-empty
  ```

  Such a suite, and every `test_ctest_*` suite (undeclared, as above), must pass like any other; its cases are listed
  in `case-compare`'s `c_only` and are not a `case-compare` failure. `case-compare` fails when a `[[c_only]]` suite
  names a Python module that exists (`python-tests::<suite>::…`), when it names a suite that `test-c` did not print,
  or when it repeats a suite. Any other suite whose name is not a Python module fails `case-compare` as before.
- **Case IDs (request 3).** A C case's ID is `c-tests::<suite>::<case>` (it matches the suite case regex of 2),
  for example `c-tests::test_wddm_resource_handles::test_churn_past_handle_space`. Case names need be unique only
  within their binary. `change.toml` `new_tests` and mutant `test` (6.8) use this three-part form. The Python side
  is `python-tests::<module>::<case>`.
- **Script-style Python suites (request 4, for PT-38 `case-compare`).** A Python test file without `unittest` cases
  counts as one case named after its file: `python-tests::<module>::<module>`. Its C port maps to it through
  `windrivers2/tests/host/case-map.toml` (machine-readable; the README table may repeat it for readers):

  ```toml
  schema = 1
  [[map]]
  python = "python-tests::test_wddm_resource_handles::test_wddm_resource_handles"
  c = ["c-tests::test_wddm_resource_handles::test_fixed_handles_asserted", "..."]
  ```

  `case-compare` treats a mapped Python case as covered when every listed C case exists; it agrees when the Python
  case and all listed C cases have the same verdict (all pass, or the Python case fails and at least one C case
  fails). Unmapped cases compare by identical `<module>::<case>`. A C case listed in two maps, or a map naming a
  missing case, fails `case-compare`.
- **Direction (v6; review PT-01-5 item 4; owner decision 2026-12-03, D13).** Brief testing rule 4 ("must agree …
  on mutants") reads "C is never weaker" for mutants. On the tree, every mapped and unmapped case must agree as above. On a
  mutant, the outcome is one of four (v7: v6 had three, with `agree` covering a mutant that survives both). `agree`:
  both kill it. `survived-both`: neither kills it. `c-stricter`: at least one listed C case fails while the Python case passes. `c-weaker`: the Python case fails while every listed C case
  passes. `c-stricter` is accepted and listed by mutant name in the `case-compare` result
  (`{mutant, python_case, c_cases, outcome}`, 6.1 `case_compare.mutants`) and in the card's handoff. `c-weaker`
  fails `case-compare`. A mutant that survives both suites has outcome `survived-both` (v7, review PT-01-6 R4); it
  is reported but is not a `case-compare` failure (the 6.8 `mutants` check decides it). The C tests run the real
  driver sources against a fake kernel (PT-37), so they can see behaviour the Python models cannot; that is the
  reason for the direction.

### 6.5 Review record `rounds.review/1`

`{schema, review_id, tree, ref, commit, patch_id, verdict: "accepted|changes", reviewer: {role, agent}, submitter, findings_sha256, findings (text), gate_job, native_jobs: [..], created_utc, carried_from: review_id|null}`

### 6.6 Profiles, `windrivers2/profiles.toml` (PT-05)

```toml
schema = 1
[profile.default]
description = "Shipped configuration"
risk = "user-mode"                         # 6.7 class; a profile raises a tree's class, never lowers it
switches = {}                              # NAME = integer
[profile.gpummu]
description = "GPU MMU path"
risk = "memory-management"
switches = { OSVGPU_INTERNAL_GPUMMU = 1 }
```

- **Allowed switch names.** A name MUST match one of these:
  - `^OSVGPU_(INTERNAL|DIAGNOSTIC|EXPERIMENTAL|ENABLE|TRIAL)_[A-Z0-9_]+$`;
  - exactly `OSVGPU_DDI_TRACE` or `OSVGPU_KMD_SYMBOLS`.
- It MUST also be assigned with `?=` in the Makefile (or its fragments, PT-04).
- **Values** are integers from 0 to 2^31−1.
- **Tool-owned variables**, which a profile MUST NOT set (the `manifests` suite refuses them):
  - `WDDM_DRIVER_VER` (2.3);
  - `OSVGPU_PACKAGE_DIR`, `OSVGPU_WGL_PACKAGE_DIR`, `OSVGPU_RELEASE_DIR`;
  - `OSVGPU_CERT`, `OSVGPU_KEY`, `OSVGPU_CERT_DER`, `OSVGPU_CA_CERT`, `OSVGPU_CA_KEY`, `OSVGPU_CA_DER`,
    `OSVGPU_CA_SERIAL_ARGS`;
  - `OSVGPU_SIGN`, `OSVGPU_CATGEN`, `OSVGPU_HARDWARE_ID`, `OSVGPU_CAT_OS`, `OSVGPU_CAT_OS_ATTR`;
  - `OSVGPU_COMPILER_STAGE_ARGS`, `OSVGPU_D3D_UMD_INTERFACE_VERSION`, `OSVGPU_NVENC_REFERENCE`,
    `OSVGPU_NVENC_VENDOR`;
  - every kit variable of 8.5.
- Some switches default to `1` in the Makefile (for example `OSVGPU_INTERNAL_BC3_SAMPLE`). A profile that does not
  declare such a switch gets the Makefile default. The profile digest covers declared switches only (2.1).
- **How switches reach make.** Each declared switch is passed as a make command-line argument `NAME=value`, sorted by
  name, after the tool-owned variables. Command-line variables override the Makefile's `?=` defaults; environment
  variables are not used for switches.
- **Package invocation.** `wddm-trial-package` runs as its own make invocation (4.3), because `Makefile:13–14` rejects
  other goals beside it when `OSVGPU_TRIAL_IDLE_FAULTS` is set.
- **What PT-05 delivers before PT-09.** `rounds build` does not exist until PT-09. PT-05 delivers the profile parser
  and validator in `rounds-core::profile` (allowlist, tool-owned names, `?=` check against the Makefile and
  `windrivers2/mk/**`, the canonical text and digest of 2.1, the make argument list), with unit tests, and the
  `profiles.toml` checks of the `manifests` builtin suite. PT-05's "every build in the last round's evidence can be
  expressed as tree + profile" is shown by a test that maps each recorded switch set to a profile name.

### 6.7 Risk map, `tools/rounds/risk.toml` (PT-14)

```toml
schema = 1
classes = ["test-only", "user-mode", "memory-management", "restart", "kernel-submit"]  # ascending
high = ["memory-management", "restart", "kernel-submit"]
[[rule]]
paths = ["windrivers2/src/kmd/**"]        # glob, repo-relative; `*` within a component, `**` across components
functions = ["DxgkDdiSubmitCommand*"]     # optional; a changed function body matching the pattern selects the class
class = "kernel-submit"
```

- A tree's class is the highest class across the changed paths and functions (diff from the base) and its profile.
- A changed path in `windrivers2/src/` that no rule matches is `kernel-submit`, so the default is safe. An unmatched
  path elsewhere is `test-only`.
- The map is read from the installed tool's configuration (1.6), never from the candidate.
- "Changed function body" means that a hunk of the diff lies within the braces of a C function definition whose name
  matches. PT-14 finds definitions with a lexical scan for `<name>(...) {` at file scope, and tests it on the current
  `windrivers2/src/kmd/*.c`.

### 6.8 Change declaration, `changes/<card>/change.toml` (PT-10, PT-13)

This file is part of the submitted tree, and it stays in Git after merge as the record of the change (decision D6).

```toml
schema = 1
card = 443
gated = true                               # default-profile binaries must be byte-identical to the base
new_tests = ["c-tests::test_fence::test_fence_wrap"]   # each must fail on base + test_paths (case IDs, 6.4)
test_paths = ["windrivers2/tests/fence/**"]
[[mutant]]
name = "drop-wrap-check"
patch = "mutants/drop-wrap-check.patch"    # relative to changes/<card>/; applied with `git apply` to the candidate
test = "c-tests::test_fence::test_fence_wrap"          # must fail with the mutant applied
```

- **`fails-on-base`.** Applies `test_paths` from the candidate on top of the base tree and runs each named test. It
  accepts `fail` and `fail-build` and rejects `pass`.
- **`mutants`.** Every mutant must apply cleanly and its test must fail. A surviving mutant is reported by name.
- **`default-unchanged`.** Runs `build --compare <base> <tree> --profile default` (4.3: the candidate is built with
  the base key's identity, so different version allocations never cause a difference). With `gated = true`, any
  entry in `compare[].differs` with `gated: true` (the driver package, 4.3 `--compare` step 3; v7, review PT-01-6
  R3) fails the check; `gated: false` entries (test programs and the ISO) are listed and never fail it. The gate
  result lists every entry with both digests and `gated`. With `gated = false` the differences are reported and the
  check passes. PT-10 implements `--compare`, the check and
  the gate block `default_unchanged`; PT-12's gate runs the check like any other (v6, review PT-01-5 R1). The
  `default` profile sets no symbols, so 6.2's CodeView mask never applies here; an entry with `masked: true` (another
  profile's `--compare`) never fails the check (v7.2).

### 6.9 Test manifest, `windrivers2/tests/<name>.test.toml` (PT-20)

The first example is a real manifest (PT-20-1, `windrivers2/tests/d3d11-bgra-vertex.test.toml`), checked against
`windrivers2/tests/test_d3d11_bgra_vertex.cpp`, which opens WARP itself and compares six pictures in the process:

```toml
schema = 1
name = "d3d11-bgra-vertex"
program = "test_d3d11_bgra_vertex.exe"      # built as make goal ../../build/<program> (4.3); artifact path tests/<program>
profile = "default"
session = "system"                          # system | interactive
reference = "none"                          # warp | basic-render | none (D3D9: never Wine); none: no separate reference pass
reference_args = []                         # empty: the harness default ["--reference", "<kind>"]; old probes: ["--warp"]
compare = []                                # judged patterns whose lines must equal the reference's (subset of judged)
legacy_exit_line = true                     # true only for probes not yet on the PT-23 harness (no final EXIT line)
precondition = "driver-code0"               # none | driver-code0 | desktop
args = []
expected_exit = 0
timeout_s = 600                             # 1..3600
risk = "user-mode"
judged = ["^PASS: pictures=6 of 6 failures=0$"]   # regexes over stdout lines
cards = [363]
cold = false                                # true: never from a snapshot
steps = []                                  # plan steps before the test, in order: "restart", "soak:<seconds>", "verifier:<flags-hex>", "trace:<profile>", "run:<name>" (v7)
collectors = []                             # collector module names (PT-35)
```

v6 (PT-20-1 question): v5's example (`d3d11-srgb-border` with `reference = "basic-render"` and `--size 64`) did not
match its source. `test_d3d11_srgb_border.cpp` takes no arguments, opens WARP in the same process, prints
measurements and returns 0 whatever they are (`windrivers2/notes/d3d11-srgb-border-filtering-20261130.md`), so it has
no verdict line to judge yet and gets no manifest until it has one.

**Several modes of one program (v6, PT-20-1 question).** One program may have several manifests, one per mode. Each
has its own `name` (the test identity in plans, results and 2.2 reference keys) and its own `args`, and may differ in
any other field. Rules:

- `name` is unique across manifests (2); `program` may repeat.
- Two manifests with the same `program`, `profile`, `session`, `args`, `reference_args` and `steps` (compared as
  ordered lists) are refused by the `manifests` suite (`duplicate invocation: <name> and <name>`). Two manifests whose
  `args` or `steps` differ are two tests even when their other fields match: the same probe as a plain test and
  under `verifier:<flags>` is allowed (v7, review PT-01-6 N3). `cold`, `precondition` and the judging fields are not
  part of the tuple.
- Name a mode manifest `<program stem without test_, '_' → '-'>-<mode>`, for example `d3d11-default-sampler-border`
  for `test_d3d11_default_sampler.exe --border`. The suite checks only uniqueness and the 2 regex, not the stem.
- The program is built once per artifact (4.3 builds `../../build/<program>` once even when several manifests name it)
  and stored once at `tests/<program>`.
- The inventory coverage check (PT-20) counts a program as covered when at least one manifest names it.
- `judged`, `compare` and the deadline of each mode come from that mode's recorded legacy run (testing rule 3), as
  for any manifest. Shape of a second mode, with the values left to its recording:

  ```toml
  name = "d3d11-default-sampler-border"
  program = "test_d3d11_default_sampler.exe"
  args = ["--border"]
  reference = "warp"
  reference_args = ["--warp"]       # appended to args: "--border --warp", the probe's usage `--border [--warp]` (source line 9)
  compare = ["<pattern from the recording>"]
  judged = ["<pattern from the recording>"]
  # every other field as in the first example, from the recording
  ```

**Field rules (v7, PT-20-1 review finding 9).**

- **`risk`** is a 6.7 class at least as high as its profile's `risk` (6.6) in the 6.7 order; equal or higher is
  accepted, lower is refused (2) by the `manifests` suite (`risk below profile: <name>`). A manifest may raise its
  class (for example a test with a `restart` step on `default`). In v7 the manifest class is informational: 4.9's
  high-risk check classifies the tree (6.7, `check_run_allowed`), not the manifest.
- **`program`** is a path relative to `$(BUILD)`: one or more components separated by `/`, each matching
  `^[A-Za-z0-9_][A-Za-z0-9_.+-]*$` (so no `.` or `..` component, no empty component, no `\`), the last ending in
  `.exe`; at most 200 bytes. Examples: `test_d3d11_bgra_vertex.exe`, `debug-chains/test_vulkan_debug_chains.exe`,
  `wow64/osvgpu-wow64-probe.exe`. The make goal is `../../build/<program>` (4.3), the artifact path
  `tests/<program>` (6.2 role `test`), the ISO path `tests/<program>` (4.3) and the guest path the same below the
  media root. Anything else is refused (2) (`bad program path: <name>`).
- **Regular expressions** in `judged` and `compare` use the syntax of the Rust `regex` crate 1.x as parsed by
  `regex-syntax` 0.8 with default flags (Unicode on, case-sensitive, no multi-line or dot-all flag unless the pattern
  sets one inline). The verdict (PT-23, PT-24, PT-21) matches with `regex::bytes::Regex::is_match` from the same
  locked `regex` version (1.4). **Validator and matcher (v7.2 r2, PT-20-3 review note).** One function,
  `rounds-core::verdict::compile(pattern) -> Result<regex::bytes::Regex, String>`, builds every pattern with
  `regex::bytes::RegexBuilder::new(pattern).build()` and the builder's defaults (Unicode on, UTF-8 mode off, the
  default size limits); the `manifests` suite validates by calling it, and `judge` matches with what it returns, so
  a pattern is valid exactly when the verdict can use it (a pattern over the size limit fails validation, and
  `(?-u:\xFF)` is accepted by both). Until `regex` is vendored, the `manifests` suite validates with
  `regex_syntax::Parser::new()`, which accepts a subset of that dialect and never accepts a pattern the matcher
  would refuse except by size; the card that vendors `regex` (PT-23-3) adds `compile` and switches the validator to
  it in the same patch, with a test for `(?-u:\xFF)` (valid) and an over-size pattern (invalid). Patterns
  are unanchored unless they use `^`/`$`. **Lines:** stdout is split on `\n`; one trailing `\r` is removed from each
  line; a final segment without `\n` is a line; an empty segment after the last `\n` is not. Each line is matched
  on its own, so `^` and `$` mean line start and end. "Non-empty" (rule 2) means at least one byte after the `\r`
  removal.

**Scope of "every native test" (v7, PT-20-1 review finding 6).** PT-20's inventory
(`tools/rounds/crates/rounds-core/tests/test-manifest-inventory.txt`, its own format) lists every item below with
exactly one disposition, and the coverage test fails on an item with none or two:

1. every make goal `$(BUILD)/<path>.exe` built from `windrivers2/tests/**` or named `test_*.exe` (PT-20-1's set);
2. every `$(BUILD)/osvgpu-*-test.exe` and `$(BUILD)/osvgpu-*-probe.exe` goal built from `windrivers2/src/um/`,
   including the subdirectory forms such as `wow64/osvgpu-wow64-probe.exe`;
3. every `windrivers2/tests/**/*.c` and `*.cpp` file that defines `main`, `wmain`, `WinMain` or `wWinMain` and is
   the source of no make goal.

Dispositions: `manifest` (a manifest names the program), `offline` (run on aiswarm by a gate suite, not on a guest),
`tool` (a utility that is not a test: it prints no verdict; a package helper with a verdict, such as
`osvgpu-d3d10-clear-test.exe`, the D3D10 control of #175, is a test),
`host` (a source compiled and run by a host test), `source-only` (group 3 only: no make goal, so no native run is
possible) and `unresolved` (with a reason). Groups 1 and 2 are in "every native test": each item must be
`manifest`, `offline`, `tool` or `unresolved`, and PT-24 and the coordinator work the `unresolved` list down. Group 3
is listed for visibility and is outside "every native test" until a card adds a make goal (then it moves to group 1
or 2); its dispositions are `host` or `source-only`.

**Make target.** The `manifests` suite checks that `make -n -C windrivers2 BUILD=../../build ../../build/<program>`
(the 4.3 spelling, v7) resolves for every manifest. PT-04 and PT-24 provide the targets.

**Verdict.** A test passes if and only if all of these hold:

1. `exit_code == expected_exit`;
2. the last non-empty stdout line is exactly `EXIT <expected_exit>` (`exit_line_ok`). The PT-23 harness prints it.
   Probes that are not ported yet, and have no such line, set `judged` without `^EXIT ` and
   `legacy_exit_line = true`. The check is then skipped.
3. every pattern in `judged` matched at least one stdout line. Unmatched patterns are listed in `unmatched_patterns`;
4. for every pattern in `compare`, the sequence of lines matching it equals, line for line, the same sequence from the
   reference capture. Each such line's `reference_line` is recorded, and `ok` is false where they differ.

Otherwise the test is `fail`. A test killed at `timeout_s` is `fail` (it hung). A test that could not be started is
`infra`. Each judged line's `ok` is true when the line matched (rule 3) and, for `compare` patterns, equals its
reference line (rule 4).

**Who delivers the verdict (v7.2, review PT-23-2 finding 2).** The probe side (the `EXIT` line, `--reference`,
`ROUNDS_OUT_DIR`) is PT-23-2, merged. The tool side is **PT-23-3**, on the same card: a pure module
`rounds-core::verdict` with `judge(manifest, stdout: &[u8], exit_code: Option<i32>, reference: Option<&Capture>) ->
Verdict`, which fills `exit_code`, `exit_line_ok`, `judged[]` (with `ok` and `reference_line`) and
`unmatched_patterns` of 6.1 by rules 1–4, with the line splitting and `regex::bytes` matching above. It needs no
guest: its tests use recorded stdout (PT-23-2's fixture and probe output recorded under testing rule 3). PT-21 calls
`judge` from `rounds run` and does not reimplement it; PT-24 relies on it for its ported probes. `judge` matches with `verdict::compile` (above).

**Reference pass (PT-26).**

- The reference is the same program, with `args` followed by `reference_args`. With `reference_args` empty, the
  harness default `["--reference", "<kind>"]` is used. It runs in the manifest `session`.
- The capture holds stdout, stderr, the exit code and every file the program writes under the directory named by the
  environment variable `ROUNDS_OUT_DIR`. The runner sets that variable to a fresh guest directory for each test and
  reference run.
- A capture is stored at `tmp/artifacts/references/<ref-key>/` (`capture.json` and `files/`) and reused while its key
  (2.2) matches.
- When the reference wrote files, the test run gets them in a guest directory named by `ROUNDS_REFERENCE_DIR`, so that
  a probe can compare pixels itself.
- A reference that exits non-zero, or that does not print the judged lines, makes the test `infra`, with the reference
  evidence kept.

`trace:<profile>` steps start an ETW session before the test and stop it after the test (9.4 `trace`). The `.etl`
file becomes evidence of kind `trace`.

**Prerequisite run in the same boot (v7, review PT-01-6 R5; PT-20-1 review finding 1).**

- `run:<name>`: before this test, in the same boot, job and session, the runner runs manifest `<name>`'s `program`
  with its `args`, with no reference pass and with `<name>`'s `timeout_s`. The tool judges it by Verdict rules 1–3
  with `<name>`'s `expected_exit`, `judged` and `legacy_exit_line`. Its stdout, stderr and exit code are evidence of
  kind `log` for this test. If it does not pass, this test is not run and is `fail`, and the step log names the
  prerequisite.
- `<name>` must exist, must have the same `profile` and `session`, and must have no `run:` step itself. The
  `manifests` suite refuses (2) a missing name, a self-reference and a chain.
- A `run:` step is not a test: plans and results list only the manifest that declares it.
- Steps run in the order written. A `restart` step written after a `run:` step ends the boot, so the suite refuses
  (2) a `restart` that follows a `run:` step (`run step before restart: <name>`).
- Example: `wddm-virtual-native-copy` has `cold = true`, `args = ["--copy"]` and
  `steps = ["run:wddm-virtual-native-context-only"]` (`test_wddm_virtual_native.cpp:29–30`, `:552–559`: `--copy`
  without an earlier `--context-only` in the same boot exits 5 `NO_VERDICT`).

## 7. Evidence layout and posting

### 7.1 `tmp/runs/<job-id>/`

```
result.json                 6.1
logs/job.json, logs/steps.jsonl, logs/tool.log
evidence/
  build/build.log  build/compare-<profile>.json (v6, 4.3 `--compare`)
  gate/<suite>/log.txt
  host/domain.xml  host/qemu.log  host/journal.txt  host/commands.jsonl
  guest/runner.jsonl  guest/setupapi.dev.log  guest/eventlog/<channel>.evtx  guest/dumps/<name>.dmp
  guest/ringlog.bin  guest/ringlog.txt  guest/traces/<name>.etl
  tests/<test-name>/stdout.txt  stderr.txt  judged.txt  files/<name>
  references/<capture-key>.json      (pointer to tmp/artifacts/references/<key>/)
  collectors/<name>/<outputs>
```

- Every file under `evidence/` has an entry in the `evidence` array of `result.json`.
- The job directory (`tmp/jobs/<job>/` and `tmp/runs/<job>/` together) must stay at or under 10 GiB. 8.7 enforces this
  during the job. Evidence beyond the cap is not pulled.

### 7.2 Atomic finish

`result.json` is written last, atomically (8.1). A `runs/<job>/` without `result.json` is an unfinished job.
`result show` reports it as pending (exit 7) while its job lock is held, and recovery (8.3) finishes it otherwise.

### 7.3 Card comment template (`result post`)

```
rounds <kind> <job-id>: <STATUS>
tree <short> profile <p> artifact <short key> base <base-id> slot <slot> windows <build> host <nvidia ver>
<per test: "  <name>: <status> (exit <code>, expected <e>)[, reference <kind> <short capture>]">
infra: <n> events (<kinds>)
evidence: tmp/runs/<job-id>/ (result.json sha256 <short>); removed by gc when the card is Done
```

The comment attaches `result.json`, which is the permanent record (4.14). It is generated, and nobody edits it.

## 8. Atomicity, recovery, timeouts and failure statuses

### 8.1 Atomic writes

- **File.** Write `<name>.tmp.<pid>.<8hex>` in the same directory, `fsync` the file, `rename` it over `<name>`, then
  `fsync` the directory. Temporary files are not ledgered individually. Recovery finds them by this exact name pattern,
  only in directories the ledger names (8.3 c).
- **Directory publish.** Build in `<name>.partial.<job-id>`, `fsync` its files, `rename` it to `<name>`, then `fsync`
  the parent. A name that already exists means another publisher won. The loser removes its partial directory and uses
  the winner's.
- **Append logs** (`*.jsonl`). One `write` per complete line, under the file's lock, then `fsync`. A reader ignores a
  final line without `\n`.
- **Recording before acting.** Every created path or ref is recorded `intent` in `state/ledger.jsonl` before it is
  created, and `created` after. Removal is recorded `removing`, then `removed`, the same as on Edi.

### 8.2 Locks

`flock(LOCK_EX)` is taken on `tmp/state/locks/<name>.lock`. The kernel releases it when the process dies, so a kill
never leaves a stale lock.

| Lock | Protects | Wait limit |
|---|---|---|
| `ledger` | ledger appends | 30 s, then 4 |
| `mirror` | mirror fetch, ref updates, `git gc` | 300 s, then 4 |
| `artifact-<key>` | one build per key; its `artifact-partial` against recovery (8.3 a, v7.2) | build timeout + 60 s, then 4; recovery only `LOCK_NB` |
| `versions` | version allocation | 30 s, then 4 |
| `slot-<slot>` | one writer per guest on the aiswarm side (the lease) | held for the job; taken `LOCK_NB` by the job the scheduler leased the slot to (v7.2) |
| `scheduler` | queue, admission and slot state transitions; job creation (3.3 steps 1–5); the `work start` choice of `n` and its `intent` (4.2, v7.1); never held across a clone or other git command | 30 s, then 4 |
| `work-<card>-<n>` | one `work start` reservation from `intent` to `created` (4.2, v7.1) | not waited (`LOCK_NB`) |
| `src-main` | fast-forward of `W/src` | 300 s, then 4 |
| `serve` | one `serve` instance | not waited; a second `serve` is refused (2) |
| `toolchain` | one `toolchain import` at a time, its partial directories against recovery, and its publish against `gc --apply` (4.4, v7.2) | not waited (`LOCK_NB`): an import is refused (2) when it is held; recovery skips `toolchain-partial` entries; `gc` removes no toolchain in that run |

**Lock order (v7.1, review PT-01-7 F2; completed in v7.2).** A process that holds more than one of these locks takes
them in the order

`serve`, `scheduler`, `slot-<slot>`, `work-<card>-<n>`, `mirror`, `src-main`, `artifact-<key>`, `versions`,
`toolchain`, `ledger`

and never waits for an earlier one while holding a later one. A lock taken only with `LOCK_NB` (`serve`,
`work-<card>-<n>`, `toolchain`, `slot-<slot>`, and `artifact-<key>` in recovery) never waits, so it cannot close a
wait cycle; its place in the order says which locks its holder may still wait for.

- `serve` is held for the daemon's lifetime; everything `serve` does follows the rest of the order.
- `slot-<slot>` is taken `LOCK_NB` by the job that admission (under `scheduler`) marked as the slot's lease, and held
  for that job. A run job holding it may later wait for `scheduler` for a slot state transition: this is allowed
  because `slot-<slot>` is never waited for (v7.2).
- `artifact-<key>` and `versions` (v7.2 revision 2, F1; PT-06-2 review finding 4). A build job takes
  `artifact-<key>` after admission has released `scheduler`, and does whatever it needs under `mirror` (for example
  reading the tree into `<scratch>/src`) before it takes `artifact-<key>`. A holder of `artifact-<key>` may take
  `versions` and `ledger`, and nothing else; `versions` nests only `ledger`. Neither is taken or waited for while
  holding `scheduler`, `mirror`, `src-main` or `toolchain`, except recovery's `LOCK_NB` test of `artifact-<key>`
  under `scheduler` (8.3 a). The build releases `artifact-<key>` after the publish rename (or after removing its own
  partial on failure) and before the job's end steps (3.3). A requester that waits for `artifact-<key>` holds no
  other lock while it waits. A build passes its admission, including 8.6's heavy-step check before the compile,
  under `scheduler` before it takes `artifact-<key>`, and never waits for `scheduler` while holding it. Once it holds
  `artifact-<key>`, it checks again whether the key is published and, if so, reuses it (4.3). A run job does its
  artifact step (4.9 step 2) before its slot lease (step 3), so it holds no lock while it waits for
  `artifact-<key>`; in particular a holder of `slot-<slot>` never waits for `artifact-<key>`, although `slot-<slot>`
  comes earlier in the order. The same holds for the base side of `--compare` (4.3) (v7.2 revision 3, N6, nit 4).
- `toolchain import` takes `toolchain` while it still holds `scheduler`, and afterwards holds only `toolchain` and
  `ledger`. Recovery and `gc --apply` hold `toolchain` only around their `toolchain-partial` or toolchain removals,
  and take no lock but `ledger` while holding it.
- `ledger` is innermost and held only around an append, or an append with its 3.3 `removed` check (8.1); no command
  holds it across a git command or a removal.

`work start` (4.2), recovery (8.3), merge (4.8 step 4, 8.3 e), builds (4.3, PT-09) and `gc` (4.14) follow it.

On Edi, the tool uses the existing `/mnt/vgpu/ledger.lock` and a per-slot lock on `slots/<slot>/slot.json` (10.1).

### 8.3 Job state machine and recovery

`job.json.state` moves through `admitted → running:<step> → finishing → done:<status>`. Each transition is an atomic
rewrite, and each step start and end is a line in `steps.jsonl`. A waiting job (`queued`) exists only in
`state/queue/`, so recovery never touches it.

Recovery runs at the start of every `rounds` process that takes the `scheduler` lock, and at `serve` start. It holds
the `scheduler` lock for the whole recovery and takes the `ledger` lock **only around each append** (8.1), never
across a kill wait, `wineserver -k` or a recovery hook (v5, review PT-01-4 S7). Commands that only append to the
ledger therefore keep working during a long recovery; commands that need `scheduler` wait for it under its 30 s
limit (8.2). Recovery takes the `mirror` lock only inside rule (e), around each mirror read or ref update, never for
the whole pass (v6, review PT-15-2 A5). Every rule (a)–(f) is idempotent and driven from the ledger:

- **(a) Unfinished ledger records.**
  - Kind `work` without `created` (path present or not): first the reservation lock test of 4.2; held means skip (v7.1).
  - An `intent` without `created`, for a path that does not exist: append `failed`.
  - An `intent` without `created`, for a path that exists:
    - kind `job` is handled by (b);
    - kind `artifact-partial` or `toolchain-partial`: remove the path, then append `failed`. For kind
      `toolchain-partial`, recovery takes `toolchain` with `LOCK_NB` before the first such entry of the pass. It
      holds it until it has handled every `toolchain-partial` entry, and releases it before any other rule. Recovery
      handles all `toolchain-partial` entries of the pass together, after the other rule (a) entries, so no
      `artifact-partial` test or other rule (a) entry falls inside the hold (v7.2 revision 3, F7). If it is
      held (a live import, or `gc --apply` removing toolchains), every `toolchain-partial` entry is skipped in this
      pass (v7.2; v7.1 had no liveness test). For kind `artifact-partial` (`tmp/artifacts/<key>.partial.<job>/`),
      recovery likewise tries `artifact-<key>` with `LOCK_NB` for that entry and releases it right after the entry;
      held means a live build of that key, and the entry is skipped in this pass (v7.2 revision 2, F1: v7.1 had the
      same gap for a live build's partial);
    - any other kind: append `failed` with `keep = true`, and report it in `status`. The coordinator decides; nothing
      is guessed.
  - A `removing` without `removed`: remove the path again (exact path), then append `removed` under the 3.3 "One
    `removed` per entry" check, so a recovery racing a live end step 5 never doubles it (v7.1, review PT-01-7 N3).
- **(b) Dead jobs.** A `tmp/jobs/<job>` whose `job.lock` is free (no live owner). Recovery opens an existing
  `job.lock` **without `O_CREAT`** and tries `flock(LOCK_EX | LOCK_NB)`: held means a live owner (skip); `ENOENT`
  is read with the ledger (v7, review PT-01-6 R2). If the ledger has a `created` line for the job, the owner is in
  end step 5 (its removal unlinked `job.lock`) or died there: skip it in this pass; rule (a)'s `removing` rule
  finishes a dead removal. With no `created` line, the creator died between `mkdir` and `job.lock` (3.3 steps 2–3),
  or a recovery died while removing the directory in case 1 or 5. No live process can own it, because 3.3 creation
  runs under the `scheduler` lock, which recovery holds. Classify it by cases 1–6 as for a free lock: case 1 when
  `result.json` exists, otherwise case 5. Recovery never creates `job.lock`. Recovery classifies a dead job by evidence, in this order (v5, review PT-01-4 R1; the end steps are
  those of 3.3), and applies the first that matches. A `job.json` that exists but cannot be read or parsed matches
  no case: writes are atomic (8.1), so no kill produces one; leave the directory untouched and report `internal`
  (70) in `status` (v6, review PT-15-2 conformance item 6).
  1. **`tmp/runs/<job>/result.json` exists** (killed after end step 4): the result is final and is never rewritten.
     Do exactly this and nothing else (no other case, no events, `logs/` untouched; v6, review PT-15-2 conformance
     item 4): if `scratch/` still exists, stop an unfinished Wine retry step recorded in `tmp/jobs/<job>/steps.jsonl`
     (group rules of case 4 step 1; v7.1, review PT-15-3 finding 7), run `wineserver -k` (if `scratch/wine` exists)
     and remove `scratch/`; then
     remove `tmp/jobs/<job>/`. The removal is ledgered with `removing`/`removed` when the ledger has a `created` line
     for the job; otherwise (a job killed during case 5) it gets no `removing`/`removed` lines, and `failed` is
     appended after the removal (3.3 "Ledger sequences", v6, review PT-15-2 A4).
  2. **`tmp/runs/<job>/logs/job.json` exists** (killed after end step 2 or 3): the job was finishing, and that file is
     in state `done:<status>` with every end field (end step 1). Run end steps 3–5: stop Wine and remove `scratch/` if
     it still exists, write `result.json` from `logs/job.json`, remove the directory.
  3. **`tmp/jobs/<job>/job.json` exists in state `done:*`** (killed after end step 1, possibly after `steps.jsonl`
     moved): run end steps 2–5.
  4. **`tmp/jobs/<job>/job.json` exists in any other state, and the ledger has a `created` line for the job**: the
     job died while running; the numbered steps below apply. A `job.json` in state `admitted` without a `created`
     line is not case 4: it counts as no `job.json` and goes to case 5 (v7.1, reviews PT-01-7 F1, PT-15-3 finding 1).
  5. **No `job.json` anywhere (or only one in state `admitted`), and the ledger has no `created` line for the job
     directory** (3.3 appends `created` only after writing `job.json`, so its absence proves the kill came between
     `mkdir` and that append, before any step): the job never
     started a step. In this order (v6, review PT-01-5 R2): (i) write `tmp/runs/<job>/result.json` (7.2) with status
     `infra` and the infra event `tool-recovered` (detail `before-start`), built from the pending result envelope in
     the ledger `intent`, which carries the spec; (ii) remove the directory; (iii) append `failed`. A kill after (i)
     is case 1 at the next pass; a kill after (ii) leaves an `intent` without `created` for a missing path, which
     rule (a) closes with `failed`. Every kill point therefore ends with one result and the sequence
     `intent, failed`.
  6. **No `job.json` anywhere, but a `created` line exists**: this cannot follow from any kill point. Leave the
     directory untouched and report `internal` (70) in `status`; the coordinator resolves it.

  For case 4:
    1. **Stop orphaned step processes first** (v4, PT-15 request 3). For each step whose last line in `steps.jsonl`
       is not an end line, the tool decides which process group is the step's, kills it, and waits for it to empty.
       Nothing under `scratch/` is touched while a step process may still write there.
       - **Start line with `{pgid, pid, starttime}`** (`pid == pgid`, because of `process_group(0)`). Read
         `/proc/<pgid>/stat`:
         - it exists and field 22 equals `starttime`: the leader is alive and is the step's. `kill_group(pgid,
           SIGKILL)`;
         - it exists with another start time: the PID was reused. Linux does not reuse a PID while any process still
           has it as its process-group ID, so the step's group had already emptied. Nothing is killed;
         - it does not exist: the leader exited. Scan field 5 (`pgrp`) of every `/proc/*/stat`. No member: the group
           is gone. Members exist: a group outlives its leader, so they may be the step's, but the PGID may also have
           been taken by a foreign process (the step's group emptied, the PID was reused, and that process made itself
           a group leader, forked and exited). Kill only with proof (v5, review PT-01-4 S6): if at least one member
           carries `ROUNDS_STEP=<marker>` of this step in `/proc/<pid>/environ`, `kill_group(pgid, SIGKILL)`.
           Otherwise kill nothing, stop recovery of this job, leave its directory untouched and report `internal` (70)
           with the members' PIDs and command lines in `status`; the coordinator resolves it. (A step whose processes
           clear their environment, such as `env -i`, ends here too; that is the safe side.)
       - **Only a `spawning` line** (killed between the pre-spawn line and the start line, 3.3): scan
         `/proc/*/environ` for `ROUNDS_STEP=<marker>`, and kill the process group of each match that is not the tool's
         own group (its PGID is never `<= 1`, 1.4).
       - **Waiting.** Poll every 100 ms, for at most 30 s, until no process has `pgrp == pgid` (and no process carries the
         marker) **other than zombies** (field 3 = `Z`): zombies hold no files and are reaped by their new parent; their
         PIDs go into the infra event detail. `kill_group(pgid, 0)` is not used for this test, because it succeeds while
         only zombies remain.
       - Record the infra event `orphan-killed` with the step name and the killed PGIDs. If a non-zombie member is
         still alive after 30 s, stop recovery of this job, leave its directory untouched and report `internal` (70) in
         `status`; the coordinator resolves it.
       - **Wine.** `wineserver` detaches into its own session, so the group kill misses it. For a job that had a
         `scratch/wine` copy, recovery (and every normal job end) then runs `<toolchain>/bin/wineserver -k` with
         `WINEPREFIX=<scratch>/wine` and waits for it (30 s, else `internal` as above) before removing `scratch/`.
    2. **Orphaned host steps.** A host step's local process is the `ssh` client, which step 1 kills. On Edi,
       `rounds host` treats EOF on its stdin as cancellation (10.1) and releases its locks. The next host step for
       that slot waits on the Edi per-slot lock (10.1) within its own timeout (8.4), so it never overlaps the dying
       one; if the lock is not free in time, it ends `infra`.
    3. Append the infra event `tool-recovered` with the last step.
    4. **Native resources** (rule f): run the registered recovery hook of each resource in `job.json.resources`, in
       the order of (f). A hook may add infra events and evidence and may set the status to `quarantined`.
    5. Finish through the end steps 1–5 of 3.3: rewrite `job.json` as `done:infra` (or `done:quarantined` if a hook
       set it) with every end field, filled from the pending result envelope in the job's ledger `intent` (3.2) and
       the events above; move the logs; stop Wine and remove `scratch/`; write `result.json`; remove the directory.
       The order is the same for normal and recovered jobs, so a kill during recovery is itself recovered by cases
       1–3.
- **(c) Orphan temporary files.** In each directory the ledger names, remove files matching
  `^.+\.tmp\.([0-9]+)\.[0-9a-f]{8}$` whose `<pid>` is not a live process. Remove `tmp/artifacts/<key>.partial.<job>/`
  whose job is not live (it is ledgered as `artifact-partial`).
- **(d) Queue and job mismatch.**
  - A `state/queue/<job>.json` with an existing `tmp/jobs/<job>/`: the job was admitted and the queue file was not yet
    removed. Remove the queue file.
  - A `state/queue/<job>.json` for which `tmp/runs/<job>/result.json` exists: remove the queue file.
  - A job directory without a queue file is normal after admission.
- **(e) Interrupted `submit` and `merge`.**
  - `queue-refs/<card>/<n>.json` in state `submitting`:
    - if the mirror has `refs/queue/<card>/<n>` at the recorded commit, set `gated`;
    - otherwise set `withdrawn`, with reason `interrupted-submit`. The agent submits again.
  - `state/merge/<job>.json` with step below `done`, compared with the mirror `main`:
    - if the mirror `main` equals `main_before`, the merge did not happen. Delete the record and set the ref back to
      `gated`;
    - a queue-ref in `merging` with no `state/merge/` record (killed between the two writes of 4.8 step 4) is set
      back to `gated`;
    - if the mirror `main` equals `new_commit`, finish the remaining steps: the `W/src` fast-forward (under
      `src-main`, taken after any `mirror` read is released or while `mirror` is held, never before it; v7.1, F2),
      the push when D3 applies, and the queue-ref `merged`;
    - otherwise stop and report `internal` (70). The coordinator resolves it.

- **(f) Native resources and their recovery hooks** (v4, PT-15 request 4). PT-15 delivers the mechanism; the native
  cards register the hooks.
  - **Recording.** Before a job acquires a native resource, it adds `{kind, slot, since_utc}` to `job.json.resources`
    (atomic rewrite); after releasing it, it removes the entry. Kinds: `runner-session` (PT-19, an open runner
    session), `host-step` (PT-18, a running `rounds host` call), `slot-lease` (PT-22, a leased slot). An Xid seen for
    the job is recorded as `job.json.xid = {xid, pid, mdev, journal}` by PT-30.
  - **Registry.** `rounds-core::recovery` defines `trait RecoveryHook { fn kind(&self) -> &'static str; fn
    recover(&self, job: &JobRecord, res: &Resource, ctx: &mut RecoveryCtx) -> Result<HookOutcome> }`, where
    `HookOutcome = {infra_events, evidence, quarantine: Option<QuarantineReason>}`. `rounds-cli` builds the list once
    at start (`recovery::Registry::new(vec![...])`); there is no dynamic loading.
  - **Order and owners.** `runner-session` (PT-19 with PT-21: open a new session and collect what the runner still
    gives, within 120 s; then `cleanup`) → `host-step` (PT-18: nothing local beyond step 2; it checks the slot's
    Edi lock is free within the step timeout) → `xid` (PT-30: when `job.json.xid` is set, returns `quarantine`) →
    `slot-lease` (PT-22: the slot becomes `needs-reset`, or `quarantined` when any earlier hook returned quarantine).
  - **Missing hook.** A recorded resource whose kind has no registered hook stops recovery of that job (directory left
    untouched, `internal` (70) in `status`). Before the native cards land, no job records a resource, so PT-15 tests
    the mechanism with a `#[cfg(test)]` hook kind `test-resource`.
  - **Admission.** PT-15 exposes one-shot admission (8.6) as `admission::check(planned) -> Admitted | Wait(reason)`;
    the queue wait and the `recent` set are PT-22's scheduler.

Jobs are never resumed mid-step. The next job on a `needs-reset` slot starts with a reset. This is a managed disposable
guest reset, covered by the standing permission once the evidence is preserved.

### 8.4 Timeouts and failure statuses

Defaults live in `tools/rounds/config/timeouts.toml` and can only be changed by a reviewed change. A step that exceeds
its timeout is killed (process group with `SIGKILL` after `SIGTERM` and 10 s, or the runner's job object) and gets the
listed status. For a host call, the timeout covers the whole SSH command, including connecting.

| Step | Timeout | On timeout or failure |
|---|---:|---|
| admission wait | none (the job stays queued; reason shown in `queue`) | n/a |
| mirror fetch, clone, WIP push | 300 s | infra |
| artifact build (one key) | 3600 s | infra on timeout; fail on a compile error |
| repro second build | 3600 s | infra |
| toolchain verify | 600 s | infra on timeout; refused (2) on a mismatch |
| `gen` (whole command, 4.18; also each generator inside `generated` and `gen-parity`) | 120 s | infra (4) for `rounds gen`; the suite fails |
| `toolchain import` (copy and hash, whole command) | 3600 s | infra; the partial `tmp/toolchain/<digest>.partial.<job>/` (kind `toolchain-partial`) is removed by recovery (8.3 a) |
| `toolchain import` Wine base (`wineboot --init` + `wineserver --wait`) | 600 s | infra |
| `self install` tool build (both targets) | 1800 s | infra on timeout; fail on a compile error |
| `--batch` combine (all rebases) | 300 s | infra |
| gate suite | per `gate.toml` (default 1800 s) | suite `timeout`, so the gate fails |
| `submit` queue-ref push | 120 s | infra |
| `merge` rebase (per ref) | 300 s | infra |
| `merge` commit and mirror update | 120 s | infra |
| `merge` `W/src` fast-forward | 300 s | infra (8.3 e) |
| `merge` push to `origin` | 120 s | infra (`push-failed`) |
| SSH connect (inside any host call) | 30 s | infra |
| host `status`, `audit`, `slot status` | 120 s | infra |
| host `child reset` | 300 s | infra |
| host `child start` | 900 s per attempt, 2 retries | infra after retries |
| host `child stop` (clean) | 300 s | infra; the slot becomes `needs-reset` |
| host `child stop --hard`, `child release` | 120 s | infra; the slot becomes `quarantined` (`uncertain-guest`) |
| host `media insert`, `media eject` | 120 s | infra |
| host `put`, `get` | 120 s + 60 s per GiB | infra |
| host `base build` | 7200 s | infra |
| host `base import`, `base publish` | 1800 s | infra |
| host `round open`, `round close` | 600 s | infra |
| host `slot define`, `slot undefine`, `slot display` | 120 s | infra |
| host `init`, `adopt`, `gc`, `gc --apply`, `ledger compact` | 600 s | infra |
| host `snapshot create`, `snapshot restore` | 900 s | infra; the slot becomes `needs-reset` |
| host `snapshot remove` | 300 s | infra |
| host `custody take` | 120 s | infra; nothing is recorded unless every check passed (10.2) |
| host `runner` relay | the op's `timeout_ms` + 30 s | infra (`runner-lost`) |
| host `journal follow` | streaming; reconnect after 30 s silence, 3 times | `host-instability` (8.8) |
| `self deploy-host` | 300 s | infra |
| runner hello | 120 s | infra (`runner-lost`) |
| runner `power` shutdown until the domain is shut off | 300 s | infra; the slot becomes `needs-reset` |
| runner `cleanup` | 120 s | infra event only |
| `child runner-check` (whole command, excluding `--cycle` and `--package` steps, which use their own rows) | 900 s | infra |
| runner `install` | 900 s | by installer exit (`windrivers2/src/um/install_wddm.c`): 0 → ok; 3 → ok with `reboot_required = true` (the step 6 cold restart follows anyway); 1 → `fail`; 2 (usage) or any other value → `infra` with infra event `install-error`. Timeout → infra. |
| `published_name` lookup after install | 120 s | infra (`install-error`) when no match (9.4 `install`) |
| binding check | 120 s | invalid on a mismatch; infra on timeout |
| reference capture | manifest `timeout_s` | infra |
| test | manifest `timeout_s` (1..3600) | fail (the test hung) |
| collector | 600 s | infra |
| ring log and event log collection | 300 s | infra event only; the run status is unchanged |
| evidence pull | 600 s + 60 s per GiB | infra |
| result post (`t3-kb`) | 60 s | the post is retried by `serve`; the run status is unchanged |
| `nvos release publish` upload | 600 s | infra; the approval stays unused and may be retried |
| board read in `gc` | 60 s | `gc` exits 4 and removes nothing card-held |
| `gc --apply` (whole command) | 1800 s | infra; partial removals are completed by recovery (8.3 a) |

### 8.5 Environment the tool sets

For every job, the environment is built from scratch rather than inherited:

| Variable | Value |
|---|---|
| `PATH` | Driver builds and driver gate suites: `<scratch>/bin:<driver toolchain>/bin`, inside the build view (4.4). `<scratch>/bin` holds only the multicall links `osvgpu-catgen`, `osvgpu-sign` (v6), `osvgpu-gen` (v7.2, 4.18) and `x86_64-w64-mingw32-gcc-posix`, which point to the running `rounds` binary bound read-only in the view (4.4, v5). Tool suites and `self install`: `<rust toolchain>/rustup/toolchains/1.100.0-x86_64-unknown-linux-gnu/bin:<driver toolchain>/bin`, without the view; the driver toolchain's `bin/` supplies `cc` and `ld`, which the musl link needs (1.2, 4.4). `make-test` adds `deny-bin` first (6.4). |
| `HOME` | `scratch/home` |
| `TMPDIR`, `TMP`, `TEMP` | `scratch/tmp` |
| `WINEPREFIX` | `scratch/wine`. Before the first step that may run Wine (driver build, gate suites with `needs` `wine`), the tool copies `<driver toolchain>/wine-base/` to `scratch/wine/` in full: regular files with their mode and mtime, symlinks as symlinks, no hard links. The copy counts against the job's 10 GiB limit (8.7) and is removed with `scratch/`. Jobs that never run Wine get no copy. A job never uses `/root/.wine`. Also `WINEDEBUG=-all` and `WINEDLLOVERRIDES=mscoree,mshtml=d`. |
| `WINDOWS_TEST_RUNNER` | the toolchain's `wine` symlink, passed explicitly to make |
| `CCACHE_DIR` | `tmp/cache/cc/<driver toolchain digest>` (decision D8). The cache key therefore includes the toolchain. ccache's own file locking makes concurrent jobs safe. Also `CCACHE_BASEDIR=<scratch>` and `CCACHE_NOHASHDIR=1`, so clones in different scratch paths share hits, and `CCACHE_COMPILERCHECK=content`. `ccache` is in the system part (4.4). Used by `rounds build` only: its make invocations get the compiler variables as command-line arguments `CC=ccache gcc`, `CLANG=ccache clang`, `CLANGXX=ccache clang++ --sysroot=/usr` (v6, PT-07 #449 13:52Z: with `PATH=<scratch>/bin:<toolchain>/bin`, Clang's MinGW driver finds `x86_64-w64-mingw32-gcc` in `<toolchain>/bin` and takes `<toolchain>` as the MinGW sysroot, so `windows.h` is not found; `--sysroot=/usr` names the sysroot the unrestricted build infers from `/usr/bin/x86_64-w64-mingw32-gcc`. All 18 `$(CLANGXX)` calls on the base pass `--target=x86_64-w64-windows-gnu`; `CLANG` is used only with `-target x86_64-pc-windows-msvc` and gets no `--sysroot`. PT-07 shows once, in its handoff, that the unrestricted test programs built with and without `--sysroot=/usr` are byte-identical; if they are not, it reports to the coordinator before continuing), `WINCC=ccache x86_64-w64-mingw32-gcc`, `WINCXX=ccache x86_64-w64-mingw32-g++`, `WIN32CC=ccache i686-w64-mingw32-gcc`, `WIN32CXX=ccache i686-w64-mingw32-g++` (all resolved through the restricted `PATH`; none of these variables is quoted in the Makefile). Gate suites pass none of them and set `CCACHE_DISABLE=1`, so `check-host-test` sees the Makefile's own values. The argument list is part of the `BUILD_RECIPE` golden test. |
| `WINRC` | `<toolchain>/bin/x86_64-w64-mingw32-windres --preprocessor=<toolchain>/bin/x86_64-w64-mingw32-gcc-posix --preprocessor-arg=-E --preprocessor-arg=-xc-header --preprocessor-arg=-DRC_INVOKED`, one make argument (it replaces the old `windres` wrapper script). `Makefile:347` expands it word by word. `Makefile:518` passes `"$(WINRC)"` to `check_wddm_version.py` as a single argv word, so PT-07 changes that line to `--windres "$(firstword $(WINRC))"`. The `-J coff -O rc` read there needs no preprocessor, and the default (one-word) `WINRC` gives identical default output. |
| `OSVGPU_CATGEN` | `<scratch>/bin/osvgpu-catgen` always, passed explicitly as a make argument: the Makefile default `vendor/generate-cat-file/gencat.sh` does not exist (v6; the multicall runs the copied `gencat.sh` with `-G`/`-T` before the `catgen` port, 4.4) |
| `OSVGPU_SIGN` | `<scratch>/bin/osvgpu-sign` (v6, 4.4 "Deterministic signing time"): adds `-time <SOURCE_DATE_EPOCH>` to every `sign` call |
| `OSVGPU_COMPILER_STAGE_ARGS` | `--standalone <toolchain>/shader-compiler/build <toolchain>/shader-compiler/vkd3d <toolchain>/shader-compiler/libvkd3d-shader-1.dll <toolchain>/shader-compiler/libgcc_s_seh-1.dll`, one make argument. `libwinpthread-1.dll` comes from the `pthread-query` multicall (4.4). Part of PT-09's golden argv. |
| `OSVGPU_GEN` | `<scratch>/bin/osvgpu-gen` (v7.2, 4.18), passed as a make argument to every make invocation of `rounds build` and of every `make` gate suite, so that no generator recipe runs `python3` in the round loop |
| `ROUNDS_DRIVER_TOOLCHAIN` | `tmp/toolchain/<digest>` (absolute), for driver builds and driver gate suites: the multicalls `osvgpu-catgen`, `osvgpu-sign` and `x86_64-w64-mingw32-gcc-posix` find the toolchain through it and exit 127 without it. `osvgpu-gen` does not read it (4.18) (v7.2, review PT-07-1r N1; r2, review PT-01-9 R3) |
| `CCACHE_CONFIGPATH`, `CCACHE_TEMPDIR` | `/dev/null` (no host ccache configuration is read) and `scratch/tmp` (v7.2, review PT-07-1r N1) |
| `PYTHONDONTWRITEBYTECODE` | `1`, until PT-43: the Makefile's remaining `python3` steps write no `__pycache__` into the tree (v7.2, review PT-07-1r N1) |
| `CARGO_HOME`, `CARGO_TARGET_DIR` | under `scratch/` |
| `RUSTUP_HOME`, `RUSTUP_TOOLCHAIN` | 1.3 |
| `CARGO_ENCODED_RUSTFLAGS` | 1.5 |
| `SOURCE_DATE_EPOCH` | Driver builds: the Unix time of `<date>T00:00:00Z` from the key's `versions.jsonl` line (2.3). It is the same for every rebuild of the key, whichever commit carries the tree. Tool builds and gate suites: `0`. |
| `LC_ALL` | `C` |
| `TZ` | `UTC` |
| `MAKEFLAGS` | `-j<build_jobs>` |
| driver kit variables, passed as make arguments | `SDK_SHARED=<tc>/sdk/shared`, `SDK_UM=<tc>/sdk/um`, `WDK_SHARED=<tc>/wdk/shared`, `WDK_UM=<tc>/wdk/um`, `WDK_KM=<tc>/wdk/km`, `WDK_KM_LIB=<tc>/wdk/km-lib-x64` (`<tc>` = `tmp/toolchain/<digest>`; the layout of `tmp/toolchains/windows-10.0.26100.0/make.env`), `VULKAN_HEADERS=/usr/include`, `OSVGPU_KEY=<tree>/windrivers2/keys/osvgpu-key.pem`, `OSVGPU_CERT=<tree>/windrivers2/keys/osvgpu-test-leaf.pem`, `OSVGPU_CA_CERT=<tree>/windrivers2/keys/osvgpu-test-ca.pem`, `WDDM_DRIVER_VER=<mm/dd/yyyy>,<version>` (2.3), `BUILD=../../build` (v7, review PT-01-6 R1; relative to make's working directory `<scratch>/src/windrivers2` (`make -C <scratch>/src/windrivers2`), so it names `<scratch>/build` (PT-07 #449 13:56Z). GNU ld derives a DLL's automatic image base from the `-o` spelling, and `vulkan-icd-argv.record` (packaged as `VULKAN-ICD-ARGV`, `Makefile:478`) records the compile argv including `-o`. With an absolute `BUILD`, both differ between scratch paths. With this spelling they do not (measured by PT-07: `tmp/runs/PT-07/r1-20261203T1540Z/logs/relative-driver-output-repro.txt`, equal `osvgpu-vulkan-icd.dll` `88ac6337…` and `vulkan-icd-argv.record` `eda268ed…` across two checkouts). Test-program goals are spelled `../../build/<program>` (4.3). No other make argument may put a `<scratch>` path into a shipped file. PT-08's two-path test is the proof), `OSVGPU_PACKAGE_DIR=<scratch>/stage/wddm`, plus `OSVGPU_CATGEN`, `OSVGPU_SIGN`, `OSVGPU_COMPILER_STAGE_ARGS` and `WINRC` above. These replace `make.env` and `env.sh`. No `extra.mk` is included (4.4). A measured `wddm-trial-package` build of base `26ec255bb` with these values (and `$(firstword $(WINRC))` at line 518) succeeded (`tmp/runs/PT-01/r4-20261203T1300Z/logs/package.log`); without the line-518 change it fails with `No such file or directory: '<windres> --preprocessor=…'`. |

Before the job starts, the tool resolves every output path, prints it, and refuses (2) any path outside `W/tmp/`
(PT-15 runtime, 13.1).

### 8.6 Admission (aiswarm: PT-15 runtime; Edi: PT-22 and PT-18)

**aiswarm.** Before a job starts, and before each heavy step (build, gate suite batch, guest start; for a build:
before `artifact-<key>`, 8.2, v7.2 revision 3, N6), the tool measures,
under the `scheduler` lock:

- CPU busy % over 1 s, from `/proc/stat`;
- memory use, as `1 - MemAvailable/MemTotal`;
- free space on the filesystem holding `W/tmp` (`statvfs`).

It then computes the projected load. `recent` is every project job that was admitted, or started a heavy step, within
the last `admitted_grace_s` (60 s) and is still live. A job admitted this recently may not show in the measurement yet.

```
projected_cpu% = measured_cpu% + 100 × (Σ cpus(recent) + cpus(planned)) / ncpu
projected_mem% = measured_mem% + 100 × (Σ mem_gib(recent) + mem_gib(planned)) / MemTotal_gib
```

The declared bounds:

| Workload | cpus | mem_gib |
|---|---:|---:|
| build | `build_jobs` | 8 |
| gate suite | `build_jobs` | 4 |
| tool build | `build_jobs` | 4 |
| guest | 0 on aiswarm | 0 on aiswarm (Edi check below) |

The job is admitted only if all of these hold:

- `projected_cpu% ≤ 85` and `projected_mem% ≤ 85`;
- free space ≥ 100 GiB.

The numbers, `planned` and `recent_admitted`, are recorded in `admission`. A job that is not admitted stays queued with
the infra event `admission-wait` and is retried when a job ends, or after 30 s. When host admission is `stopped`
(8.8), nothing is admitted.

**Edi.** Before every `child start` on any slot, `rounds host child start` runs the capacity check ported from the c04
broker (`vgpu_c04_broker.py` `effective_limits` and `capacity`) for that slot:

- the `machine-vgpuwork.slice` caps, with their half-machine limits;
- every running `vgpu-round-*` domain's allocation in the `/machine/vgpuwork` partition, plus the starting slot;
- `MemAvailable` ≥ 8 GiB;
- `nvidia-smi` free memory ≥ `min_gpu_mib`;
- disk ≥ `min_disk_gib` under the slot directory.

The check runs under the Edi `ledger.lock`, the only lock the installed `vgpu-rounds` copies use, so two starts
cannot both pass it. The new tool neither creates nor needs `/mnt/vgpu/.admission/`. A shortfall refuses the start
(host exit 2). The job stays
queued with `admission-wait` (it is not `infra`). The numbers are returned in `admission.edi`. The deployment values
(`cpu_quota`, `cpu_period`, `memory_high`, `memory_max`, `min_disk_gib`, `min_gpu_mib`) are read on Edi from
`/mnt/vgpu/config.json` key `admission`. PT-18 records their present values from the deployed broker and writes them
there with `rounds host init`/`adopt`.

### 8.7 Disk limits during a job (PT-15 runtime)

While a job runs, a monitor thread checks every `disk_poll_s` (10 s):

- the size of `tmp/jobs/<job>/` plus `tmp/runs/<job>/`. It uses an incremental walk of only those two directories;
- free space on `W/tmp` (`statvfs`).

On a breach (size > 10 GiB, or free < 100 GiB):

1. Kill the running step's process group, or cancel the runner op.
2. Record the infra event `disk-limit`, with both numbers.
3. Collect only the evidence already on aiswarm.
4. End the job as `infra`.

A guest step that is cut off leaves the slot `needs-reset`.

### 8.8 Xid, foreign changes and host instability (PT-30)

The Xid watcher in `serve` follows `rounds host journal follow` while any job holds a slot. It runs in the CLI process
when there is no `serve`.

- **Attributed Xid.** The journal line has `pid=<P>`, and `P` matches an `nvidia-vgpu-mgr[P]` start line whose mdev
  UUID belongs to a slot. That slot's job stops with status `quarantined` (`reason = "xid"`). Evidence is captured
  before any reset: the journal window, guest logs, ring log and dump if any. The slot becomes `quarantined`. Other
  slots continue.
- **Unattributed Xid.** No `pid=`, a PID with no matching manager start line, or a host-level Xid.
  - *Every* slot with an active lease is quarantined (`reason = "xid-unattributed"`). Their jobs end `quarantined`
    after evidence capture.
  - Host admission becomes `stopped` (`state/host.json`), and nothing new starts on Edi.
  - Only `rounds host-admission resume --reason` (coordinator) reopens it. Each quarantined slot still needs its own
    `quarantine-release`.
- **Known message.** `VGPU message 1 failed, guest VGX version is already initialized` is recorded as the infra event
  `xid-known` and is not a fault.
- **Host instability.** Any of these sets host admission to `stopped`, records the infra event `host-instability` on
  every running guest job, and ends those jobs as `infra` after evidence collection. Slots become `needs-reset`.
  - the `nvidia-vgpu-mgr` unit leaves `active`;
  - three consecutive SSH health probes fail (`rounds host status`, every 60 s while slots are leased);
  - `journal follow` cannot be re-established (8.4);
  - Edi reboots (its boot ID changes).
- **Foreign change.** See 10.2. The slot is quarantined with `reason = "foreign-change"`.
- **Uncertain guest state.** A `child stop --hard` or `child release` that times out, or a domain state the tool did
  not cause (for example `paused`, or `crashed` outside a test). The slot is quarantined with
  `reason = "uncertain-guest"`.

## 9. Guest runner protocol (PT-19)

Protocol version 1 (`rounds.runner/1`). The frame codec is on main (`rounds-core/src/runner_wire.rs`, PT-19-1); v4
of this note extends its data-frame header by one byte (9.2). Every rule here is testable offline over an in-process
pipe; the live checks are the `rounds` command of 9.7.

### 9.1 Transport, service and reconnection

- **Channel.** The virtio-serial port `org.osvgpu.runner.0` (3.4, decision D5). The guest opens it as
  `\\.\Global\org.osvgpu.runner.0`. On Edi, the host side is the libvirt-generated unix socket from the live domain XML.
- **Path from aiswarm.** The tool on aiswarm runs `rounds host runner <slot>` on Edi over SSH. That command relays
  bytes between SSH stdio and the socket without parsing, so the protocol is end to end. It holds the slot lock
  (10.1) for its whole life, so at most one session per slot exists at a time.
- **Service.** The runner is installed as the service `RoundsRunner` (LocalSystem, automatic start) by the base
  recipe (4.12). Its main loop:
  1. Open the port with `CreateFileW(GENERIC_READ|GENERIC_WRITE, OPEN_EXISTING)`. On failure, wait 1 s and retry,
     forever, until the service is stopped.
  2. Serve one session (9.3) until the port read fails or returns 0 bytes (the host side closed), a protocol error
     occurs (9.2), or the service is stopped.
  3. End the session (below), close the handle, go back to 1.
- **Ending a session.** The runner closes every job object of the session and terminates every interactive worker
  (9.4.1; kill-on-close kills every child and its tree), deletes the session's scratch directory (9.5), and drops any partial `put`. Nothing of a session survives
  into the next; a new session starts with `hello`.
- **Service stop.** On `SERVICE_CONTROL_STOP` or `SERVICE_CONTROL_SHUTDOWN`, if a session is open the runner sends the
  event `session-closing {reason: "service-stop"}` (or `"os-shutdown"`), ends the session as above, and reports
  `SERVICE_STOPPED` within 10 s.
- **Host side of a lost session.** A read error, EOF or protocol error on the host side ends the session there too.
  The current op ends `infra` with infra event `runner-lost` (8.4). The tool may open a new session (new `hello`) for
  evidence collection (8.3 b step 4); it never resends an op whose response it did not receive.
- **Before PT-29.** Until a base carries the runner and the slot domains carry the channel, live runner use is not
  possible. That happens in wave 3 (13), after which 9.7 runs.

### 9.2 Framing

A frame is a 4-byte little-endian length `L` (1 ≤ `L` ≤ `MAX_FRAME_LEN` = 1 MiB) followed by `L` bytes. Byte 0 is the
frame type:

| Type | Name | Body after byte 0 |
|---|---|---|
| `0x01` | request | one UTF-8 JSON object (9.3) |
| `0x02` | response | one UTF-8 JSON object |
| `0x03` | data | `request_id: u64 LE`, `stream: u8`, `seq: u32 LE`, then payload bytes |
| `0x04` | event | one UTF-8 JSON object |

- **Data header (v4 change).** `DATA_HEADER_LEN = 1 + 8 + 1 + 4 = 14`. The `stream` byte follows the request ID and
  precedes `seq`. Name the payload limit `MAX_DATA_PAYLOAD = MAX_FRAME_LEN - DATA_HEADER_LEN` (1,048,562 bytes).
  The merged PT-19-1 codec (13-byte header, no `stream`) is changed by PT-19's next patch; protocol 1 is not live, so
  this costs no version bump.
- **Streams.** `0` payload (`put`, `get`, `eventlog`, `screenshot`, `ringlog`, `trace` stop, `dumps` not used),
  `1` stdout, `2` stderr, `3` stdin. Other values are a protocol error.
- **Direction (v5, review PT-01-4 N6).** A host-to-runner data frame is allowed only on a stream of
  `upload_streams(op, args)` of the current request (9.3 step 6). A runner-to-host data frame is allowed only on an
  out stream that the 9.4 table lists for the op. Any other data frame is a protocol error.
- **Sequence.** Per `(request_id, stream)`, `seq` starts at 0 and increases by exactly 1. A gap, repeat or
  out-of-order `seq` is a protocol error.
- **End of stream.** A data frame with an empty payload ends its stream. Each stream that an op uses carries exactly
  one end frame, last in that stream. An empty transfer is the single frame `seq = 0`, empty payload. A data frame
  after the end frame of its stream is a protocol error.
- **Ordering across streams.** Frames of different streams of one request may interleave in any order; bytes within
  a stream are in `seq` order. stdout and stderr are therefore separately exact, and their relative order is not
  recorded.
- **Protocol errors.** An unknown frame type, a length outside 1..`MAX_FRAME_LEN`, a data frame shorter than 14
  bytes, malformed UTF-8 or JSON, a JSON value that is not an object, a duplicate key in any JSON object, a missing or
  wrong `schema` key, an `id` or `request_id` (or, in a request, a `timeout_ms`, v5) that is missing or not an integer in
  0..2^64−1, a data frame on a stream its direction does not allow (Direction, above), or a data frame for a request
  that is not current: the receiver sends nothing more (the runner sends `session-closing {reason:
  "protocol-error", detail}` if it can) and ends the session (9.1). The codec reports `InvalidData` for garbage and
  `UnexpectedEof` for truncation; the host maps both to `runner-lost`, with the kind in the infra event detail.
- **New frame types or header changes** need a new protocol version agreed in `hello` (9.3).

### 9.3 Messages and session

Every JSON frame has `"schema": "rounds.runner/1"` as a key. Unknown keys are ignored in responses and events and
refused (`bad-request`) in requests.

**`schema` and protocol version (v5, review PT-01-4 S5).** The `schema` value names the JSON envelope format, not the
protocol version. It is `rounds.runner/1` on every frame of every protocol version, including `hello` and its
response. The protocol version travels only in `hello`'s `args.protocol` and `result.protocol`. A host of a later
protocol therefore still sends `"schema": "rounds.runner/1"` and receives `protocol-mismatch` with `supported`
(step 3) instead of a protocol error. A different envelope would need a new port name (9.1), not a new `schema` value.

- **Request** (host → runner): `{schema, id: u64, op: str, args: object, timeout_ms: u64}`.
- **Response** (runner → host): `{schema, id, ok: true, result: object}` or
  `{schema, id, ok: false, error: {code: str, message: str, detail: object|null}}`.
- **Event** (runner → host): `{schema, event: str, at_utc: str, id: u64|null, ...fields}`. Events never change a
  result. The host appends each to `runner-events.jsonl` in the job's evidence (kind `log`). Event names:
  `session-closing {reason: "service-stop"|"os-shutdown"|"protocol-error"|"power", detail: str|null}` and
  `log {level: "info"|"warn"|"error", message}`. Unknown event names are logged and otherwise ignored.

**Session.**

1. The host sends request `id: 0`, `op: "hello"`, `args: {protocol: 1, host_tool_id}`, `timeout_ms: 120000`.
2. The runner replies `id: 0`, `ok: true`, `result: {protocol: 1, runner_tool_id, runner_sha256, windows_build,
   boot_id, session_ids: {console: u32|null}, work_volume: "W"|"C"}`. `runner_sha256` is the SHA-256 of its own
   `.exe`. `windows_build` is `CurrentBuild.UBR` from `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion`.
   `console` is `WTSGetActiveConsoleSessionId()`, null for `0xFFFFFFFF`.
3. **Version mismatch.** If `args.protocol` is anything other than the integer 1 (another number, another type, or
   missing), the runner replies `ok: false`, `error: {code:
   "protocol-mismatch", detail: {supported: [1]}}` and then ends the session. If the runner's `result.protocol` is
   not 1, the host ends the session. Either way the op is `infra` (`runner-lost`) with both versions in the detail.
   Any request other than `hello` before a successful `hello`, or a second `hello`, is a protocol error.
4. After `hello`, requests are **strictly sequential**: the host sends the next request only after the previous
   response. Ids increase by 1 from 1. For one request, the order is: the request; then any upload data (streams 0
   or 3) from the host, sent at once without waiting; then the runner's data frames and events; then the response,
   which is always the last frame for that id. No intermediate acknowledgement exists.
5. **Timeouts.** `timeout_ms` runs from the runner's receipt of the request to its response. The runner enforces it:
   it kills the op's job object and responds `error: {code: "timeout"}` once the upload drain (step 6) is complete.
   The host adds 30 s of grace, counted from the later of the deadline (`timeout_ms` after sending the request) and
   the end frame of the host's last upload stream for that request (v6, review PT-01-5 N4: a long `put` upload is
   still being drained by the runner); with no response by then it ends the session (`runner-lost`).
6. **Upload streams and drain** (v5; review PT-01-4 S4 and PT-19-2 question 3). This replaces v4's "early refusal"
   rule.
   - **Which streams.** The upload streams of a request are `upload_streams(op, args)`, a function of the request
     JSON alone, evaluated before any argument is validated. It is one function in `rounds-core::runner_proto`,
     used by host and runner:
     - `op` is `"put"`: stream 0, whatever `args` holds;
     - `op` is `"exec"`, `args` is an object, and `args.stdin` is present and a JSON object (any content, valid or
       not): stream 3;
     - anything else: no upload stream. This includes `exec` with `stdin` absent, `null` or any non-object value,
       `args` that is not an object, an unknown op, and an `op` that is not a string.
   - **Host.** The host sends data on exactly these streams, each closed by its end frame (an empty transfer is the
     single end frame), and sends it even when it knows the arguments are wrong.
   - **Runner: drain in every outcome.** The runner reads every upload stream of the current request to its end frame
     **before it sends the response, whatever the outcome**: any refusal (`bad-request`, `access-denied`,
     `too-large`, an unknown op), `timeout`, a child that exited or closed its stdin, `digest-mismatch`, `io`,
     `internal`. Bytes it cannot deliver are read and discarded. The 9.2 sequence and end-frame rules apply during
     the drain. The response is the last frame for the request, as in step 4.
   - **Malformed `exec` arguments.** The rule fixes the frame sequence from the request bytes alone. `stdin:
     {"sha256": 5}` expects stream 3: it is drained, then the response is `bad-request`. `stdin: "abc"` expects no
     upload: the response is `bad-request` at once, and if a faulty host still sends stream-3 data, that frame
     breaks the 9.2 direction rule (protocol error, session ends). Either way host and runner agree on where the next
     request starts.
   - **Stdin delivery cannot block the port.** The runner queues a request's stream-3 bytes in memory (at most the
     64 MiB stdin cap, 9.4.1) and writes them to the child's stdin pipe from a separate thread. When the child has
     exited or the pipe write fails with `ERROR_BROKEN_PIPE` or `ERROR_NO_DATA`, the rest is discarded. Undelivered
     stdin is not an error; the digest and length check covers the bytes received, so `digest-mismatch` still means
     the host sent the wrong bytes.
   - **Limits.** The drain has no runner-side limit of its own. The host sends uploads at once (step 4), so the drain
     ends unless the host stalls, and then the host's grace (step 5) ends the session. A `timeout_ms` that is not a
     valid u64 is a protocol error (9.2 list: the envelope is invalid), so a drain always runs under a valid timeout.

**`boot_id`.** At service start, the runner opens `HKLM\SOFTWARE\rounds\Volatile`, created with
`REG_OPTION_VOLATILE`. If its value `BootId` is absent, it writes 32 lowercase hex digits from `RtlGenRandom`
(`SystemFunction036`, ADVAPI32). It reports that value. A volatile key is lost on every Windows boot, so `boot_id` is
stable across service restarts and sessions within one boot and different after every boot, including cold starts
from the same reset disk. The tool uses it to prove that a cold restart happened (9.4 `power`).

**Error codes** (fixed list): `bad-request`, `protocol-mismatch`, `not-found`, `access-denied`, `too-large`,
`digest-mismatch`, `timeout`, `no-interactive-session`, `no-provider`, `io`, `tool-failed` (an in-box program
exited non-zero; its output is in `message`, first 4 KiB, and `detail.exit_code`), `internal`.

### 9.4 Operations

Operations marked **(in-box)** run a Windows program from `C:\Windows\System32` through the same path as `exec` in the
system session, with fixed arguments, and parse its output. This keeps the import allowlist (1.2) unchanged: every
call below is in KERNEL32, ADVAPI32, USERENV, WTSAPI32, USER32, GDI32 or ntdll. Paths are subject to 9.5.

| Op | Args | Streams | Result |
|---|---|---|---|
| `exec` | `{path, args: [str], env: {str: str}, cwd, session: "system"\|"interactive", stdin: {sha256, bytes} \| null}` | in: 3 when `stdin` is set; out: 1, 2 | `{exit_code: u32, stdout_sha256, stderr_sha256, stdout_bytes, stderr_bytes, stdout_truncated: bool, stderr_truncated: bool, duration_ms}` |
| `put` | `{guest_path, sha256, bytes}` (`bytes` ≤ 2 GiB) | in: 0 | `{sha256, bytes}` |
| `get` | `{guest_path, max_bytes}` | out: 0 | `{sha256, bytes}` |
| `hash` | `{guest_paths: [..]}` | none | `{files: [{path, sha256, bytes} \| {path, error: "not-found"\|"access-denied"}]}` |
| `adapters` | `{}` | none | `{adapters: [{description, vendor_id, device_id, subsys_id, instance_id, luid, luid_error, problem_code, driver_store_path, inf_name, driver_version}], unmatched_luids: [str]}` **(in-box)** 9.4.7 |
| `driver_files` | `{instance_id}` | none | `{sys_path, umd_paths: [..]}` **(in-box)** 9.4.7 |
| `registry_get` | `{key, values: [str]}` | none | `{values: [{name, type, value}]}` |
| `install` | `{package_guest_dir, driver_ver}` | none | `{installer_exit: u32, reboot_required: bool, published_name: str\|null}` 9.4.7; status mapping in 8.4 |
| `device` | `{instance_id, action: "disable"\|"enable"\|"restart"}` | none | `{problem_code: u32}` **(in-box)** `pnputil.exe /disable-device`, `/enable-device`, `/restart-device` |
| `power` | `{action: "shutdown"}` | none | `{accepted: true}` |
| `eventlog` | `{channel, since_utc}` | out: 0 | `{sha256, bytes, format: "evtx"}` **(in-box)** `wevtutil.exe epl <channel> <scratch file> /q:"*[System[TimeCreated[@SystemTime>='<since>']]]"` |
| `dumps` | `{}` | none | `{dumps: [{guest_path, kind: "full"\|"mini", bytes, mtime_utc}]}` |
| `verifier` | `{action: "query"}` \| `{action: "set", flags: "0x…", drivers: [str]}` \| `{action: "reset"}` | none | 9.4.3 |
| `trace` | `{action: "start", name, providers: [{guid, level, keywords}]}` \| `{action: "stop", name}` | out: 0 on stop | start `{}`; stop `{sha256, bytes, format: "etl"}` **(in-box)** `logman.exe start <name> -ets -o <scratch file> -p ...`, `logman.exe stop <name> -ets` (the ETL stays in the scratch of the session that started it; a session end loses it) |
| `ringlog` | `{package_guest_dir}` | out: 0 | `{sha256, bytes, events: u32}` (9.4.4) |
| `desktop` | `{umd_name}` | none | 9.4.5 |
| `screenshot` | `{}` | out: 0 | `{sha256, bytes, format: "png", width, height}` 9.4.8 |
| `cleanup` | `{keep_job_id: str\|null}` | none | `{removed: [dir names], removed_bytes}` (9.5) |

Rules for all streamed results: the payload digest and length in the result cover exactly the bytes sent on the
stream; the host recomputes both and treats a difference as a protocol error. A file the runner produced for a
streamed op (event log export, screenshot, ETL, ring log) is in the session scratch directory and is deleted after
the response.

#### 9.4.1 `exec`, `put`, `get`

- **`exec` environment.** The child gets the base environment of its session (the service's for `system`;
  `CreateEnvironmentBlock` of the console user's token for `interactive`), then each `env` entry *overrides or adds*
  that name (names compared case-insensitively; the `env` key's spelling is used). Nothing is removed.
  `ROUNDS_OUT_DIR` (and `ROUNDS_REFERENCE_DIR`, 6.9) are added by the tool.
- **`exec` stdin.** `stdin: null` gives the child `NUL`. Otherwise the host sends exactly `stdin.bytes` bytes on
  stream 3 (≤ 64 MiB) and its end frame; the runner writes them to the child's stdin pipe in order and closes the
  pipe at the end frame. If the received bytes do not match `stdin.sha256` or `stdin.bytes`, the runner kills the
  child and responds `digest-mismatch`.
- **`exec` output.** stdout and stderr stream on 1 and 2 as the child writes them. Each is capped at 64 MiB; bytes
  beyond the cap are read and discarded, and `*_truncated` is true. Each stream gets its end frame when its pipe
  closes. The response follows both end frames and the process exit. `exit_code` is the exact process exit value; an
  NTSTATUS such as `0xC0000005` (3221225477) is preserved.
- **Sessions.** `interactive` uses `WTSGetActiveConsoleSessionId`, `WTSQueryUserToken` and `CreateProcessAsUserW` on
  `winsta0\default`; with no console user it responds `no-interactive-session`. `system` uses `CreateProcessW` under
  LocalSystem. Every child runs in a job object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` ("closing the last job
  object handle terminates all associated processes" [MS-JOBOBJECTS]); a timeout or session end kills the tree. For
  `system` it is the op's job object, created by the service.
- **Interactive worker (v7, review PT-19-3 items 7–8).** Handles cannot be inherited across sessions
  [MS-CREATEPROCASUSER], so an `interactive` child is not created by the service directly:
  1. The service starts its own image (`GetModuleFileNameW(NULL)`) as
     `"<runner exe>" --interactive-worker <pipe name> <service pid>` with `CreateProcessAsUserW` (the user token,
     `lpDesktop = "winsta0\default"`, `CreateEnvironmentBlock` of the token, `bInheritHandles = FALSE`) and
     `CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT` (the latter required by the `CreateEnvironmentBlock` block;
     v7.1, N5), so no console window appears on the desktop or in a screenshot [MS-PROCFLAGS]. `main`
     checks for exactly this argument form (like `--capture-screen`, 9.4.8) before `StartServiceCtrlDispatcherW`.
  2. The worker connects to the service's private named pipe `<pipe name>`: a random 128-bit name,
     `PIPE_REJECT_REMOTE_CLIENTS` and `FILE_FLAG_FIRST_PIPE_INSTANCE`, a DACL granting data access to SYSTEM and
     Authenticated Users only, a client/server PID check in both directions, and `SECURITY_SQOS_PRESENT` with
     anonymous impersonation on the worker's open. The service sends the op's command line, environment overrides
     and working directory; the worker relays stdin, stdout, stderr and the exit code over the pipe.
  3. **Job objects never cross a session.** "All processes within a job must run within the same session as the job"
     [MS-ASSIGNJOB], so the service does **not** assign the worker to its session-0 job. The worker creates its own
     job object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` in the console session, creates the child with
     `CreateProcessW` (`CREATE_SUSPENDED | CREATE_NO_WINDOW`), assigns it to that job, then resumes it. The worker
     holds the only handle to that job.
  4. **Kill path.** On timeout, session end or service stop, the service calls `TerminateProcess` on the worker;
     the worker's exit closes its job handle, which kills the child's tree. The worker also exits when the service
     ends, so a crashed service leaves no child: in its wait loop (every poll) it calls `PeekNamedPipe` on its pipe,
     and `ERROR_BROKEN_PIPE` (109) or `ERROR_PIPE_NOT_CONNECTED` (233), or a failed frame write, means the
     service's end of the pipe is closed. The worker does not open the service process: a console user's token is
     normally not granted access to a LocalSystem process. `<service pid>` is used only for the pipe PID check
     (`GetNamedPipeServerProcessId`). 9.7 `exec-service-kill` kills the service during a silent child and checks
     that the child is gone within 2 s (v7.1, review PT-01-7 F3). A worker that fails to create or assign its job kills the suspended child and reports the Win32 error;
     the op responds as for a failed `CreateProcessW` (unchanged).
  5. The wire behaviour (9.3, streams, response, `exit_code`) is unchanged. The screenshot helper (9.4.8) is started
     through the same worker. 9.7 `exec-interactive` and `screenshot` confirm the path live.
- **`put`.** Data goes to `<guest_path>.rounds-partial`, then `MoveFileExW(MOVEFILE_REPLACE_EXISTING |
  MOVEFILE_WRITE_THROUGH)` after the digest and length match; otherwise the partial file is deleted and the response
  is `digest-mismatch`. `bytes` above 2 GiB is `too-large`, sent after the upload is drained (9.3 step 6). An empty
  file is the single end frame.
- **`get`.** A file larger than `max_bytes` is refused `too-large` before any data frame. A missing file is
  `not-found`. An empty file is the single end frame.

#### 9.4.2 `registry_get`, `dumps`

- `key` starts with `HKLM\` (the only root); reads use `KEY_READ | KEY_WOW64_64KEY`. A missing key is `not-found`.
- Each requested value gives `{name, type, value}`. `type` is the registry type name (`REG_SZ`, `REG_EXPAND_SZ`,
  `REG_MULTI_SZ`, `REG_DWORD`, `REG_QWORD`, `REG_BINARY`, `REG_NONE`, or `REG_<n>` for other numbers). `value`:
  `REG_SZ` and `REG_EXPAND_SZ` → string, not expanded, trailing NULs removed; `REG_MULTI_SZ` → array of strings;
  `REG_DWORD` → number; `REG_QWORD` → decimal string (JSON numbers lose precision above 2^53); everything else →
  lowercase hex string of the raw bytes. A missing value gives `{name, type: null, value: null}`.
- `dumps` lists `C:\Windows\MEMORY.DMP` (`kind: "full"`) and `C:\Windows\Minidump\*.dmp` (`"mini"`), sorted by path.
  The host fetches each with `get`.

#### 9.4.3 `verifier`

- `query` runs **(in-box)** `verifier.exe /querysettings`. Result `{flags: "0x%08x", drivers: [str], raw_sha256}`:
  `flags` from the line `Verifier Flags: 0x…` (zero when it reads `No drivers are currently verified` or the flags line
  is absent), `drivers` from the lines after `Verified Drivers:` up to the next blank line, lower-cased. A parse
  failure is `tool-failed` with the output in `message`.
- `set` runs `verifier.exe /flags <flags> /driver <drivers…>`; `reset` runs `verifier.exe /reset`. Result
  `{reboot_required: true, raw_sha256}`. Settings take effect after a cold restart, which the tool performs
  (`power`, then host `child start`); the tool then runs `query` and compares.

#### 9.4.4 `ringlog` (hook for PT-31)

PT-31 delivers the provider: a program `osvgpu-ringlog.exe` in the driver package, run as
`<package_guest_dir>\osvgpu-ringlog.exe --out <scratch file>` in the system session. Exit 0 means the file is
complete; its stdout carries one line `EVENTS <n>`. The runner streams the file and returns `events = n`. If the
program does not exist, the response is `no-provider`, and the tool records `ring_log: null`. Any other exit is
`tool-failed`. PT-31 defines the file format.

#### 9.4.5 `desktop`

Result `{console_session: u32|null, user: str|null, explorer: bool, dwm: [{pid, session_id, umd_loaded: bool}],
ready: bool}`:

- `user` is `WTSQuerySessionInformationW(WTSUserName)` of the console session, null when empty;
- `explorer` is true when a process named `explorer.exe` runs in the console session (`CreateToolhelp32Snapshot`
  plus `ProcessIdToSessionId`);
- `dwm` lists every `dwm.exe` process; `umd_loaded` is true when `K32EnumProcessModulesEx(LIST_MODULES_ALL)` plus
  `K32GetModuleFileNameExW` shows a module whose file name equals `args.umd_name` (case-insensitive; the tool passes
  `osvgpu-wddm-umd.dll`). A process that cannot be opened gives `umd_loaded: false` and a `log` event;
- `ready` = `user != null && explorer && dwm` non-empty.

#### 9.4.6 `power` and the cold-only rule

The tool never lets the guest restart itself: every restart is a full shutdown followed by host `child start`.
`power` therefore has only `action: "shutdown"`. The v3 `reboot-request` action and the `fast_startup_off` argument
are removed (the base recipe turns fast startup off, 4.12).

1. The runner validates the request, then sends the response `{accepted: true}`, then the event `session-closing
   {reason: "power"}`.
2. It calls `InitiateShutdownW(NULL, NULL, 0, SHUTDOWN_POWEROFF | SHUTDOWN_FORCE_OTHERS | SHUTDOWN_FORCE_SELF,
   SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED)` (no `SHUTDOWN_HYBRID`, so a full shutdown) and stops
   reading. A failure is reported only as a `log` event before the port closes.
3. After the response, the host logs any event that still arrives (`runner-events.jsonl`, 9.3) and acts on none
   of them (review PT-01-4 N4), ignores any other frame, waits for the domain to be shut off (host `child stop
   --require-clean` semantics, 300 s, 8.4), then runs `child start` and `hello`, and requires a different
   `boot_id`. The same `boot_id` is `infra` (`runner-lost`, detail `no-cold-restart`).

An installer exit 3 (`reboot_required`) or a Verifier `set` is followed by this sequence.

#### 9.4.7 `install`, `adapters`, `driver_files`

- **`install`** runs the artifact's pinned `osvgpu-install-wddm.exe <package_guest_dir>\osvgpu-wddm.inf`, which uses
  `UpdateDriverForPlugAndPlayDevicesW` with `INSTALLFLAG_FORCE | INSTALLFLAG_NONINTERACTIVE`, as the old route does
  (`w11_guest.py` `cmd_install`). A forced install does not depend on version ranking (2.3). The installer prints
  nothing. `reboot_required` is `installer_exit == 3`. When the exit is 0 or 3, the runner then runs **(in-box)**
  `pnputil.exe /enum-drivers` and sets `published_name` to the `Published Name` (`oemNN.inf`) of the entry whose
  `Original Name` is `osvgpu-wddm.inf` and whose `Driver Version` ends with the artifact's version (`driver_ver`,
  2.3). No such entry, or more than one, gives `published_name = null`, which the tool records as `install-error`
  (infra). A reboot-required install is followed by the 9.4.6 sequence.
- **`adapters`** (v5: the LUID join, PT-19-2 question 2). One entry per device of **(in-box)** `pnputil.exe
  /enum-devices /class Display /drivers /deviceids`, sorted by `instance_id`; all fields except `luid` and
  `luid_error` come from that output. `D3DKMTEnumAdapters2` returns LUIDs and adapter handles but no PnP identity, so
  the join goes through the display adapter device interface:
  1. **(in-box)** `pnputil.exe /enum-interfaces /class {1CA05180-A699-450A-9A0C-DE4FBE3DDD89} /enabled`. The GUID is
     `GUID_DISPLAY_DEVICE_ARRIVAL`, the device interface class that the WDDM components register for each display
     adapter; `/enum-interfaces` with `/class` and `/enabled` exists from Windows 10 version 1903 [MS-PNPUTIL]
     [MS-DISPARRIVAL]. The parser reads each record's `Interface Path` and `Device Instance ID`. Microsoft's syntax
     page does not document the output labels, and the old route never ran this command, so PT-18's recordings do not
     cover it: the parser's specification vectors are confirmed live by the 9.7 `adapters` case (wave 3). A record without both fields is skipped with a `log` event.
  2. For each interface path, `D3DKMTOpenAdapterFromDeviceName` (GDI32) with `pDeviceName` = the path returns
     `AdapterLuid` and `hAdapter` [MS-OPENADAPTER]; the runner closes `hAdapter` with `D3DKMTCloseAdapter`. Microsoft
     names this as the way to go from a `GUID_DISPLAY_DEVICE_ARRIVAL` interface to an adapter [MS-DISPARRIVAL].
  3. `D3DKMTEnumAdapters2` (GDI32), called twice as documented (first with `pAdapters = NULL` for the count), lists
     the LUIDs of all adapters; the runner closes every returned handle with `D3DKMTCloseAdapter` [MS-ENUMADAPTERS2].
     If the second call returns `STATUS_BUFFER_TOO_SMALL` (`0xc0000023`: the adapter count grew between the calls),
     the runner repeats both calls once (v6, review PT-01-5 N3). Any other failing status of either call, or
     `STATUS_BUFFER_TOO_SMALL` again on the repeat, gives every entry `luid: null` with `luid_error`
     `{reason: "interfaces-unavailable", status}`, where `status` is that call's NTSTATUS (v7, review PT-01-6 N4),
     and `unmatched_luids` is empty.
  4. Join on instance ID (compared case-insensitively). `luid` is `"<HighPart>:<LowPart>"`, each as 8 lowercase hex
     digits (`HighPart` as its u32 bit pattern), for example `"00000000:0000d4a1"`. A LUID is valid only within one
     boot (it changes on reboot, driver update, disable or disconnect [MS-ADAPTERINFO]), so the host records it with
     `hello.boot_id`.
  - **When the join fails, the op still succeeds** (only a failure of `/enum-devices` makes `adapters` fail, with
    `tool-failed`). The entry gets `luid: null` and `luid_error: {reason, status}`, where `status` is the NTSTATUS
    as `"0x%08x"` or null, and `reason` is one of:
    - `no-interface`: no enabled interface of the class names this instance ID (for example a disabled device or one
      with a problem code);
    - `open-failed`: `D3DKMTOpenAdapterFromDeviceName` returned a status other than `STATUS_SUCCESS`;
    - `ambiguous`: two interfaces of this instance ID gave different LUIDs;
    - `not-enumerated`: the LUID is not in the `D3DKMTEnumAdapters2` list;
    - `interfaces-unavailable`: `/enum-interfaces` failed or printed nothing parseable (every entry gets it, plus a
      `log` event).

    With a LUID, `luid_error` is null.
  - `unmatched_luids` lists, sorted, the `D3DKMTEnumAdapters2` LUIDs that no entry joined (for example an adapter
    without a `Display`-class PnP device).
  - All three D3DKMT functions are in `Gdi32.dll`, so the 1.2 allowlist is unchanged. Offline tests: parser vectors for
    `/enum-interfaces` output (specification vectors, confirmed by 9.7), and the join through a fake
    D3DKMT shim covering every `reason`.
- **`driver_files`** reads the device's bound driver package (**in-box** `pnputil.exe /enum-drivers` and the INF in
  the DriverStore) and returns the `.sys` path and the UMD paths.

#### 9.4.8 `screenshot` (v5; review PT-01-4 S9, PT-19-2 question 1)

The runner is a LocalSystem service in session 0, and a GDI capture there cannot see the console session's
desktop. The runner therefore starts a capture helper inside the console session and receives the image on the
helper's stdout.

1. **Console user.** `WTSGetActiveConsoleSessionId()` returning `0xFFFFFFFF` gives `no-interactive-session`
   (`detail: {reason: "no-console-session"}`). Otherwise `WTSQueryUserToken(session)` gives the user token; it requires
   a LocalSystem caller with `SE_TCB_NAME`, which the service has [MS-WTSQUERYUSERTOKEN]. Microsoft documents no
   specific error codes for it, so any failure gives `no-interactive-session` (`detail: {reason: "no-user-token",
   win32_error}`), as at the login screen.
2. **Helper launch.** The helper is the runner's own image (`GetModuleFileNameW(NULL)`), started as
   `"<runner exe>" --capture-screen` through the `interactive` path of `exec` (9.4.1): `CreateEnvironmentBlock` of
   the token, the interactive worker of 9.4.1 (v7: `CreateProcessAsUserW` of the worker with `lpDesktop =
   "winsta0\default"` and `CREATE_NO_WINDOW`; the helper in the worker's kill-on-close job), stdin `NUL`, stdout and stderr pipes. After the launch, the runner frees the environment block with
   `DestroyEnvironmentBlock` and closes the user token with `CloseHandle`, on every path, success or failure (v6,
   review PT-01-5 N3). `main` checks for exactly that argument before `StartServiceCtrlDispatcherW`;
   the same `.exe` keeps `runner_sha256` meaningful, and nothing else is installed.
3. **Helper capture**, following Microsoft's "Capturing an Image" sequence [MS-CAPTURE]:
   1. `SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)` (USER32, Windows 10 version 1703
      and later [MS-DPI]), so sizes and pixels are physical, not DPI-scaled. The runner image carries no DPI
      manifest entry; if the call still fails with `ERROR_ACCESS_DENIED` (awareness already set), the helper
      continues (v6, review PT-01-5 N3); any other failure is `FAIL` as below;
   2. `w = GetSystemMetrics(SM_CXSCREEN)`, `h = GetSystemMetrics(SM_CYSCREEN)`: the primary display monitor;
   3. the size check (item 5); too large: print `SIZE <w> <h>` on stderr and exit 3;
   4. `GetDC(NULL)` (the DC for the entire screen [MS-GETDC]), `CreateCompatibleDC`, `CreateCompatibleBitmap(w, h)`,
      `SelectObject`, `BitBlt(…, SRCCOPY | CAPTUREBLT)` (layered windows included [MS-BITBLT]), then `GetDIBits` with
      a `BITMAPINFOHEADER` of `biWidth = w`, `biHeight = -h` (top-down), `biPlanes = 1`, `biBitCount = 32`,
      `BI_RGB`; then release and delete every GDI object;
   5. encode the PNG (item 4) and write it to stdout with `WriteFile` until complete; exit 0.

   Any failing call: print `FAIL <function> <GetLastError>` on stderr and exit 4. All calls are in USER32, GDI32 or
   KERNEL32 (1.2 allowlist unchanged).
4. **Image format.** PNG written by `rounds-core::png` (1.4), byte-deterministic for the same pixels: signature;
   `IHDR` (`w`, `h`, bit depth 8, colour type 2 RGB, compression 0, filter 0, interlace 0); the pixels converted from
   BGRX to RGB, each row preceded by filter byte 0; one zlib stream (header `78 01`, stored deflate blocks of at most
   65,535 bytes, `BFINAL` on the last, Adler-32) split in order into `IDAT` chunks of at most 1,048,576 data bytes;
   `IEND`. No other chunk.
5. **Size limit.** With `raw = h × (1 + 3w)`, `z = 2 + raw + 5 × ceil(raw / 65535) + 4` and
   `png = 8 + 25 + z + 12 × ceil(z / 1048576) + 12`, the PNG is exactly `png` bytes. It must be at most 64 MiB
   (67,108,864), which covers 4096 × 4096 (`png` = 50,340,228). 1920 × 1080 gives 6,222,478 bytes, 3840 × 2160 gives 24,887,599.
6. **Runner result.** The runner reads the helper's stdout into `<scratch>\screenshot-<id>.png` (at most 64 MiB + 1
   byte; more is `internal`) and its stderr (first 4 KiB), and waits for the exit within the op's `timeout_ms` (the
   tool sends 60000; expiry is `timeout`; the runner terminates the worker, whose job object kills the helper).
   - Exit 0: the runner checks the signature, that `IHDR` comes first and `IEND` last, and that the length equals
     `png` for the `IHDR` size (else `internal`). It streams the file on stream 0 and returns `{sha256, bytes,
     format: "png", width, height}`.
   - Exit 3: `too-large`, `detail: {width, height, png_bytes}`.
   - Exit 4: `io`, `detail: {function, win32_error}`.
   - Any other exit: `internal`, `detail: {helper_exit, stderr}`.
7. **Content.** The op makes no claim about what is on screen. While the console shows the lock screen or another
   secure desktop, GDI may fail (exit 4) or return black pixels. 9.7 takes the screenshot only after `desktop` reports
   `ready`.

**Microsoft references for 9.4.1, 9.4.7 and 9.4.8** (learn.microsoft.com, read 2026-12-03):

- [MS-PNPUTIL] `/windows-hardware/drivers/devtest/pnputil-command-syntax`
- [MS-DISPARRIVAL] `/windows-hardware/drivers/install/guid-display-device-arrival`
- [MS-OPENADAPTER] `/windows-hardware/drivers/ddi/d3dkmthk/nf-d3dkmthk-d3dkmtopenadapterfromdevicename` and
  `…/ns-d3dkmthk-_d3dkmt_openadapterfromdevicename`
- [MS-ENUMADAPTERS2] `/windows-hardware/drivers/ddi/d3dkmthk/nf-d3dkmthk-d3dkmtenumadapters2`
- [MS-ADAPTERINFO] `/windows-hardware/drivers/ddi/d3dkmthk/ns-d3dkmthk-_d3dkmt_adapterinfo`
- [MS-WTSQUERYUSERTOKEN] `/windows/win32/api/wtsapi32/nf-wtsapi32-wtsqueryusertoken`
- [MS-DPI] `/windows/win32/api/winuser/nf-winuser-setprocessdpiawarenesscontext` and
  `/windows/win32/hidpi/dpi-awareness-context`
- [MS-GETDC] `/windows/win32/api/winuser/nf-winuser-getdc`
- [MS-BITBLT] `/windows/win32/api/wingdi/nf-wingdi-bitblt`
- [MS-CAPTURE] `/windows/win32/gdi/capturing-an-image`
- [MS-ASSIGNJOB] `/windows/win32/api/jobapi2/nf-jobapi2-assignprocesstojobobject` (Remarks, "Terminal Services")
- [MS-JOBOBJECTS] `/windows/win32/procthread/job-objects`
- [MS-CREATEPROCASUSER] `/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessasuserw`
  (`bInheritHandles`, "Terminal Services")
- [MS-PROCFLAGS] `/windows/win32/procthread/process-creation-flags` (`CREATE_NO_WINDOW`)
- [MS-SCHTASKS-CREATE] `/windows-server/administration/windows-commands/schtasks-create` (`/tr`, `/xml`; v7.2 r2)
- [MS-CMDLIMIT] `/troubleshoot/windows-client/shell-experience/command-line-string-limitation` (8,191 characters; v7.2 r2)

### 9.5 Guest paths, access and lifetimes

- **Work root** `<work>` = `W:\rounds\`, or `C:\ProgramData\rounds\work\` when `W:` is not mounted (`work_volume:
  "C"` in `hello`). `W:` is the child's work disk (the slot's `work.qcow2`, 3.4), which survives `child reset`.
  - `<work>\media\<job-id>\`: files the tool `put`s for a job;
  - `<work>\tests\<job-id>\<test>\out\` and `reference\` (6.9);
  - `<work>\scratch\<session>\`, `<session>` = `<boot_id>-<n>` (n counts sessions since service start): runner
    temporary files.
- **Lifetimes.** `scratch\<session>\` is removed when the session ends; `scratch\` is emptied at service start.
  `cleanup {keep_job_id}` removes every directory under `<work>\media\` and `<work>\tests\` except those named
  `keep_job_id`. The tool calls `cleanup {keep_job_id: <job>}` at the start of a guest job (before any `put`), which
  clears leftovers of jobs that ended without cleanup, and `cleanup {keep_job_id: null}` at job end after evidence
  collection. A failed cleanup is an infra event only. `C:\ProgramData\rounds\` holds only the runner's own files.
- **Write policy.** `put` targets must be below `<work>\media\` or `<work>\tests\`. `exec` children may write
  anywhere their token allows; the runner itself writes only below `<work>` and `C:\ProgramData\rounds\`.
- **Read policy** (`get`, `hash`): below `<work>`, `C:\ProgramData\rounds\`, `C:\Windows\MEMORY.DMP`,
  `C:\Windows\Minidump\`, `C:\Windows\INF\setupapi.dev.log`, `C:\Windows\INF\setupapi.app.log`,
  `C:\Windows\System32\DriverStore\FileRepository\`, `C:\Windows\System32\drivers\`, `C:\Windows\LiveKernelReports\`.
  Event logs are read only through `eventlog`.
- **`exec` path and `cwd`** may be any absolute path.
- **Path checks.** Paths are absolute drive paths (`X:\…`); `\\?\`, UNC, `..` components, and `:` after the drive
  letter (alternate data streams) are refused. The runner normalizes with `GetFullPathNameW` and compares prefixes
  case-insensitively at a `\` boundary. A refused path is `access-denied`.

### 9.6 Recordings and equivalence (testing rule 3)

- **Archived old-route recordings: none are canonical.** A read-only search of `tmp/` (2026-12-03) found only
  reviewer-written fake QGA fixtures (for example `tmp/runs/R48/goal7-review372-v12/full/*/fixture-qga-output`,
  `tmp/runs/R02/goal7-vm-prep/card372-exit/qga-fixture-transcript.txt`, "a fake QGA transport") and lane logs that
  name commands without their arguments (`tmp/runs/G01/plan8-card376-secondstart/events.jsonl`: `"command": "QGA
  guest-exec"` with the reply only). Neither records argv, stdin and reply in the 9.8 format, so neither is a fixture.
- **Recording.** The guest-side exchanges of the old route are recorded in PT-18's single recording session (10.2
  precondition 1), through the `virsh` recorder (9.8): the `w11_guest.py` paths that the runner replaces
  (`cmd_install` with its exit and the `pnputil` read-back, adapter enumeration, event log export, device restart),
  run once on c04 against one artifact. They land in `tools/rounds/tests/fixtures/guest/`. PT-19 uses them for
  semantic equivalence (installer exit mapping, `published_name`, adapter fields) once they exist.
- **Transport adapter (v7.2 r2; coordinator decision 2026-12-03, PT-18-2).** `w11_guest.py` runs on aiswarm and
  reaches Edi through a fixed `ssh … edi <remote command>`, so a `PATH` change on aiswarm would bypass the recorder.
  In the one recording session only, the old helper is run through an in-memory Python transport adapter (a
  `python3 -B -c '<text>'` program that only prefixes the remote command with the recorder environment, PT-18
  recording plan). This is allowed because it records the old tool; it is not part of the new tool or the round
  loop. Its exact text is approved on PT-18 (#460) with its SHA-256 before the session, is never added to the
  repository as a file, and is used nowhere else. Its digest is in every guest fixture header (9.8).
- **What PT-19 proves offline now** (no recordings needed): protocol conformance in `rounds-core` and `rounds-runner`
  over an in-process pipe with a fake op backend, using byte vectors written from this section and reviewed
  (`tools/rounds/tests/fixtures/runner-spec/`; these are specification vectors, not recordings, and are named as
  such). Cases: framing and every protocol error of 9.2; `hello` both forms and both mismatch directions; sequential
  ids; `upload_streams` for every `exec`/`put` argument shape including malformed `stdin`, and the drain in every
  outcome (refusal, timeout, child exit, closed stdin, digest mismatch); the direction rule; stream end frames, empty
  transfers, `seq` gaps; stdout/stderr attribution and caps; stdin digest mismatch; timeout kill; `put` partial-file
  handling; registry value encoding; Verifier output parsing (from Microsoft's documented `verifier /querysettings`
  format); the PNG encoder and the 9.4.8 size formula; the helper exit mapping; `/enum-interfaces` parsing and the
  LUID join (9.4.7); path checks; `boot_id` persistence logic behind a registry shim.
- **What is proven live** (wave 3, 9.7): Windows behaviour that no offline shim can show (SCM, virtio-serial,
  sessions and tokens, NTSTATUS exits, job-object kill, `pnputil`, power).

### 9.7 Live runner check: `rounds child runner-check` (PT-19, wave 3)

```
rounds child runner-check <slot> [--package <artifact-key>] [--cycle]      (coordinator)
```

A job of kind `child` (result block `child` with `action: "runner-check"` and `runner_check`, 6.1). It needs custody
and a slot whose base carries the runner (PT-29). It opens a session and runs these cases in order, each `pass`,
`fail` or `skipped` with a detail; the job is `pass` when no case fails. It stops at the first case that leaves the
guest uncertain (8.8).

| Case | Check |
|---|---|
| `hello` | protocol 1; `runner_sha256` equals the base's recorded runner; `windows_build` equals the base's |
| `adapters` | one display adapter with `vendor_id` 10DE is listed, with a non-null `luid` that is also returned by `D3DKMTEnumAdapters2` (not in `unmatched_luids`) |
| `registry` | `registry_get HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion [CurrentBuild, UBR]` agrees with `hello.windows_build` |
| `exec-system` | `C:\Windows\System32\whoami.exe` in `system` prints `nt authority\system` |
| `exec-interactive` | `whoami.exe` in `interactive` prints the console user from `desktop`; `skipped` when `console` is null, then `no-interactive-session` is required instead |
| `exec-service-kill` (v7.1, F3; task XML v7.2 r2, PT-19-5) | A crashed service leaves no interactive child (9.4.1 step 4). Requests are sequential (9.3), so the kill comes from a SYSTEM scheduled task, registered from XML so that no `/tr` action exists (Microsoft documents a 262-character limit for `/tr` [MS-SCHTASKS-CREATE]; the v7.1 action was 349 and 383 characters on the two work roots). Let `<d>` = `<work>\tests\<job-id>\service-kill`. (1) `put` `<d>\task.xml` (data, not a script): UTF-16LE with BOM, `<?xml version="1.0" encoding="UTF-16"?>`, a Task Scheduler 1.2 `Task` with `Principals/Principal` `UserId` `S-1-5-18` and `RunLevel` `HighestAvailable`, no triggers, `Settings` `MultipleInstancesPolicy` `IgnoreNew`, `DisallowStartIfOnBatteries` and `StopIfGoingOnBatteries` `false`, `ExecutionTimeLimit` `PT5M`, `Enabled` `true`, and one `Actions/Exec` with `Command` `C:\Windows\System32\cmd.exe` and `Arguments` (XML-escaped) `/c mkdir "<d>\out" 2>NUL & ping -n 6 127.0.0.1 >NUL & taskkill.exe /f /fi "SERVICES eq RoundsRunner" & ping -n 3 127.0.0.1 >NUL & tasklist.exe /fi "imagename eq ping.exe" /v /fo csv /nh > "<d>\out\tasklist.csv" & sc.exe start RoundsRunner`; then `system` exec `schtasks.exe /create /f /tn RoundsCheckServiceKill /xml <d>\task.xml` and `schtasks.exe /run /tn RoundsCheckServiceKill`. (2) `interactive` exec `cmd.exe /c ping -n 60 127.0.0.1 >NUL` with `timeout_ms` 90000: it ends `runner-lost` or, when the host side does not see the port close, `timeout`; the tool ends that session either way (9.1). (3) Open a new session (new `hello`, same `boot_id`), `get` the CSV: no row whose user is the console user (the silent child is gone within 2 s of the kill). (4) `system` exec `schtasks.exe /delete /f /tn RoundsCheckServiceKill`. `skipped` when `console` is null. **Offline test (PT-19):** `rounds-core` builds the XML and the three `schtasks` argv for both work roots (`W:\rounds\` and `C:\ProgramData\rounds\work\`) with the longest job ID (31 characters, 2); a golden test asserts the bytes, that the XML parses (`roxmltree`) with the fields above, that no argv contains `/tr`, that every argv element is at most 260 characters, and that `Arguments` decoded is at most 8,191 characters (the documented `cmd.exe` command-line limit [MS-CMDLIMIT]). The live check (wave 3) confirms registration on both work volumes |
| `exec-exit` | `cmd.exe /c exit 3` → 3; `cmd.exe /c exit -1073741819` → 3221225477 |
| `exec-env` | `cmd.exe /c echo %Rounds_Check%` with `env {"ROUNDS_CHECK": "<nonce>"}` prints the nonce |
| `exec-streams` | `cmd.exe /c "echo out& echo err 1>&2"`: stdout `out\r\n`, stderr `err \r\n`, each with its own end frame |
| `exec-stdin` | `C:\Windows\System32\findstr.exe /r "^"` with 3 MiB of stdin echoes it byte for byte; a wrong `stdin.sha256` gives `digest-mismatch`. The vector (v5, N5) is 3,072 lines, each 1,022 printable ASCII bytes (`0x21`–`0x7E`, a fixed pattern from the line number) plus CRLF, 3,145,728 bytes; Microsoft does not document `findstr` for long or unterminated lines, so the vector has neither |
| `exec-timeout` | `ping.exe -n 120 127.0.0.1` with `timeout_ms` 3000 gives `timeout`; then `tasklist.exe /fi "imagename eq ping.exe" /fo csv /nh` lists no process |
| `put-get-hash` | an empty file and a 3 MiB file (several frames) round-trip with `put`, `get`, `hash`; a wrong digest gives `digest-mismatch` and leaves no file; `get` with a small `max_bytes` gives `too-large` |
| `paths` | `get C:\Windows\System32\config\SAM` gives `access-denied` |
| `eventlog` | `eventlog System` since 10 min returns a non-empty EVTX |
| `desktop` | `ready` is true when `console` is non-null |
| `screenshot` | after `desktop` is `ready`: a PNG whose `IHDR` size equals the primary display size and whose length equals the 9.4.8 formula; `skipped` without a console user, and then `no-interactive-session` is required instead |
| `dumps` | the list is returned (may be empty) |
| `cycle` (with `--cycle`) | `power shutdown`, domain shut off, `child start`, new `hello` with a different `boot_id` |
| `install` (with `--package`) | `put` the artifact's package, `install`, `published_name` non-null, `driver_files` hashes match the artifact, `device restart`, `verifier query`, `trace start`/`stop`, `ringlog` (`no-provider` accepted before PT-31) |
| `cleanup` | `cleanup {keep_job_id: null}` leaves `media\` and `tests\` empty |

PT-11's live binding check is the `install` case's `driver_files`/`hash` comparison. Exit-code and session tests in
`rounds-runner/tests/` stay offline (1.1); the live counterparts are the cases above.

### 9.8 Recorded fixtures (testing rule 3)

- **Host commands.** Fixtures go in `tools/rounds/tests/fixtures/host/<path-name>.jsonl`, one line per external command:
  `{argv: [..], call, stdin_sha256, exit, signal, cancelled, stdout, stderr, duration_ms, depth}` (`depth` v7;
  `signal`, `cancelled` v7.2 r2, below). `call` (v7.2 revision 3, N5): the call's token `<t>` (string, 16 lowercase
  hex characters, "Cancellation" below), on the line from `W` and on the line from `R`; a line written before it
  reads `call` as null, and replay does not match on it. **How the command ended** is exactly one of: `exit` (int) with `signal` and
  `cancelled` null, when the real command exited; `signal` (int, the terminating signal number from the wait status)
  with `exit` and `cancelled` null, when a signal ended it; `cancelled` (object, "Cancellation" below) with `exit` and
  `signal` null, when the wrapper itself ended before the real command did. The shell form `128 + n` is never used,
  because it collides with a real exit status. A line written before v7.2 r2 without `signal`/`cancelled` reads them
  as null (as `depth` defaults to 0).
- **Recording host commands.** The recorder is the `rounds` binary, invoked through a symlink named after the command
  (`virsh`, `qemu-img`, `mdevctl`, `systemctl`, `journalctl`, `nvidia-smi`, `swtpm`, and from v7 `systemd-run`,
  `chown`, `sha256sum`, `nice`, `ionice`), placed first on `PATH`. v7 (PT-18-1 recording plan): the deployed tool
  (`a1aba080`) also calls `systemd-run` (TPM startup), `chown`, `sha256sum`, and `nice` with an `ionice`/`qemu-img`
  pipeline; every name it calls through `PATH` gets a wrapper. Deployed executables are never replaced or moved.
  - **Nested calls.** A wrapper passes `PATH` unchanged to the real command, so a command that execs another by name
    (`nice … ionice … qemu-img …`) reaches the next wrapper. Each wrapper writes its own line when its real command
    exits, so an inner call's line precedes the outer one. Each line carries `depth` (int): the wrapper reads
    `ROUNDS_RECORD_DEPTH` (absent = 0), writes it as `depth`, and passes it plus 1 to its child. The replay layer
    serves only `depth` 0 lines to the port, matched by full argv; deeper lines are evidence of what the outer
    command ran and are checked for presence in the replay test.
  - **Absolute paths through `systemd-run`.** `systemd-run` starts its command through the service manager, which
    does not use the caller's `PATH`, so the absolute `swtpm` it names is not wrapped. The `systemd-run` line records
    the full argv, which includes the absolute `swtpm` path and every `swtpm` argument; that line is the record of
    the TPM start. Its stdout and stderr are `systemd-run`'s own. The port's replay test asserts the `swtpm` argv
    from that line.
  - A command the deployed tool calls by absolute path outside `systemd-run` cannot be wrapped; PT-18 lists any it
    finds in its recording handoff with the source line, and the coordinator decides before the session.
  - **Install path (v7).** On Edi the recorder binary and its symlinks go in
    `/usr/local/libexec/rounds-recording-PT-18/`. That directory is a host change outside the standing round
    operations: it is created only after the owner approves it on PT-18, and removed after the session; both are
    recorded on PT-18. Nothing else on Edi changes for the recording.
  - In that mode it runs the real command from `ROUNDS_RECORD_REAL_PATH`, logs the exchange to `ROUNDS_RECORD_LOG`,
    and exits with the real status. `ROUNDS_RECORD_REAL_PATH` is a `PATH`-style search list (the session's
    original `PATH`), in which each wrapper looks up its own `argv[0]` basename. Each fixture line is written with
    one `write` on an `O_APPEND` descriptor, because nested wrappers append to the same log (v7.1, review PT-01-7 N2).
  - PT-18 records the **deployed** `/usr/local/sbin/vgpu-rounds` on Edi this way (10.1), not the tracked file, in
    one coordinator-scheduled recording session before custody is taken (10.2).
  - The replay layer in `rounds-core` serves the same file to the port. A `depth` 0 line with `signal` set is served
    as a signal death, and one with `cancelled` set as a cancellation (`ReplayEnd::Cancelled`), never as an exit
    status: the port maps it to its own timeout or cancellation status (8.4), and the port's replay test asserts
    that mapping. Deeper `cancelled` lines are evidence, like other deeper lines.
  - Each fixture file starts with a header line
    `{recorded_utc, recorder_tool_id, old_tool: "<path>@<sha256>", command: [..]}`.
- **Cancellation (v7.2 r2, PT-18-2).** The caller of a wrapper (the old tool) may end it at any time; Python's
  `subprocess.run(timeout=)` sends `SIGKILL` to the wrapper alone, which no handler can catch. The recorder therefore
  keeps the guarantee in a second process, without signal handlers:
  1. The wrapper `W` (in its caller's process group) first starts the **reaper** `R`: its own binary,
     `rounds record-reaper --token <t> --log <ROUNDS_RECORD_LOG> --depth <d> -- <argv>` (valid only in recorder mode,
     that is with `ROUNDS_RECORD_LOG` and `ROUNDS_RECORD_REAL_PATH` both set (v7.2 revision 3, nit 3); otherwise 64;
     no role, not an agent command), with `process_group(0)` and with `ROUNDS_RECORD_TOKEN` removed from its
     environment (it gets `<t>` only through `--token`), so no reaper carries a token and no outer reaper signals an
     inner one. Each nested reaper writes its own line, possibly after the outer one (v7.2 revision 3, N3). Its stdin
     is a pipe whose write end only `W` holds; stdout and stderr are null. `<t>` is 16 lowercase hex characters from
     8 bytes of `/dev/urandom`. If `R` cannot be started, `W` runs nothing and exits 70 with
     `rounds recorder: reaper failed` on stderr.
  2. `W` starts the real command with `process_group(0)`, `ROUNDS_RECORD_DEPTH=<d+1>` and
     `ROUNDS_RECORD_TOKEN=<inherited>:<t>` (just `<t>` when none is inherited), then writes `P <pgid>\n` to `R`.
  3. `W` copies the real command's stdout and stderr to its own while recording them, waits for it, appends the line
     (with `call` = `<t>`), writes `D\n` to `R` and closes the pipe. It then ends as the real command ended: it exits
     with the same status, or, after a signal death, sends itself the same signal (`raise_self`, 1.4) and exits
     `128 + n` only if it is still alive. A failed write to `R` prints `rounds recorder: reaper lost` on stderr; the
     session stops on it.
     - **`SIGPIPE` (v7.2 revision 3, F5).** The Rust runtime starts `W` with `SIGPIPE` ignored, `Command` restores
       the default only in children, and `sigaction` is not allowed (1.4). So `raise_self(SIGPIPE)` does nothing,
       and for a real command killed by `SIGPIPE` the line says `signal: 13` while the caller sees exit 141 (a Python
       caller sees `141`, not `-13`). This is the one signal death `W` does not reproduce; the replay serves the
       line's `signal: 13`, and the port's replay test uses that.
     - **`EPIPE` towards the caller (F5).** When a write of a forwarded stream to `W`'s own stdout or stderr fails
       with `EPIPE`, `W` stops forwarding that stream and closes its read end of the real command's pipe for it, so
       the real command sees the broken pipe it would have seen without the recorder. The line's `stdout`/`stderr`
       holds the bytes `W` read before the close. The other stream and the wait continue unchanged.
  4. `R` exits 0 on `D`. On end of file without `D` (`W` died, however), `R` scans `/proc/*/environ` for processes
     whose `ROUNDS_RECORD_TOKEN` has `<t>` as a `:`-separated component, reads each one's process group from field 5
     of `/proc/<pid>/stat` (no `getpgid`, 1.4), and sends `SIGTERM` to each such group. It rescans every 100 ms for
     10 s and signals newly found groups the same way. Then it sends `SIGKILL` to the group of every process that a
     fresh scan still finds carrying the token, and rescans for up to 10 s more. A group is signalled only while a
     scan shows a member carrying the token (the proof rule of 8.3 b). The `pgid` from `P` is recorded, never
     signalled on its own. This also covers a kill between the spawn and `P`, and nested wrappers' groups below it.
     Group kills go through `kill_group` (`pgid <= 1` refused) (v7.2 revision 3, N4). Before appending, `R` reads
     `ROUNDS_RECORD_LOG`; if a line with `call` equal to `<t>` already exists (`W` appended and died before `D`), it
     appends nothing (v7.2 revision 3, N5). Then it appends the line with `call` = `<t>`, `exit`, `signal`,
     `stdin_sha256`, `stdout`, `stderr` null and `cancelled: {cause: "wrapper-ended", pgid (int or null), term_sent:
     bool, kill_sent: bool, survivors: [pid..], units: [..]}`. `term_sent`/`kill_sent` mean that at least one group
     was signalled with that signal. `survivors` lists the processes still carrying the token after the last rescan
     (normally empty; non-empty stops the session).
  5. **Units.** A transient unit started by `systemd-run` runs under the service manager, outside the process tree
     and without the token, so neither `W` nor `R` stops it. For a `systemd-run` line `cancelled.units` (and, on a
     normal end, the line's argv) names the unit from `--unit <name>`, `--unit=<name>` or `-u <name>`, or
     `"<unnamed>"`. The recorder never stops a unit itself; a cancelled `systemd-run` line stops the session, and the
     coordinator accounts for the unit (PT-18 recording plan).

  **Guarantee.** Whatever ends `W` (`SIGKILL` to `W` alone, a signal to the caller's group, a crash), no process
  that carries `W`'s token survives `W` by more than 20 s plus scan time, and the fixture says so in one line.
  Outside the guarantee: service-manager units (recorded in `units`), effects carried out by a daemon on the command's
  behalf (for example a domain that `libvirtd` started for a killed `virsh`; v7.2 revision 3, nit 5), and a
  descendant that clears its environment (none among the deployed tool's commands). **Signal primitives** (1.4):
  only `kill` (`kill_group` and `raise_self`) and `process_group(0)`; no signal 0, `sigaction`, `signalfd`, `prctl`
  (`PR_SET_PDEATHSIG`), `pidfd`, `getpgid` or `setsid`. **Tests (PT-18)**: a three-level nested call (`nice` →
  `ionice` → a sleeping real command) with (a) `SIGKILL` to the outer `W` alone, (b) `SIGTERM` to the caller's
  group, (c) a `#[cfg(test)]` stop between the spawn and `P`, each leaving no token-carrying process and the
  `cancelled` lines; (d) a real command killed by `SIGTERM` (or `SIGKILL`) gives `signal: n` and the caller sees the
  same signal death (not `SIGPIPE`, F5); (e) `W` stopped (`#[cfg(test)]`) between its append and `D` leaves exactly
  one line for the call (v7.2 revision 3, N5). Mutants: no token scan; `R` in the caller's group; `128 + n` written
  as `exit`; `SIGKILL` to the `P` group without a token-carrying member (v7.2 revision 3, N4).
- **Guest runs.** Fixtures go in `tools/rounds/tests/fixtures/guest/<name>.jsonl`. They record the old QGA exchanges
  (`virsh qemu-agent-command` argv and reply) the same way, in the same session (9.6).
  - **Header (v7.2 r2).** A guest fixture's header line has the host fields plus
    `helpers: [{path, sha256}]`, sorted by `path`, exactly the pinned old helpers the session ran
    (`windrivers2/tools/w11_guest.py` and `windrivers2/tools/check_wddm_media.py`, repository paths, SHA-256 of the
    files at the recorded commit), and `transport_adapter: {sha256, bytes}`, the SHA-256 and length of the adapter's
    program text (9.6) exactly as approved on #460. Host and board fixtures have neither field. The replay test
    checks that both are present and well formed and that `transport_adapter.sha256` equals the digest approved on
    #460, which PT-18 copies into `tools/rounds/tests/fixtures/guest/APPROVED.txt`.
  - **Payloads are digest-backed (v7.2 r2; coordinator decision 2026-12-03).** Push and pull bytes (driver package
    `guest-file-write` `arguments.buf-b64`; EVTX and other `guest-file-read` `return.buf-b64`) are not stored in Git.
    In the fixture line the base64 string is replaced by the string `@payload:<sha256 of the decoded bytes>:<decoded
    size>`, and the line gets `payloads: [{in: "argv"|"stdout", field: "arguments.buf-b64"|"return.buf-b64",
    sha256, size}]`. The raw exchange and bytes stay in the session's access-restricted evidence outside Git, with
    their digests. **Who rewrites (v7.2 revision 3, F8):** the recorder itself (`rounds` as the `virsh` wrapper),
    at record time, when it writes the line. It forwards the real bytes to its caller unchanged, writes each decoded
    payload to `<directory of ROUNDS_RECORD_LOG>/payloads/<sha256>` (written to a temporary name in that directory,
    `fsync`ed and renamed; an existing file of that name is kept), and only then appends the rewritten line. No
    later step rewrites a fixture: no post-processing command exists, and testing rule 3 forbids writing fixtures
    from new code. The directory of the session's `ROUNDS_RECORD_LOG` is that evidence and stays outside Git. Replay: for a push, it decodes the port's `buf-b64` and requires the same SHA-256 and size (else
    the replay fails the test); for a pull, it serves the reply only when the test supplied bytes with that digest
    and size (`supply_payload(bytes)`), and otherwise fails with `payload not supplied: <sha256>`; it never invents
    bytes. A committed guest fixture is at most 1 MiB.
- **Board.** Fixtures go in `tools/rounds/tests/fixtures/board/<name>.jsonl`. They record `t3-kb` argv and replies
  (PT-34).

## 10. Edi side

### 10.1 `rounds host` (runs on Edi only)

This group ports the Edi lifecycle tool one to one. The reference is the copy **deployed** on Edi,
`/usr/local/sbin/vgpu-rounds`, identified by the SHA-256 that PT-18 records from Edi. It is not the tracked
`windrivers2/tools/vgpu_rounds.py` (1,637 lines), which carries later changes, for example `manager_mutation` and
`.admission/project-admission.lock`.

- **What is known offline.** Lane captures under `tmp/runs/G0*/…/vgpu-rounds-installed.py` show three variants on
  2026-12-03: SHA-256 prefixes `feeb97f8` (1,321 lines), `cf84a1a0` (1,471) and `a1aba080` (1,510, the latest). None
  contains `project-admission`, `manager_mutation` or `.admission`. The only lock is `flock` on
  `/mnt/vgpu/ledger.lock`. Which variant runs on Edi is not established offline.
- PT-18 records the deployed copy's digest and takes all lifecycle recordings (9.8) against it.
- The deployed c04 launcher chain is also in PT-18's scope: `run_forced.py` (the SSH forced-command entry, which has
  no ledger row yet), `/usr/local/libexec/vgpu-c04/run_broker.py` and `trusted_install.py`, with the broker they
  start. PT-18 compares the ledger's archived copies with the bytes on Edi and updates `sha256`/`preserved`.
- A behaviour of the tracked file that the deployed copy lacks is ported only if this note lists it.

The group:

```
rounds host init | adopt | status | audit | gc [--apply] | ledger compact
rounds host slot define <N> | undefine <slot> | display <slot> vga|ramfb
rounds host base import <dir> --src <commit> [--note <t>] | publish <id> | build [--package <iso>] [--pins <f>] [--support <iso>] [--skip-tidy] [--publish] [--recipe <file>]
rounds host round open | close
rounds host child start <slot> | stop <slot> [--require-clean|--hard] | reset <slot> [--start] | release <slot> [--evidence <f>...] [--failed]
rounds host media insert <slot> <iso-path> | eject <slot>          (new: replaces hand `virsh change-media`, PLAN6 "Not yet done")
rounds host runner <slot>                                          (frame relay, 9.1)
rounds host journal follow --since <cursor>                        (Xid watcher feed, 8.8)
rounds host custody check | take --reason <text> --agent <agent>            (10.2)
rounds host snapshot create|restore|remove <slot> <snapshot-key>    (PT-25, 3.4)
rounds host put <path> | get <path>                                (file transfer over stdio, digest-checked)
```

- **Exit codes.** The host group keeps the old exit codes: 0 done, 1 error, 2 refused, 3 domain ended before the agent
  answered. With `--json`, it prints one object `{schema:"rounds.host/1", ok, exit, refused_reason, error, tail: [..], data}`.
- **Calling it.** The aiswarm side calls the group as
  `ssh -o BatchMode=yes -o ConnectTimeout=30 <edi> /usr/local/libexec/rounds/current/rounds host <argv>`. With the
  forced command from PT-32, the argv travels as one JSON array on stdin (`--stdin-argv`).
- **Path rules.**
  - The host side writes only below `/mnt/vgpu`.
  - It reads input files only below `/mnt/vgpu` and the read-only input roots in `/mnt/vgpu/config.json` key
    `input_roots` (default `["/mnt/support"]`). This keeps today's
    `base build --support /mnt/support/virtio-win-0.1.302.iso`.
  - `put` writes only under `/mnt/vgpu/slots/<slot>/media/`, and `get` reads only under `/mnt/vgpu/evidence/` and
    `/mnt/vgpu/dumps/`.
  - Anything else is refused (2).
- **Admission.** The admission rules (`machine-vgpuwork.slice`, `/machine/vgpuwork`) and the c04 broker's capacity
  check are ported (8.6). Retiring the broker's c04-only constants (round `r0009`, base `b0004`, ISO digest) is part
  of PT-18; they become ordinary slot state.
- **Locks.** Every `rounds host` command that changes state holds `flock` on `/mnt/vgpu/ledger.lock` for each ledger
  read-modify-append, as the deployed tool does. Every command that names a slot also holds `flock(LOCK_EX)` on that
  slot's `/mnt/vgpu/slots/<slot>/slot.json` (opened read-only; the file exists and is ledgered by `slot define`) for
  its whole duration, waiting at most the step's timeout. `base build` holds the c01 lock (the borrowed mdev).
- **Cancellation.** The aiswarm side keeps the SSH stdin open for the whole call. `rounds host` treats EOF on stdin
  (the client died or was killed) as cancellation: it stops at the next point where no ledger event is half done,
  appends `failed` for any open `intent` it wrote, releases its locks and exits 1. A `put` that reaches EOF before
  its announced byte count is cancelled the same way.
- **Ledger.** Edi ledger events written by the port carry the extra field `"tool": "rounds"`. The deployed tool
  merges unknown fields and ignores them.

### 10.2 Exclusive custody (owner decision D9, 2026-12-03)

The old route and the new tool never run side by side on Edi. From the new tool's first live use, the tool has
exclusive custody of all four slots (`c01`..`c04`) and of the builder domain `c00`. The old tooling (`vgpu-rounds`,
the c04 broker, the guest PowerShell scripts) is not used for live work at all until PT-43. Problems are fixed in the
new tool as they come. The old scripts stay in Git untouched (brief rule 5) as the reference for recordings only.

**Preconditions before the first live use** (coordinator, in this order, each recorded on PT-18):

1. PT-18's recording session (9.8) is done: the deployed `vgpu-rounds` SHA-256, its lock and refusal behaviour, the
   c04 launcher chain bytes, and the state of every slot and of `c00` (domain state, ledger entries, files in the
   slot directory) are recorded. This is the last use of the old tool on Edi apart from precondition 2's `round
   close` (v7.1, N5).
2. Old-route work has stopped: the old round is closed with the old tool's own `round close` (which releases every
   `child/<rid>/<slot>` with its evidence rules), and no old-route process (`vgpu-rounds`, the broker, a guest-agent
   session) and no `flock` holder on `/mnt/vgpu/ledger.lock` is active. **Retained children (v7, PT-18-1):** when
   the open round has retained or parked children (on 2026-12-03, round `r0010` with four parked children), `round
   close`, and any recording-session command (precondition 1, 9.8) that resets, starts, removes or closes a
   retained child (for example `child reset c04`), run only after the owner has approved (v7.1, review PT-01-7 F4), on PT-18, that their evidence is preserved: the coordinator
   copies the evidence the cards need off the guests and Edi, records each copy's path and SHA-256 on PT-18, and
   asks for the approval. Without it the round stays open and custody is not taken.

`rounds custody take --reason <text>` is not a separate precondition: it is step 2 of the first-live-use sequence
below, after the read-only step 1 (v5, review PT-01-4 S8 ii). The read-only commands of step 1 need no custody
(4.11).

**`rounds custody take`** runs `rounds host custody take` on Edi. Holding `ledger.lock` and the four slot locks
(10.1), it first runs the same checks as `rounds host custody check` and refuses (2) with the complete list of
findings if any of these exist:

- an open round (a live `round/*` ledger entry);
- a live `child/*` entry of any kind, or any of `disk.qcow2`, `nvram.fd`, `tpm-state`, `work.qcow2` in a slot
  directory;
- a pending base build (a `build` entry in `intent`, `created`, `removing` or `failed` with `keep`), or leftover files
  in `slots/c00/` named `disk.qcow2`, `nvram.fd`, `tpm-state`, `work.qcow2` or `domain.xml.tmp` (the files the
  installed tool treats as builder leftovers, `vgpu-rounds-installed.py` `a1aba080` L744–748);
- any unresolved `intent` or `removing` event, or any ported-`audit` problem (orphan, missing path, bad backing);
- a slot or builder domain that is not shut off;
- another process holding `ledger.lock` (a non-blocking `flock` attempt fails) before the tool's own wait;
- `/mnt/vgpu/.admission/` existing with any file in it (a fence of the tracked tool's design);
- a running process whose command line contains `vgpu-rounds`, `vgpu_c04_broker`, `run_broker.py` or
  `qemu-agent-command` (from `/proc/*/cmdline`);
- a trigger that can still start old-route work: an `authorized_keys` entry of root whose `command=` names
  `run_forced.py`, `vgpu-rounds` or `vgpu_c04_broker`, and any enabled systemd unit or timer whose unit file
  (`systemctl cat`) names one of them. PT-18 records these in precondition 1. Disabling them is a host change the
  owner approves; it is part of precondition 2.

**Idempotence.** If a live `custody/rounds` event already exists, `host custody take` appends nothing and returns
that event's `seq` (`data.already = true`), so a rerun after a kill between the Edi event and `state/custody.json`
completes the aiswarm write without a second event. When all checks pass, it appends one Edi ledger event (kind `custody`, id `custody/rounds`, op `created`,
`slots: ["c01","c02","c03","c04"]`, `builder: "c00"`, `agent`, `reason`, `"tool": "rounds"`; no file, 3.4). The
aiswarm side then writes `state/custody.json` (3.2) with that event's `seq`. Custody is taken once and has no
`return`; PT-43 removes the old tool instead. `rounds host custody check` runs the same checks read-only and prints
the findings (exit 0 when clean, 2 otherwise); the coordinator uses it to prepare step 2.

**After custody.** The tool keeps each slot's child as the Edi ledger entry `child/rounds/<slot>` (3.4). It does not
open rounds: `rounds host round open|close` exist only for replay parity with the recordings and are refused (2)
after custody. Every guest command needs `state/custody.json` (4.11).

**Foreign-change check (cheap safety net).** After each of its host steps, the tool records `edi_fingerprint` in the
aiswarm slot record: the Edi ledger `seq` of the last event for `child/rounds/<slot>`, the domain state, the SHA-256
of `virsh dumpxml --inactive`, and `(size, mtime_ns)` of each child disk file. Before each host step it compares the
record with the current values. Any difference the tool did not cause quarantines the slot
(`reason = "foreign-change"`), ends the job `quarantined` and preserves the evidence (8.8). It is a check, not a
coexistence mechanism: nothing else is expected to write.

**First live use (wave 3).** One sequence, after preconditions 1–2, in this order, c04 first:

1. read-only: `rounds child status c04`, `rounds slot status c04`, `rounds host audit`, `rounds host custody check`;
2. `rounds custody take --reason <text>` (coordinator);
3. lifecycle on the current base: `rounds child reset|start|stop c04`;
4. `rounds base build --recipe <name> --publish` (PT-29: the base carries the runner service), then
   `rounds slot define c04` (the runner channel). **Named exception to testing rule 6** ("first live use is on c04
   only with the other slots idle"; v5, review PT-01-4 S8 i): `base build` runs the builder domain `c00` on c01's
   mdev (4.12), so it is the first live guest other than c04. It is allowed only when stages 1–3 have passed on c04,
   c01 is idle and under custody (its domain shut off, not leased to any other job; the base job leases it, 4.12;
   v6, review PT-01-5 N5), c02 and c03 are idle, and the coordinator or the
   owner has confirmed this step on PT-29 before it starts. It stops on any Xid or uncertain guest state like every
   stage;
5. `rounds child reset c04` onto the new base, `rounds child start c04`, then `rounds child runner-check c04`, then
   `rounds child runner-check c04 --cycle`;
6. `rounds child runner-check c04 --package <artifact-key>` (install of one artifact; PT-11's live binding check).

Each stage is coordinator-scheduled and stops on any Xid or uncertain guest state (testing rule 6). The other slots
stay idle under custody until c04 has passed every stage; they do not return to the old tooling.

## 11. What changes for each role (summary for PT-44)

- **Worker or fixer.**
  1. `rounds work start <card>`
  2. Edit and `git add`.
  3. `rounds gate .`, then `rounds run . --tests ...` as needed.
  4. `rounds submit --title ...`
  5. `rounds work drop`

  The worker never opens a shell on Edi or a guest.
- **Reviewer.** `rounds result show/diff`, then `rounds review <ref> --verdict ... --findings ...`. A review may use a
  work clone of the ref (`rounds work start <card> --ref <ref>`).
- **Coordinator.** `rounds queue`, `rounds merge`, slot quarantine release and custody, host-admission resume, base
  build and publish, `self install`, `self deploy-host` and `gc --apply`.
- **Publisher.** `nvos` commands (PT-41).
- **Owner.** Risk overrides and publish approval.

## 12. Migration ledger, `tools/rounds/migration.toml` (PT-03)

This section describes the file merged on main in `26ec255bb` (PT-03). Where this note and the file disagree, the
file wins and this note is amended. Owner changes are made by ledger follow-up patches, never by restating them here.

### 12.1 Schema

The file starts with three comment lines, then a `[ledger]` table, then two arrays of tables.

```toml
# Script paths are repository-relative. Helper paths record workspace-relative origins or absolute deployed paths on Edi.
# Preserved locations are absolute paths to content-addressed workspace copies.
# An empty callers array means no invocation, import or process instruction was identified.

[ledger]
schema = 1
generated_from = "26ef745c664d16789f0046940d837f0737f2fe8e"   # the commit whose `git ls-files` gave the script rows

[[script]]                             # one per tracked .py/.ps1/.sh/.cmd file
path = "windrivers2/tools/vgpu_rounds.py"   # repository path
kind = "py"                                 # py | ps1 | sh | cmd; must equal the file extension
lines = 1637                                # count of "\n" bytes in the file at generated_from
purpose = "..."
callers = ["doc:windrivers2/PLAN6.md", "import:windrivers2/tests/test_vgpu_rounds.py", "make:test"]
dest_kind = "tool-command"                  # tool-command | c-test | collector | guest-runner | nvos | obsolete
dest_detail = "..."
owner_card = "PT-18"                        # ^PT-[0-9]{2}$
status = "open"                             # open | ported | verified | removed
reason = "..."                              # present iff dest_kind = "obsolete"; non-empty
evidence = "..."                            # present iff status is verified or removed; non-empty

[[untracked_helper]]                   # helpers outside Git that past rounds relied on
path = "tmp/runs/F264r3/20261203T053130Z/scripts/env.sh"   # workspace-relative (tmp/...) or absolute Edi path (/usr/...)
kind = "sh"                                 # py | ps1 | sh | cmd | mk
lines = 17
purpose = "..."
callers = ["script:tmp/runs/F264r3/20261203T053130Z/scripts/checks.sh"]
dest_kind = "tool-command"
dest_detail = "..."
owner_card = "PT-07"
status = "open"
sha256 = "6d7bbca3ad01080f60fdbe203bec23f3b3af053e21ac43d0b7f31dbf9331c0d9"   # always set, 64 hex
preserved = "/root/.t3/worktrees/vgpu-drivers/tmp/migration-helpers/<sha256>/<basename>"   # always set, absolute
reason = "..."                              # same rule as [[script]]
evidence = "..."                            # same rule as [[script]]
```

- **Key order** within a row is as shown. `reason` and `evidence` appear only where required. No other key exists
  (there is no `note`).
- **Helper `kind`.** For a file without an extension (the `windres` wrapper) `kind` is the interpreter of its `#!`
  line (`sh` for bash or sh). Otherwise it equals the extension.
- **Preserved copies.** Every helper, including the two Edi helpers, has `sha256` and an absolute `preserved` path
  under `W/tmp/migration-helpers/<sha256>/<basename>`. The copy's SHA-256 equals `sha256`. For the Edi helpers
  (`/usr/local/libexec/vgpu-c04/run_broker.py`, `trusted_install.py`) the copy comes from an archive, and PT-18
  compares it with the deployed bytes and updates both keys (10.1). `tmp/migration-helpers/` is outside the tool's
  directories and `gc` (3.1).
- **Callers.** Each entry is exactly one of these forms. The merged file uses the first four.
  - `make:<target>`: a rule in `windrivers2/Makefile` or `windrivers2/mk/**`. The target is the rule name as written
    (for example `make:wddm-package`, `make:$(BUILD)/%-version.rc`); never a special target starting with `.`
    (`.PHONY` and the like; 12.3 item 8);
  - `script:<path>`: run by another script as a subprocess (repository path, or workspace path for a helper);
  - `import:<path>`: imported as a module, or dot-sourced (repository path, or absolute Edi path);
  - `doc:<path>`: named in a document (repository path) as an instruction;
  - `brief:<workspace path>`: named in a brief under `tmp/`;
  - `test:<path>`: exercised by a test file.
  - An empty array means no caller was identified (file comment line 3).
- **Destinations.**

| `dest_kind` | Meaning |
|---|---|
| `tool-command` | Becomes a `rounds` command, a build step inside `rounds build` (generators, packaging, version stamping), a gate builtin, or Rust tests of a tool module. |
| `c-test` | Becomes a C test (PT-37..PT-39). Source extractors whose output a C test compiles today also go here: the replacement is the C test that compiles the unmodified sources against the fake WDK. |
| `collector` | Becomes a collector module (PT-35), including readback oracles that judge a guest capture. |
| `guest-runner` | Becomes a runner op, or a test manifest plus runner calls (PT-19, PT-36). |
| `nvos` | Moves to `tools/nvos` (PT-40, PT-41). |
| `obsolete` | Deleted at cutover without replacement; `reason` is required. |

### 12.2 Content and owners on main

- **Script rows.** One `[[script]]` row per file in `git ls-files '*.py' '*.ps1' '*.sh' '*.cmd'` at `generated_from`:
  139 rows (108 `py`, 25 `ps1`, 4 `sh`, 2 `cmd`). One row was `obsolete` at PT-03
  (`windrivers2/tools/decode_vgpu_plugin_dispatch.py`).
- **Helper rows.** 22 `[[untracked_helper]]` rows (9 `py`, 7 `sh`, 3 `ps1`, 2 `cmd`, 1 `mk`; `kind` values), on main
  since the PT-03 ledger follow-up `429788bd9` (v6), which added the `gencat.sh` row.
- **Sort order.** Rows in each table are sorted by `path` in byte order.
- **Owners as merged** (PT-03-3, then the follow-up `429788bd9`, v6), for the rows this note relies on:
  - `gen_windows_version.py` and `check_wddm_version.py` → PT-06; `check_wddm_media.py` → PT-09;
  - all five source extractors (`extract_stop_callbacks.py`, `extract_present_callbacks.py`, `extract_c6_*.py`) →
    PT-38, `dest_kind = "c-test"`. PT-37's proof suite is a Python suite without an extractor;
  - `vgpu_rounds.py`, `vgpu_c04_broker.py`, `w11_guest.py`, `run_broker.py`, `trusted_install.py` → PT-18;
  - helpers: `env.sh`, `extra.mk` (`dest_detail` "obsolete input: switch registration now in
    windrivers2/mk/trial-switches.mk; no toolchain input (DESIGN 4.4)"), `windres` (`WINRC`, 8.5) and `gencat.sh`
    (`rounds-core::catgen`, multicall `osvgpu-catgen`, 4.4; caller `make:wddm-package`) → PT-07; `package.sh` →
    PT-09; `headroom.py` (Edi admission snapshot, 8.6) and `resources.sh` → PT-22; `observe-domain.py` and `soak.py` → PT-30; `controller.py`, `session.py`,
    `session-armC.py` → PT-21; `install.ps1`, `health.ps1` → PT-19; `replay.sh` → PT-12; `qualify.sh` → PT-17;
    `job1.cmd`, `job2.cmd`, `reader.ps1`, `run.py` → PT-35.
- **Generator rows (v7.2, 4.18).** `gen_vulkan_unsupported.py`, `gen_vulkan_catalog_sweep.py`,
  `extract_gl_fragment.py` and `record_vulkan_argv.py` (v7.2 r2) stay `tool-command` → PT-39 (`rounds-core::gen`,
  multicall `osvgpu-gen`; generators `vulkan-unsupported`, `vulkan-catalog-sweep`, `gl-fragment`,
  `vulkan-icd-argv`). PT-39's ledger follow-up changes
  `gen_wsi_profile_table.py` to `dest_kind = "obsolete"` with `reason = "no caller; filter of a registry sweep whose
  generator is not in the tree; its output windrivers2/tests/vulkan_unsupported_commands.inc is maintained as
  source"` and `dest_detail` to match (`callers = []`, so 12.3 item 9 holds).
- **Pending ledger follow-up** (v6; the others merged in `429788bd9`): a `run_forced.py` helper row, owned by PT-18,
  added when PT-18 captures the deployed Edi copy.
- **Status moves forward only:** `open → ported → verified → removed`. An `obsolete` row goes `open → verified`, when
  its reason has been reviewed, then `removed`.
  - `ported` means the replacement is merged.
  - `verified` means its proof is accepted. `evidence` names a queue ref, a job ID or a case-list path.
  - `removed` is set by PT-43.

### 12.3 Checks (`rounds migration check`; gate suite `migration-ledger`)

The **structural check** fails on any of these:

1. A missing `[ledger]` table, `ledger.schema` other than 1, or `ledger.generated_from` that is not a commit in the
   mirror.
2. A tracked script at `generated_from` without a `[[script]]` row, or a row whose path is not tracked at
   `generated_from`.
3. A `[[script]]` row whose file no longer exists in the checked tree while its status is below `removed`.
4. Duplicate paths, in either table, or rows not sorted by `path` in byte order.
5. An unknown key (anywhere, including at top level and in `[ledger]`), a missing required key, or an unknown enum
   value (`kind`, `dest_kind`, `status`, caller prefix, `owner_card` pattern). Keys out of **order** fail too (v6,
   PT-03-7 review): within `[ledger]` (`schema`, `generated_from`) and within every row, the sequence of keys as
   written in the file must be the 12.1 order (with `reason` and `evidence` in their places when present). A row
   with the right set of keys in another order fails; the check compares sequences, not sets.
6. `kind` that does not match the extension, or `lines` that does not match the file at `generated_from` (script
   rows).
7. A missing `reason` where `dest_kind = "obsolete"`, or a `reason` elsewhere; a missing `evidence` where the status
   is `verified` or `removed`, or an `evidence` elsewhere.
8. A `make:<target>` caller that does not resolve to a rule defined in `windrivers2/Makefile` or
   `windrivers2/mk/**`. Resolution is an exact text match against the rule targets as written, without variable
   expansion. Special targets (names that start with `.`, such as `.PHONY`, `.SUFFIXES` or `.DEFAULT`) are not rules
   for this purpose: a `make:.PHONY` caller, or a caller naming any target that starts with `.`, fails the check
   even though `.PHONY:` appears as a rule target in the Makefile (v6, PT-03-7 review).
9. An `obsolete` row with any `make:`, `import:` or `script:` caller. Something still runs it, so it is not obsolete.
10. A helper row whose `sha256` is not 64 lowercase hex, whose `preserved` is not the absolute path
    `W/tmp/migration-helpers/<sha256>/<basename of path>`, or whose preserved file is missing or has another digest.
11. A helper `path` that is neither workspace-relative under `tmp/` nor absolute.

The **cutover check** (`--cutover`, PT-43) also fails on any row in either table whose status is not `verified` or
`removed`, and on any Edi helper whose `sha256` has not been confirmed against the deployed bytes (its `evidence`
names PT-18's recording).

## 13. Migration and cutover plan

The new tool is built and tested beside the old scripts. Old scripts are not edited; the exceptions are PT-04, PT-39's `OSVGPU_GEN ?=` line and its five generator recipe
lines (4.18, v7.2), PT-23-2's additive `WINAR ?=` line (`Makefile:120`), the
side-by-side C tests in PT-37..PT-39, and the Makefile lines named in this note (8.5 `WINRC`). Offline, the old
patch handoff (brief-common rule 8) stays the way changes reach `main` until the coordinator switches merging to
`rounds merge`. On Edi there is no coexistence: from the first live use (wave 3) the new tool has exclusive custody
(10.2), and the old route does no live work. The cutover is one change (PT-43) followed by the process documents
(PT-44).

| Wave | Cards | Exit criterion |
|---|---|---|
| 0 Contract | PT-01, PT-02, PT-03, PT-04 | This note accepted; the workspace builds; ledger complete with owners; Makefile split. |
| 1 Offline core | PT-15 first (job runtime, 13.1); PT-05, PT-37 in parallel with it; then PT-06, PT-07, PT-08, PT-12, PT-09, PT-10, PT-13, PT-16, PT-17 as their dependencies land | Build, gate, work, submit, review and merge run offline and are proven against recorded old behaviour. PT-08's scheduled entry is declared and runs once `serve` exists (PT-22). |
| 2 Guest core and binding (offline tests first) | PT-18, PT-19, PT-20, PT-23, PT-11, PT-14 | Replay tests pass; the reviewer accepts the offline tests before first live use. |
| 3 First live use | PT-18, PT-29, PT-19 (and PT-11's live check) on c04 | Preconditions 1–2 of 10.2 met and recorded; then the one sequence of 10.2: read-only, `custody take`, lifecycle, `base build` with the runner (the named c00-on-c01 exception, confirmed by the coordinator or owner) and `slot define` with the channel (PT-29), `child runner-check` (9.7), install. Coordinator-scheduled. Stops on any Xid or uncertain guest state (testing rule 6). The other slots stay idle under custody (c01 lends its mdev to the builder). |
| 4 Run loop | PT-21, PT-22, PT-34, PT-25..PT-28, PT-30, PT-31, PT-33 | Reproduce the #29 (trial 2913), #265 and #386 verdicts. `serve` runs the scheduler (PT-22). |
| 5 Ports | PT-24, PT-35, PT-36, PT-38, PT-39, PT-40, PT-41, PT-32 | Ledger rows `verified`; nvos dry run byte-identical. |
| 6 Rehearsal | PT-42 | All drills pass and the owner accepts the report. |
| 7 Cutover | PT-43, then PT-44 | Single change; `git ls-files` shows no scripts; gate and one native run pass; `migration check --cutover` passes; old `tmp/lanes` and `tmp/qualification-queue` archived or removed with owner review. |

- **PT-11 and PT-14 are in wave 2.** Neither depends on PT-21. PT-11 delivers the binding block, the comparison
  and the writer rule of 6.3; PT-21 calls the binding check during `run`. PT-14 delivers the risk map, the
  classifier, `review override` and the refusal check as the function `rounds-core::risk::check_run_allowed(tree)`
  with its tests; PT-21 calls it in `rounds run` before queueing. The end-to-end refusal is part of PT-21's tests.
- **PT-29 is in wave 3** (v4). The runner stages need a base that carries the runner and slot domains that carry the
  channel, and both come from PT-29. Its dependencies (PT-18, PT-19) are in wave 2. Its offline part (recipe,
  domain XML diff against PT-18's, `base_recorded`) is accepted before the live order of 10.2 starts.
- **`c-tests` gate entry (N9).** PT-37's design names its source directory and the make target that prints
  `rounds-ctest` lines (6.4). Whichever of PT-12 and PT-37 lands second adds the `c-tests` entry to `gate.toml`.
- **PT-34** stays in wave 4 (it depends on PT-21). Its `result show/diff/verify` on gate and build results may land
  earlier as a separate patch.
- **Rehearsal (PT-42).** `submit`, `merge` and the rest are exercised against a rehearsal workspace only, never
  `W/src` or `origin`: `rounds --root W/tmp/rehearsal/<name>` (3.1, 4.0), where a root other than the binary's own
  root forces `push_remote = ""` and `--no-post`. The old-vs-new timed comparison uses the old route's times
  recorded in last round's evidence. The old route is not run live beside the new tool; a fresh old-route timing on a
  live slot would need an owner decision and would run strictly sequentially, never concurrently.
- **Dispatch from wave 3.** From custody, the AGENTS.md native lanes G01–G04 do no live work on Edi. Native work is
  `rounds run`; problems found are fixed in the tool (coordinator wording in `card-consistency-3.md`).

### 13.1 Job runtime (PT-15)

PT-09, PT-12 and every later job command build on one runtime. PT-15 delivers it first, in `rounds-core`, with
tests that create, kill (`SIGKILL` at each step boundary and mid-step) and recover jobs of the `#[cfg(test)]`-only job
kind `test` (section 2):

- job creation and finish (3.3), including the `rounds.result/1` envelope writer (6.1);
- the ledger and its appends (3.2, 8.1), atomic files and directory publish (8.1), the locks of 8.2;
- recovery rules (a)–(d) of 8.3, including the orphan-process kill of (b) (group identity, `spawning` marker, zombies),
  and the hook mechanism of (f) with a test hook;
- the pending result envelope as the job intent's `spec` (3.2) and the finish order of 3.3;
- the `work drop` document and the non-job error documents for exits 4 and 6 (4.0, 4.2);
- the output path guard (8.5, last paragraph), and the Wine end-of-job `wineserver -k` (8.3 b);
- aiswarm admission (8.6, aiswarm part) and the disk monitor (8.7);
- the caller identity and role check (4.0, 5.2) and `audit.jsonl`.

PT-15's own work clones (4.2) are its first user. PT-22 extends the runtime with the queue, the scheduler, `serve`
and Edi admission; PT-33 with `gc` and `--report`; PT-16/PT-17 with recovery rule (e).

## 14. How each card's "Done when" maps to this contract

| Card | Contract sections |
|---|---|
| PT-01 | This note; `card-consistency-7.md` in the queue |
| PT-02 | 1 (all), D1 |
| PT-03 | 12 |
| PT-04 | 6.4 suites `make-test`, `wddm-check` and `test-umd` unchanged; 6.9 make targets; the fragment layout `windrivers2/mk/**` is PT-04's own |
| PT-05 | 6.6, 4.3 `--profile` |
| PT-06 | 2.3 (v6: `n` ≤ 65534, clock-regression rule with infra event `clock-behind-registry`), 2.1 build identity fields, 8.5 `SOURCE_DATE_EPOCH` |
| PT-07 | 1.3 verify, 3.1 `toolchain/` and `cache/cc/`, 4.4 (manifest kinds `file`/`system`/`link`/`host`, `shader-compiler/` layout, `pthread-query` multicall, required content, all-ELF library closure, Wine wrapper chain, build view with the bound `rounds` binary, root masks and the argument limit, completeness proof with Wine in the view, exact identity with the unrestricted build and its six mutants made through `view_args` (v6 adds (f)), `verify` of root extras, host packages, Wine base, the `osvgpu-catgen` multicall with the derived `-G`/`-T` before and after the `gencat.sh` port, the `osvgpu-sign` multicall with `-time`, the rule-6 comparison set with the same relative `BUILD` on both sides; v7: `-G` from `rounds-cat-guid v2` with the `-o` basename), 8.5 (`PATH`, kit values with `BUILD=../../build` (v7), `OSVGPU_COMPILER_STAGE_ARGS`, `WINEPREFIX` copy, `WINRC`, `CCACHE_*` with `CLANGXX --sysroot=/usr`, `OSVGPU_CATGEN`, `OSVGPU_SIGN`), 8.3 a `toolchain-partial`, D8; v7.2: import takes the `toolchain` lock (`LOCK_NB`) while still holding `scheduler`, refused (2) with `refused: toolchain lock held (another import or gc)` if held, never `mirror` (4.4 "Import lock", 8.2; PT-07-3), the 8.5 rows `ROUNDS_DRIVER_TOOLCHAIN` (not read by `osvgpu-gen`), `CCACHE_CONFIGPATH`, `CCACHE_TEMPDIR`, `PYTHONDONTWRITEBYTECODE`; the `osvgpu-catgen`/`osvgpu-sign` multicalls record argv and cwd in `logs/multicall.jsonl` (6.2); the `osvgpu-gen` link in `<scratch>/bin` (4.4, 4.18) |
| PT-08 | 4.3 `--verify-repro` (same identity, exact bytes for every role, the same relative `BUILD=../../build` in two scratch paths, v7), 6.2 repro rule (v6: no normalisation, `unsigned_sha256` diagnostic only) and its two mutants, 6.1 `repro` block, 4.16 `[[schedule]]`; v7.2: the CodeView mask for symbol-enabled profiles (6.2: masked unsigned images, per-side re-make of signed SYS, catalogue, `SHA256SUMS` and ISO from `logs/multicall.jsonl`, PDB recorded only, `repro.outcome`, the three mask mutants) |
| PT-09 | 2.1 (key and build identity), 3.1 `artifacts/`, 4.3 (two make invocations, distinct programs, the ISO step with its fixed times and `genisoimage` argv; the golden argv asserts the explicit `OSVGPU_CATGEN` and `OSVGPU_SIGN`; v7: it asserts `BUILD=../../build` and goals `../../build/<program>`, ISO inputs are copies never hard links, `program` subdirectory paths), 6.1 `build` block, 6.2; uses the job runtime (13.1); v7.2: the golden argv asserts `OSVGPU_GEN` (4.18; whichever of PT-09 and PT-39 lands second adds it); 8.2 lock order: `mirror` work before `artifact-<key>`, which nests only `versions` and `ledger`, released before the end steps; v7.2 r3 (N6): admission, including the heavy-step check before the compile, under `scheduler` before `artifact-<key>`, never waiting for `scheduler` while holding it; re-check published after taking it |
| PT-10 | 4.3 `--compare` (v6: compare build with the base key's identity, never an artifact; v7: the gated set, `differs[].gated`, and the three tests named there), 6.1 `compare` block, 6.8 `gated` and `default-unchanged` (v7: only `gated: true` entries fail), gate block `default_unchanged` (v7 entry shape); v7.2: `differs[].masked` under 6.2's mask, never failing `default-unchanged`; v7.2 r3 (N7): a reused base side keeps `masked: false` entries (no unsigned SYS, no `multicall.jsonl`); the mask applies only to a base side built in the same job |
| PT-11 | 6.3 (block, comparison, writer rule), 9.4 `hash`/`driver_files`; live: 9.7 `install` case |
| PT-12 | 4.5 (`needs` detection), 4.15 and 12.3 `rounds migration check` as the `migration-ledger` suite (v6: key order, special targets; PT-03 is Done), 6.8 `default-unchanged` run as a gate check, 6.4 (`make-test` isolation, the `c-tests` suite entry, its `SUITES`/`SUITE` summing and three-part case IDs, rule in 13), 6.1 gate and `self` blocks, 4.16 `self install`, 8.5 tool-suite `PATH`; uses the job runtime (13.1) and the toolchain (PT-07); v7.2: suites `generated` and `gen-parity` (6.4) and `OSVGPU_GEN` for every make suite (8.5) |
| PT-13 | 6.8, gate block `fails_on_base`/`mutants` |
| PT-14 | 6.7, 4.7 `override`, `check_run_allowed` (13); PT-21 wires it into 4.9 |
| PT-15 | 3.1 `mirror/`, `work/`; 4.0 error document (exits 4, 6); 4.2 (`work drop` document); the job runtime 13.1 (2 `test` kind, 3.2 ledger and pending envelope, 3.3 five-step finish order with the full `done:<status>` `job.json` and `spawning` marker (v6: groups stopped first, idempotent step 2, Wine stop at step 3, result read back from `logs/job.json`, the two ledger sequences), 6.1 envelope, 8.1–8.3 a–d with evidence-ordered dead-job classification (v6: case 5 result first, case 1 literal, unparseable `job.json` is 70, `job.lock` never created by recovery, `mirror` only in rule e; v7: `ENOENT` read with the ledger, creation under `scheduler`, `work start` reservation under `scheduler` (4.2); v7.1: `admitted` without `created` is case 5, one `removed` per entry (3.3), case 1 stops a Wine retry step, reservation lock `work-<card>-<n>` with `scheduler` released before the clone, `work drop` holds `ledger` only per append), marker-proven leader-absent kill, `ledger` lock per append, group identity, zombies and `wineserver -k`, 8.3 f hook registry, 8.5 guard, 8.6 aiswarm one-shot, 8.7); v7.2: 8.3 a holds `toolchain` (`LOCK_NB`) across its `toolchain-partial` entries and skips them while it is held, and skips an `artifact-partial` while its `artifact-<key>` is held; v7.2 r3 (F7): all `toolchain-partial` entries of a pass handled together after the other rule (a) entries; 8.6 heavy-step admission for a build before `artifact-<key>` (N6) |
| PT-16 | 4.6, 4.7, 6.5, 3.2 `queue-refs/` (lifecycle state plus `reviews`/`native_jobs`), 8.3 e (submit) |
| PT-17 | 4.8 (precondition `gated` + accepted review; `merging` at step 4; gate failure keeps `gated`), 8.3 e (merge), D3 |
| PT-18 | 10.1 (locks, cancellation), 10.2 (custody check/take with idempotence, c00 leftovers, trigger check; foreign-change check; v7: owner approval of evidence preservation before closing a round with retained children), 9.6 guest recordings, 9.8 (v7: wrappers `systemd-run`, `chown`, `sha256sum`, `nice`, `ionice`, `depth`, the `systemd-run` swtpm argv, the owner-approved recorder install path; v7.2: `signal`/`cancelled` line fields, the reaper `rounds record-reaper` and its cancellation guarantee, tests and mutants, `raise_self`; guest header `helpers` and `transport_adapter`; digest-backed payloads; 9.6 transport adapter), 3.4 (evidence path), 4.11, 4.12, 8.6 Edi; 8.3 f hook `host-step`; v7.2 r3: reaper started without `ROUNDS_RECORD_TOKEN` (N3), group kills only with a token-carrying member found via `/proc/<pid>/stat` field 5, no signal 0 (N4), line field `call` and the duplicate check, test (e) (N5), `SIGPIPE` exception and `EPIPE` forwarding (F5), the recorder rewrites payloads at record time into `payloads/` beside the log (F8), recorder mode defined (nit 3), daemon effects outside the guarantee (nit 5), fourth mutant |
| PT-19 | 9 (all of 9.1–9.7: framing with the stream byte and direction rule, messages, `hello` with the fixed `schema`, `boot_id`, `upload_streams` and the drain in every outcome, ops including the LUID join (9.4.7; v7: `STATUS_BUFFER_TOO_SMALL` retry) and the console screenshot helper (9.4.8), the interactive worker and session-local job objects (9.4.1, v7; v7.1: the worker exits when `PeekNamedPipe` or a frame write reports its pipe closed, never opens the service process; 9.7 `exec-service-kill`; v7.2: registered from task XML, no `/tr`, offline length test), paths, `child runner-check`), 1.2 allowlist; live: 9.7 in wave 3; 8.3 f hook `runner-session` (with PT-21) |
| PT-20 | 6.9 (v6: several manifests per program, duplicate-invocation refusal, coverage by any manifest; v7: `steps` in the duplicate tuple, `run:<name>` checks, `risk` ≥ profile, `program` subpaths, regex dialect validated with `regex-syntax`, the inventory groups 1–3 and dispositions), 1.4 `regex-syntax`; v7.2: the validator switches to `verdict::compile` when PT-23-3 vendors `regex` |
| PT-21 | 4.9, 6.1 `run`, 8.4, 6.9 `run:<name>` prerequisite (v7); calls PT-11's binding check and PT-14's `check_run_allowed`; v7.2: calls PT-23-3's `rounds-core::verdict::judge` (6.9), never reimplements the verdict |
| PT-22 | 4.10, 4.16 `serve`, 8.6 (scheduler, Edi), 3.2 `queue/`, `slots/`; extends 13.1; 8.3 f hook `slot-lease` |
| PT-23 | PT-23-2 (merged): the probe side of 6.9 (`EXIT <code>` last, `--reference <kind>`, `ROUNDS_OUT_DIR`, `ROUNDS_REFERENCE_DIR`). PT-23-3 (v7.2): the tool-side verdict `rounds-core::verdict::judge` (6.9 rules 1–4, line splitting, `regex::bytes`, 1.4 `regex`; 6.1 `exit_line_ok`, `judged`, `unmatched_patterns`) with offline tests on recorded stdout; `verdict::compile` shared with the `manifests` validator (6.9, v7.2) |
| PT-24 | 6.9 |
| PT-25 | 2 snapshot key, 3.4 snapshots, 6.1 `snapshot`, 4.9 `--cold` |
| PT-26 | 2.2, 6.9 reference pass, 3.1 `artifacts/references/` |
| PT-27 | 4.11 boot retries, infra events `boot-retry`, `first-boot-failed` |
| PT-28 | 4.9 `--batch`, 6.1 `batch` |
| PT-29 | 4.12, 3.4 channel (D5) and `slot define` (4.11), 6.3 `base_recorded`; wave 3 (13), including the named c00-on-c01 exception of 10.2 step 4 |
| PT-30 | 8.8, 4.11 quarantine, 6.1 `quarantine`, 10.1 `journal follow`; 8.3 f hook `xid` |
| PT-31 | 9.4.4 `osvgpu-ringlog.exe` provider, 6.1 `ring_log`; v7.2: may make the PDB and its GUID deterministic, then removes 6.2's CodeView mask by contract change |
| PT-32 | 5.2, 5.3, 4.16 `serve` credentials/`mcp`; D2, D4 |
| PT-33 | 4.14 (D7, D7-E1, `gc-daily`), `gc --report`; extends 13.1; v7.2: toolchain removal only under the `toolchain` lock (4.14 "Toolchain removal": `LOCK_NB` around the batch, released before the mirror maintenance); v7.2 r3: a toolchain imported by a job whose `caller.card` is not Done is kept (4.14 item 8, F6) |
| PT-34 | 6.1, 7, 4.13, 5.1 `[board]` |
| PT-35 | 6.9 `collectors`, 6.1 `collectors`, 12 |
| PT-36 | 6.9, 9.4 `exec` interactive, `screenshot`, `trace` |
| PT-37 | 6.4 `rounds-ctest`, the `test-c` target with `C_HOST_TEST_CASES` and `SUITES <n>`, one `SUITE` line per binary, case IDs `c-tests::<suite>::<case>`; the `c-tests` entry rule (13). PT-37 designs the fake WDK header set itself and submits the design with its first patch for architect review; there is no separate note |
| PT-38 | 6.4 `case-compare`, case IDs and `windrivers2/tests/host/case-map.toml` for script-style Python suites; the v6 direction rule (`agree`/`c-stricter`/`c-weaker`, owner decision D13; v7: `survived-both` and the gate block's `case_compare.mutants`); v7.2: `[[c_only]]` infrastructure suites in `case-map.toml` (6.4) |
| PT-39 | 12 destinations, 6.4; v7.2: 4.18 (`rounds-core::gen`, `rounds gen`, multicall `osvgpu-gen`, the generator table with `gl-fragment` and `vulkan-icd-argv`, canonical bytes, the comparable legacy message, the five Makefile recipe lines, the `BUILD_RECIPE` rule, fixtures, determinism, mutants, ledger moves), 1.4 `roxmltree` 0.20.0 vendored, 6.4 builtins `generated`/`gen-parity`, 12.2 (`gen_wsi_profile_table.py` obsolete); v7.2 r3: `gl-fragment` escapes every code point outside `0x20..0x7E` (N1); the generator lead-in names the other recipe scripts and their owners (N2) |
| PT-40 | 1.1 `nvos` crate, 4.17 |
| PT-41 | 4.17, 5.2 publisher rows; the NVOS interface contract is PT-41's own addendum to this note |
| PT-42 | 13 (rehearsal root, recorded old-route times), 8.3 drills, 10.2 foreign-change drill |
| PT-43 | 12.3 `--cutover`, 6.4 `script-ban`; v7.2: 4.18 deletes the `python3` branches, the `$(if …)`, the two `tools/*.py` prerequisites of `$(VULKAN_CATALOG_TABLE)` and the `tools/extract_gl_fragment.py` prerequisite of `$(BUILD)/production_gl_fragment.h` |
| PT-44 | 5.2, 11, 3.1 shared cache deviation, 10.2 (AGENTS.md lane rules replaced) |

## 15. Decisions

### 15.1 Decided (2026-12-03)

- **D1. Rust toolchain.** A project-local toolchain is installed at `W/tmp/toolchain/rust-1.100.0/`:
  - `RUSTUP_HOME=.../rustup`, toolchain 1.100.0 minimal plus rustfmt and clippy;
  - `rust-std` for `x86_64-unknown-linux-gnu`, `-linux-musl` and `x86_64-pc-windows-gnu`;
  - `MANIFEST` covers 300 files; the `MANIFEST.sha256` digest is
    `33755cbf7411d8bbff756191f472ef94f7a2370593623e53262aa7e44eb4fb13`.

  Read-only is enforced by manifest verification (1.3), because root ignores file modes. The musl output is static PIE,
  checked with `readelf -d` (1.2). The driver toolchain manifest (PT-07) also covers the system compilers that run
  (4.4).
- **D2. Agent interface.** Agents reach the tool through the MCP server `rounds mcp`, which forwards to `serve`. The
  same operations remain available as CLI commands (4.16, 5.3).
- **D3. Push.** `rounds merge` pushes `main` to GitHub `origin` automatically after committing (4.8 step 5).
- **D4. Edi install and access.**
  - The binary is at `/usr/local/libexec/rounds/`.
  - A dedicated SSH key with a forced command is used (3.4).
  - `/run/rounds/` was also approved, but it is not needed: the runner socket path is generated by libvirt (3.4).
- **D5. Slot domain change.** The runner virtio-serial channel `org.osvgpu.runner.0` goes on the existing
  `virtio-serial` controller of slot and builder domains, with no new PCI function, and ships with the PT-29 base
  (3.4).
- **D6. Change declarations stay in the tree.** `changes/<card>/` (`change.toml` and mutant patches) stays in Git after
  merge as the record (6.8).
- **D7. Retention by reference, not by age.**
  - **At job end.** Everything a finished job does not need (scratch, build trees, Wine prefixes, clones, copies) is
    removed at once.
  - **While referenced.** `tmp/runs/<job>/` (result and evidence), artifacts, references and snapshots are kept while a
    non-Done card or an open job references them (4.14).
  - **When a card is Done.** `gc --apply` removes the card's run directories, artifacts and snapshots, unless another
    non-Done card still references them.
  - **How `gc` learns Done.** It reads the board at `gc` time and records `card-done` in the ledger.
  - **Permanent record.** The card's posted result comment and attached `result.json`.
  - **Never removed:** `versions.jsonl`, the ledgers, the review and queue-ref records.

- **D7-E1. Compare base (owner, 2026-12-03).** The artifacts and build results of the mirror's current `main` tree,
  per profile, are kept while that tree is `main`, and replaced when `main` moves (4.14). This is a named exception
  to D7.
- **D8. Compiler cache and host tools (owner, 2026-12-03).** `ccache` 4.14.3 and GNU make 4.4.1 are installed
  globally on aiswarm. The compiler cache is in PT-07, under `tmp/cache/cc/<driver toolchain digest>/` (8.5). The
  toolchain manifest records the host programs and data files it depends on, with digests and version lines (4.4).
  Owner policy: host tools the tool needs are installed globally; 4.4 lists the packages. `genisoimage` 1.1.11 is
  installed (owner, 2026-12-03), so every 4.4 package is present.
- **D9. Exclusive custody, no coexistence (owner, 2026-12-03).** The old route does not run alongside the new tool.
  From the first live use the tool has exclusive custody of `c01`..`c04` and `c00`; the old tooling does no live
  work until PT-43, and its files stay in Git as reference (10.2). Old-route trial-number rule C-1 and coexistence
  rule C-2 are withdrawn; the version registry still starts at 20000 (2.3).
- **`libc` and `unsafe` (owner and reviewer, 2026-12-03).** `libc` is approved; `unsafe` only in
  `rounds-runner/src/win32.rs` and `rounds-core/src/sys_unix.rs`, the latter limited to `statvfs` and `kill`, with
  `kill_group` refusing `pgid <= 1` and `process_group(0)` instead of `setsid` (1.4).

- **D10. Toolchain completeness and runtime DLLs (architect, v4, after review PT-01-3 B1).** Driver builds run in a
  `bwrap` view that shows only manifest entries (4.4), proven by a restricted-versus-unrestricted identity build. The
  package ships the trial-proven `libwinpthread-1.dll` and `libgcc_s_seh-1.dll` from the toolchain's
  `shader-compiler/`, the first through the `pthread-query` multicall, so the default package matches the old route.
- **D11. Runner protocol details (architect, v4, PT-19 contract requests 1–5).** 9.2 adds the `stream` byte to data
  frames; `boot_id` comes from a volatile registry key; `power` is shutdown only; live checks are
  `rounds child runner-check` (9.7); no archived recording is canonical, so guest recordings come from PT-18's
  session (9.6).
- **D12. Build identity and exact byte identity (architect, v6, review PT-01-5 R1).** Every version-stamped or
  time-stamped byte comes from one `versions.jsonl` line (2.1 "Build identity"): catalogue `-G`/`-T` through the
  `osvgpu-catgen` multicall, `-time` through the `osvgpu-sign` multicall, Joliet-only ISO with fixed times. No
  Makefile change. `--verify-repro`, the completeness proof and `--compare` compare exact bytes, with no
  normalisation; `--compare` builds the candidate under the base key's identity.

- **D13. C tests never weaker than Python on mutants (owner decision 2026-12-03).** A mutant the C suite catches and
  the Python suite misses is accepted and listed in the `case-compare` result and the handoff; a mutant the Python
  suite catches and the C suite misses fails the comparison (6.4 "Direction").

### 15.2 Open

None.

## Changelog

- 2026-12-03, v1: first contract (PT-01, card #443).
- 2026-12-03, v2: revised after review PT-01-1 (findings 1–30, C1–C6) and the owner decisions D1–D7.
  - **Layout and build.**
    - The workspace root moves to `tools/`.
    - The remap is to `/tools`, and the complete per-target flags are passed in `CARGO_ENCODED_RUSTFLAGS`.
    - Added `--help`/`--version`; a bare command exits 64.
    - Added the error and pending output documents.
    - Added the crate `libc`, with `unsafe` in `sys_unix.rs`.
    - The musl check is `static-pie linked` with no `NEEDED`.
    - The runner uses in-box tools, and the allowlist adds USER32/GDI32.
    - The installed configuration is under `tmp/tool/<id>/config/`.
  - **Keys and versions.**
    - The gate key uses the tool ID and the Rust toolchain; `GATE_RECIPE` is removed.
    - `SOURCE_DATE_EPOCH` comes from the version registry.
    - The version registry evidence is corrected (max `2026.11.27.19431`), with coexistence rule C-1, forced install
      and permanent retention.
  - **Merge.** It requires an accepted review and compares diffs with `patch-id --verbatim`.
  - **Profiles and tests.** The profile switch allowlist and tool-owned variables are defined, as are the test verdict
    and the reference pass.
  - **Recovery, limits and safety.**
    - Recovery rules (a)–(e); queued jobs are outside `tmp/jobs`.
    - Per-command timeouts.
    - An unattributed Xid and host instability stop host admission.
    - Admission adds recently admitted jobs and the Edi capacity check.
    - The disk monitor.
    - Custody and coexistence with the old Edi tool (10.2).
    - The host input root `/mnt/support`.
  - **Serve and waves.** `serve` is split across PT-22, PT-08, PT-30, PT-34 and PT-32. PT-11, PT-14 and PT-34 move to
    wave 4.
  - **Retention.** Retention by reference (D7), mirror `gc`, and WIP ref retention.
  - **Ledger.** §12 matches the delivered `migration.toml`: `dest_kind`/`dest_detail`, an `[[untracked_helper]]` table
    with digest and preserved copy, a header, canonical callers, the `make:` and obsolete checks, and `--cutover`.
  - **Smaller items.** The test-program build rule, the `nvos catalog` work clone, the balloon device, autologon, the
    `trace` op, the role matrix rows, the slot regex `c01–c04`, and the `child` result block.
- 2026-12-03, v3: revised after review PT-01-2 (B1–B9, N1–N15) and owner decisions D7-E1, D8, D9.
  - **Custody (B1, D9).** Coexistence removed. 10.2 is exclusive custody: preconditions, `custody take` with a hard
    check, `custody show`, `host custody check`, the foreign-change check, and the first-live-use order. 3.4 records
    custody and the new tool's child as Edi ledger entries; per-slot `flock` on `slot.json`; no `.admission/`.
    Rules C-1 and C-2 withdrawn.
  - **Ledger (B2).** 12 matches main's `migration.toml` (`[ledger]` table, absolute `preserved` under
    `tmp/migration-helpers/`, owners as merged, no `note`); pending follow-ups listed; special make targets ignored.
  - **Retention (B3, N12).** D7-E1 replaces the main-tree reference; the `base` result reference is dropped; driver
    toolchains of kept artifacts are kept; `gc-daily` schedule entry.
  - **Install (B4).** Installer exits 0/3/1/2 mapped; `published_name` from `pnputil /enum-drivers`; infra event
    `install-error`.
  - **Queue refs (B5).** Lifecycle states only; `reviews` and `native_jobs` are fields; merge needs `gated` plus an
    accepted latest review.
  - **Recovery (B6).** Steps record `{pgid, pid, starttime}`; recovery kills orphaned groups before touching
    `scratch/`; `rounds host` cancels on stdin EOF; infra event `orphan-killed`.
  - **Job runtime (B7).** Owned by PT-15 (13.1), including the result envelope; PT-09 and PT-12 depend on it; PT-12
    depends on PT-07; PT-11 and PT-14 move to wave 2.
  - **Toolchain (B8, D8).** `extra.mk` and the `windres` wrapper are out; `WINRC` carries the windres arguments
    (Makefile:518 uses `firstword`); full-copy private Wine prefix from an imported `wine-base/` without Mono and
    Gecko; ccache settings; host package list; GNU make ≥ 4.4; `gencat.sh` port as multicall `osvgpu-catgen`.
  - **Smaller (N1–N15).** `sys_unix.rs` limited to `statvfs`/`kill`; config `rustflags` are fallbacks; `exit_code`
    in non-job output objects; missing timeout rows; ledger `spec`/`keep`/`bytes` fields, kinds `mirror`/`cache`,
    no `tmpfile`; job kind `self`; flat installed config layout; PT-05 switch passing and separate package
    invocation; `needs` detection; runner `exec` env merge, `W:` and test venue; PT-37 designs the fake WDK; rehearsal
    root; deployed-copy digest and `run_forced.py`; rustup transient directories; `make-test` deny stubs; publisher
    and `mcp` nits.
- 2026-12-03, v4: revised after review PT-01-3 (B1, N1–N9) and PT-19-1's contract requests 1–5.
  - **Toolchain (B1).** 4.4 rewritten from a measured `wddm-trial-package` build: manifest kinds `file`, `system`,
    `link`, `host`; the `shader-compiler/` layout with digests and sources (compiler `5a9323ed…` after #280);
    trial-proven runtime DLLs with the `pthread-query` multicall (D10); every program, directory root and data file
    the build reads, including the Vulkan headers, `vk.xml`, the mingw copyright files, OpenSSL configuration, `cc`
    and `ld`; required content; the `bwrap` build view; the completeness proof with an unrestricted identity build and
    four mutants; host packages (all installed). 8.5: `PATH` with `<scratch>/bin` and the tool-suite `cc`/`ld`, kit
    variable values, `OSVGPU_COMPILER_STAGE_ARGS`.
  - **Waves (N1).** PT-29 moves to wave 3; the first-live-use order adds `base build`, `slot define` and
    `child runner-check` (9.7, 10.2, 13); live checks are `rounds` commands; the dangling "13.2" is gone.
  - **Runner (PT-19 requests).** 9 rewritten: data-frame `stream` byte (14-byte header, `MAX_DATA_PAYLOAD`), end
    frames, sequence rules, protocol errors; JSON envelope with `schema`, both `hello` forms, version mismatch, events;
    volatile-registry `boot_id`; per-op streams and results, registry types, dumps, Verifier, desktop, `ringlog`
    provider hook, `cleanup`; shutdown-only `power`; service reconnection and stop; paths and lifetimes; recordings
    and offline conformance vectors.
  - **Job runtime (PT-15-1 requests 1–4).** `rounds.work-drop/1`; error documents for non-job exits 4 and 6 with
    `detail`; the job intent's `spec` is the pending result envelope, and the result is written after logs and
    scratch for normal and recovered jobs; process-group identity after the leader exits, a pre-spawn `spawning`
    line with the `ROUNDS_STEP` marker, zombie-only groups count as empty; recovery rule (f): `job.json.resources`,
    the hook registry and its order (`runner-session`, `host-step`, `xid`, `slot-lease`).
  - **Smaller (N2–N9).** `self install` owned by PT-12; `genisoimage` installed; owner tags of 8.5–8.7 are PT-15; the
    `#[cfg(test)]` job kind `test`; recovery scans `pgrp` and runs `wineserver -k`; ledger kind `toolchain-partial`;
    `.verified.json` in 3.1; queue-ref `merging` set at merge step 4 and gate failure keeps `gated`; c00 leftovers
    named; idempotent `custody take`; trigger check; host evidence path `evidence/jobs/<job-id>/`; `c-tests` entry
    rule.
- 2026-12-03, v5: revised after review PT-01-4 (R1–R2, S1–S9, N1–N8), PT-19-2's three §9 questions and PT-37-1's
  contract requests 1–4.
  - **Job runtime (R1, S6, S7, N7).** 3.3 ends a job in five steps, with `job.json` rewritten as `done:<status>`
    carrying every end field before any move; 8.3 b classifies a dead job by evidence (`result.json`, then
    `logs/job.json`, then `job.json` state, then the ledger `created` line), so a kill never rewrites a valid result;
    the leader-absent group kill needs a member with the step's `ROUNDS_STEP` marker, otherwise 70; recovery holds
    `scheduler` throughout and `ledger` only per append; kill tests re-execute the unit-test binary.
  - **Toolchain (R2, S1–S3, N1–N3).** The build view binds the running `rounds` binary, so the multicall links
    resolve; roots are directory binds with `--tmpfs` masks for the exclusions, and `verify` refuses extra files
    below roots; `bwrap`'s 9,000-argument limit (1,621 measured); the library closure covers every ELF file of the
    system part, computed by the tool (201 libraries measured, none unresolved); Debian's Wine wrapper chain
    (`sh`, `wine-stable`, `wine64-stable`, `wineserver-stable`, `wineboot`, `apploader`, `wine-prefix`), measured
    failing with the v4 list and passing with this one; the proof runs `wineboot` and `test-umd` in the view; mutants
    are made by editing the imported manifest for `view_args`, plus a fifth mutant (`wine-stable`); runtime DLL
    digests are staging inputs; the proof logs its final `shader-compiler/` layout.
  - **Runner (S4, S5, S9, N4–N6, PT-19-2).** `upload_streams(op, args)` fixes the upload streams from the request
    JSON alone, and the runner drains them before every response; the direction rule; `timeout_ms` joins the
    envelope checks; `schema` stays `rounds.runner/1` for every protocol version; events after the `power` response
    are logged only; the console screenshot is a helper started from the runner's own image in the console session,
    returning a deterministic stored-deflate PNG on stdout with a 64 MiB limit and fixed error mapping (9.4.8); the
    `adapters` LUID join goes through `GUID_DISPLAY_DEVICE_ARRIVAL` interfaces and `D3DKMTOpenAdapterFromDeviceName`,
    with `luid_error` instead of an op error (9.4.7); Microsoft references listed; the `exec-stdin` vector is defined.
  - **Live order (S8).** One first-live-use sequence with `custody take` as step 2; `base build` on c00 is a named
    exception to testing rule 6 with its conditions.
  - **C tests (PT-37-1 requests 1–4).** Target `test-c` with `C_HOST_TEST_CASES` and a `SUITES <n>` line; one
    `SUITE` line per binary, summed by the gate; case IDs `c-tests::<suite>::<case>`; script-style Python suites are
    one case mapped through `windrivers2/tests/host/case-map.toml`.
- 2026-12-03, v6: revised after review PT-01-5 (R1–R3, N1–N6), PT-07's byte-identity and Clang findings (#449),
  PT-06-1's and PT-20-1's contract questions and review PT-15-2's v5 conformance list.
  - **Byte identity (R1, D12).** 2.1 defines the build identity; 4.4 adds the deterministic catalogue (`-G` from
    SHA-256 of `rounds-cat-guid v1\n<WDDM_DRIVER_VER>\n`, `-T` from `SOURCE_DATE_EPOCH`) in the `osvgpu-catgen`
    multicall before and after the port, and the `osvgpu-sign` multicall adding `-time`; no Makefile change; the
    rule-6 comparison set for hand comparisons; proof step 2 refers to the 6.2 rule, plus mutant (f). 4.3 adds the
    ISO step (`genisoimage -J -joliet-long -creation-date`, fixed times, no Rock Ridge; measured), exact
    `--verify-repro`, and `--compare` under the base key's identity with its two tests. 6.2 drops the signature
    normalisation (`unsigned_sha256` is diagnostic); 6.1 `repro`/`compare` entries name both digests. 6.8
    `default-unchanged` uses it. Measurements in `tmp/runs/PT-01/r6-20261203T1615Z/logs/`.
  - **Versions (PT-06-1).** `n` ≤ 65534 (Microsoft: each field less than 65535); clock-regression rule with infra
    event `clock-behind-registry`.
  - **Job runtime (R2, N6, PT-15-2 A4–A6 and conformance items 2–4, 6).** Case 5 writes `result.json` first, then
    removes the directory, then appends `failed`; case 1 is literal and closes a never-started job with `failed`;
    two allowed ledger sequences; end step 2 idempotent; still-running groups stopped before end step 1; Wine stop
    at end step 3 never skipped; `result.json` read back from `logs/job.json`; an unparseable `job.json` is 70;
    recovery never creates `job.lock`; `mirror` only inside rule (e).
  - **Build environment (PT-07 #449).** `CLANGXX=ccache clang++ --sysroot=/usr`; `OSVGPU_SIGN` is tool-owned.
  - **Tests.** 6.4 `case-compare` direction rule (owner decision 2026-12-03, D13). 6.9: the example is
    PT-20-1's real `d3d11-bgra-vertex` manifest; several manifests per program with a duplicate-invocation rule.
  - **Ledger (PT-03 follow-up `429788bd9`, PT-03-7 review).** 12.2 matches main: 22 helpers (7 `sh`, with the
    `gencat.sh` row), owners `check_wddm_version.py` → PT-06, `check_wddm_media.py` → PT-09, `headroom.py` → PT-22,
    `windres` → PT-07; the pending list keeps only `run_forced.py` (PT-18). 12.3 rejects special make targets such as
    `.PHONY` as `make:` callers and checks key order, not only key sets. 4.4: the Makefile's default
    `OSVGPU_CATGEN` path does not exist, so the tool always passes `OSVGPU_CATGEN` explicitly.
  - **Nits (N1–N5).** Correct all-ELF-only library examples and counts (447 ELF, 212 links); 9.4.7 retry of
    `D3DKMTEnumAdapters2`; 9.4.8 `DestroyEnvironmentBlock`, `CloseHandle`, DPI `ERROR_ACCESS_DENIED`; host grace
    after the last upload end frame; c01 "not leased to any other job".
- 2026-12-03, v7: revised after review PT-01-6 (R1–R5, N1–N5), PT-07's build-path finding (#449 13:56Z), PT-15-3's
  lock scope, PT-20-1's review (findings 1, 6, 9), PT-18-1's recording plan and review PT-19-3 (items 7–8).
  - **Byte identity (R1).** 8.5 `BUILD=../../build` relative to `<scratch>/src/windrivers2`; test goals
    `../../build/<program>`; `--verify-repro`, `--compare` and the rule-6 hand comparison use the same spelling
    (PT-07 evidence `tmp/runs/PT-07/r1-20261203T1540Z/logs/relative-driver-output-repro.txt`).
  - **Recovery (R2).** `job.lock` `ENOENT` is read with the ledger: with `created`, skip; without, cases 1/5. 3.3
    creation runs under `scheduler`. 4.2 `work start` holds `scheduler` from `intent` to `created` (lock order `scheduler`, `mirror`,
    `src-main`).
  - **Gate (R3, R4).** The `--compare` gated set excludes roles `test` and `iso`; `differs` entries carry `gated`;
    `default_unchanged.differs` uses that shape; `case_compare.mutants` with outcome
    `agree|c-stricter|c-weaker|survived-both`.
  - **Tests (R5, PT-20-1).** 6.9 `run:<name>` prerequisite step; `steps` in the duplicate-invocation tuple; `risk` ≥
    profile; `program` subpaths; regex dialect and line splitting; the "every native test" scope (groups 1–3). 1.4
    approves `regex-syntax` 0.8 and `regex` 1.x.
  - **Nits.** ISO inputs are copies, never hard links (N1); catalogue GUID text `rounds-cat-guid v2` adds the `-o`
    basename (N2); `STATUS_BUFFER_TOO_SMALL` named for the adapter retry (N4).
  - **Edi recording (PT-18-1).** 9.8 wrappers `systemd-run`, `chown`, `sha256sum`, `nice`, `ionice`; `depth` for
    nested calls; the `systemd-run` argv records the absolute `swtpm`; recorder install path needs owner approval.
    10.2: closing a round with retained children needs the owner's approval of evidence preservation.
  - **Runner (PT-19-3 items 7–8).** 9.4.1 interactive worker (`--interactive-worker`, `CREATE_NO_WINDOW`, private
    pipe); job objects never cross a session: the worker owns a kill-on-close job in the console session, and the
    service terminates the worker.
- 2026-12-03, v7.1: text-only follow-up to review PT-01-7 (accepted with required follow-up text) and PT-37-2's
  runner self-test question: 3.3 and 8.3 b cases 4–5 end a job killed between 3.3 steps 4 and 5 `intent, failed`
  (F1); 8.2 global lock order `scheduler`, `mirror`, `src-main`, with 4.8 step 4 and 8.3 e following it (F2);
  9.4.1 the interactive worker detects service death through its pipe (`PeekNamedPipe`), never by opening the
  service process, and 9.7 adds `exec-service-kill` (F3); 10.2 the r0010 approval also precedes recording commands
  that reset, start, remove or close retained children (F4); 6.4 `test_ctest_*` runner self-test suites are C-only
  and must pass, with no expected-failure suites; nits N2 (recorder search list, `O_APPEND` lines), N3 (conditional
  `removed`) and N5 (wording, `CREATE_UNICODE_ENVIRONMENT`). From review PT-15-3: a `job.json` in state `admitted`
  without `created` is case 5 (finding 1); 3.3 one `removed` per entry (finding 3); `work start` reservation lock
  `work-<card>-<n>`, `scheduler` no longer held across the clone (finding 4); `work drop` holds `ledger` only per
  append (finding 6); case 1 stops a Wine retry step (finding 7). No other change.
- 2026-12-03, v7.2: amendment PT-01-9, revision 2 PT-01-10 (review PT-01-9 R1–R7, F1–F4, nits). **Generators
  (PT-39, #481):** new 4.18 `rounds gen` and the `osvgpu-gen` multicall in `rounds-core::gen`, the generator table
  (`vulkan-unsupported` checked-in; `vulkan-catalog-sweep`, `gl-fragment`, `vulkan-icd-argv` build), canonical output
  bytes, the comparable legacy message, the side-by-side recipes of five Makefile targets with `OSVGPU_GEN` (8.5),
  the `osvgpu-gen` link for every make job and in both multicall lists, gate builtins `generated` and `gen-parity`
  (6.4), the `BUILD_RECIPE` rule for whichever of PT-09/PT-39 lands second, parity proof and ledger moves, PT-43's
  prerequisite removal; `gen_wsi_profile_table.py` becomes obsolete (12.2); 1.4 approves `roxmltree` 0.20.0; roles
  (5.2), the 120 s timeout (8.4), Makefile line numbers at `0baec4d00`. **Locks (PT-07-1r finding 3, #449; PT-06-2
  finding 4):** `toolchain import` takes the new `toolchain` lock (`LOCK_NB`) while holding `scheduler`, not
  `mirror`; recovery holds it across its `toolchain-partial` entries and tests `artifact-<key>` before removing an
  `artifact-partial`; `gc` holds it only around toolchain removal; the global order is `serve`, `scheduler`,
  `slot-<slot>`, `work-<card>-<n>`, `mirror`, `src-main`, `artifact-<key>`, `versions`, `toolchain`, `ledger` (4.4,
  4.14, 8.2, 8.3 a). 8.5 lists `ROUNDS_DRIVER_TOOLCHAIN`, `CCACHE_CONFIGPATH`, `CCACHE_TEMPDIR`,
  `PYTHONDONTWRITEBYTECODE` (PT-07-1r N1). **Repro (PT-08-1):** symbol-enabled profiles mask exactly the CodeView
  `RSDS` GUID of the unsigned SYS; signed SYS, catalogue, `SHA256SUMS` and ISO are re-made per side from
  `logs/multicall.jsonl`; the PDB is recorded only; `repro.outcome` `masked-codeview`, `masked` entries (6.1, 6.2,
  6.8); PT-31 may remove the mask. **Verdict (PT-23-2 findings 2–3, PT-20-3):** PT-23-3 owns
  `rounds-core::verdict::judge` and `compile`, which the `manifests` validator shares; `[[c_only]]` infrastructure
  suites in `case-map.toml`. **Recorder (PT-18-2):** `signal` and `cancelled` fixture fields, the reaper and its
  cancellation guarantee with `kill` and process groups only (`raise_self` added to `sys_unix.rs`), guest header
  `helpers` and `transport_adapter`, the recording-session-only transport adapter, digest-backed payloads (9.6, 9.8,
  1.4). **Runner (PT-19-5):** 9.7 `exec-service-kill` registers its task from XML, no `/tr`. 4.1 row 1 covers non-job
  checks. 13 and 14 updated.
- 2026-12-03, v7.2 revision 3: PT-01-12 (review PT-01-10 N1–N7, F5–F8, nits 1–6): `gl-fragment` escapes outside
  `0x20..0x7E` (4.18); generator lead-in names the other recipe scripts and owners (4.18); 9.8 reaper without the
  token, group kills only with a token-carrying member (`/proc/<pid>/stat` field 5, no signal 0 in 1.4), line field
  `call` with the duplicate check, `SIGPIPE`/`EPIPE` rules, recorder-time payload rewrite, recorder mode, daemon
  effects; 8.2/8.6 build admission before `artifact-<key>`; 6.2 mask only on scratch-built sides; 4.14 item 8 keeps
  a toolchain imported for a non-Done card; 8.3 a `toolchain-partial` batch last; `Makefile:478`; 14 rows.
