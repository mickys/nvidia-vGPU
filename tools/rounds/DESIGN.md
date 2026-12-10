# `rounds`: design note and command contract (PT-01, card #443)

Status: contract v7.4 revision 11, 2026-12-04, draft for review (v7.4 amends v7.3 revision 11 in section 16 for PT-29-1, PT-27-1,
PT-33-2, the review PT-01-22 gap and the deferred N2 and N5, the PT-12-3 review items a–f, PT-10-2, PT-11-1, PT-18-6, PT-09-2,
PT-07-8, PT-35-1 and PT-23-6; revision 2 after review PT-01-23 and PT-12-4; revision 3 after review PT-01-24 (A1–A3,
S1–S7, nits 1–8), the PT-34-1 review questions D1–D9 and the PT-22-1 review questions D1–D11; revision 4 after review
PT-01-25 (B1–B4, S1–S5, nits 1–7), PT-38-10 F1/F5, PT-34-2 (lock `post-<job-id>`, ancestry) and PT-12-5 (F12, F14); revision 5 after review PT-01-26 (B1, B2,
S1–S3, nits 1–6), PT-09-4 review F1 and PT-07-10 review N3; revision 6 after review PT-01-27 (S1, S2, nits 1–7); revision 7 after review PT-01-28 (nits 1–4), PT-09-5 review F1/F2 and PT-15-9's questions; revision 8 after review PT-01-29 (S1, nits 1–5); revision 9 after review PT-01-30 (nits 1–4) and PT-34-4 review F4; revision 10 after review PT-01-31 (S1, S2, nits 1–4) and the PT-01-32 ruling (job-end lock order, gc keep rules, queue `artifact_keys`, PT-33-4 nits), revised after review PT-01-33 (B1, B2, S1, nits 1–6) and again after review PT-01-34 (F1, F2, nits 1–4); revision 11 after review PT-01-35 (S1, N1–N4); v7.3 amends v7.2 for PT-40-1, PT-12-1, PT-15 and the PT-20-4 review, revision 2
after the coordinator answers of 23:05Z and review PT-15-4 note 3, revision 3 after review PT-01-13 and the contract items of PT-31-2, PT-39-1, PT-34-1 and PT-22-1, revision 4 after review PT-15-5 (findings 1, 3, 4, 5), revision 5 for the coordinator decision on 15.2 O3 and the contract questions of PT-13-1 and PT-16-1, revision 6 after review PT-01-16 and the coordinator decisions on PT-12-2, PT-09-1, PT-08-2, PT-23-4 and PT-07-5, revision 7 after review PT-01-17 (R1–R4, N1–N7) and the contract questions of PT-10-1 and PT-09-1 (review finding 4), revision 8 after review PT-01-18 (F1, F2, N1–N5) and the PT-06-3 (F1) and PT-18-4 (F4) review questions, revision 9 after review PT-01-19 (F1–F4, N1–N4), review PT-08-3 nit 4 and the PT-33-1 contract questions, revision 10 after review PT-01-20 (F1–F3, N1–N5), revision 11 after review PT-01-21 (F1, F2, N1, N3, N4); v7.2 amends v7.1 for PT-39's generators, PT-07-1r review finding 3, PT-08-1,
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
[workspace.lints.cargo]
unused_workspace_dependencies = "deny"   # v7.4 r1 (PT-23-6); manifest warnings also fail `tool-lint` (16.8)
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
    (`regex-automata`, `aho-corasick`, `memchr`): the test-manifest patterns (6.9) are validated and matched with
    the same `regex::bytes` builder (`verdict::compile`; `regex` parses them with its own `regex-syntax`), so
    validation and verdict share one dialect; a hand-written engine would be a
    second, untested dialect. **`regex-syntax` is allowed only as a transitive dependency of `regex`** (v7.3
    revision 6, review PT-23-4 finding 2): since PT-23-4 (`cfdf400e1`) the validator and the judge share
    `verdict::compile`, which uses `regex` alone, so no member depends on `regex-syntax` directly and it is not
    declared in `[workspace.dependencies]` (a declaration without a direct user makes cargo warn
    `unused workspace dependency`, against "warnings are errors"). `regex` is declared there with default features.
    `Cargo.lock` holds one `regex-syntax`, the one `regex` uses, vendored with it. A member that needs
    `regex-syntax` directly again needs a changelog line here first. PT-23's follow-up removes the
    `regex-syntax` line from `tools/Cargo.toml` (no `Cargo.lock` change; measured by the PT-23-4 review). `#![forbid(unsafe_code)]` holds in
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
- **Scope of a key (v7.4 r1, PT-09-2).** A key identifies the bytes of a build within one site root `W` only. The
  toolchain's absolute path `W/tmp/toolchain/<digest>/` is a build input (two package metadata files embed it), so a
  same-digest toolchain at another path may give different package bytes; comparisons always use the canonical
  path (16.8).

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
- **Allocation failures (v7.3 revision 8, PT-06-3 review F1).** Two failures are distinct, and nothing else is
  classified as either of them. Other allocation failures keep their own mapping: an exhausted counter is refused
  (2, below), a host clock outside the registry's date range and a record that cannot be serialized are `infra` (4),
  and an I/O error on the append is `internal` (70), as main and PT-06-4 do (v7.3 revision 9, review PT-01-19 N1).
  The two:
  - **Registry corruption** is `infra` (4): `versions.jsonl` that the registry reader rejects (main's `Registry::read`:
    a complete line that is not valid JSON or lacks a field; an invalid date, key, tree or profile; a date earlier
    than the line before; `seq` not consecutive from 1; an `n` that does not continue its date's counter from
    `N0` or exceeds 65534; a duplicate key). An incomplete last line (no newline) is not corruption: it is ignored
    and truncated before the next append, as main does. Nothing is appended.
  - **A key already registered with a different `tree` or `profile`** is `internal` (70), a broken invariant: the
    registry reads cleanly, but the key (2.1), which is derived from the tree and the profile, names a line with
    another tree or profile. This is a tool bug or a key collision, never a refusal (2) and never `infra` (4).
    Nothing is appended, and the error names the key and both pairs. Main (`4385e9f46`) still returns this case as
    `InvalidData`, which maps to `infra`; queued PT-06-4 gives it its own error, which maps to 70.

  Tests (PT-06): a corrupt registry gives exit 4; a key registered under another tree, and one under another
  profile, each give exit 70 and leave `versions.jsonl` unchanged. Mutant: the mismatch mapped to `infra` (4).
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
  nvos-inputs/<digest>/           NVOS catalogue input snapshot, verified by MANIFEST (PT-40, 4.17; v7.3, PT-40-1)
  nvos-inputs/<digest>.partial.<id>/  its import staging (ledger kind `nvos-inputs-partial`), renamed when complete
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
| `ledger.jsonl` | Append-only record of every directory and ref the tool creates or removes under `tmp/`. Events (`op`): `intent`, `created`, `removing`, `removed`, `failed`, `card-done`. Fields: `seq` (int), `ts`, `op`, `kind`, `id`, then `path` or `ref`, then the optional `spec` (object, on `intent` of kind `job`: the **pending result envelope**, below), `keep` (bool, on `failed`: true means recovery leaves the path for the coordinator, 8.3 a), `detail` (object, on a `failed` of kind `job` with `keep = true` only: the failed Wine stop of 8.3 b, `{reason: "wine-stop", cause, digest, processes, message, retries}`; v7.3 revision 4, PT-15-5 review F1; `retries` (int: 0 on recovery's line, `n` on the line of the `n`-th failed `rounds recover --retry`, 4.16) since v7.3 revision 5), `bytes` (int, on `created` and `removed`, for `gc --report`), `card` (int, on `card-done`) and `boundary` (int, on `card-done`; v7.3 revision 10, review PT-01-20 F1). A `card-done` line (v7.3 revision 9, PT-33-1 question 2) is `{seq, ts, op: "card-done", kind: "card", id: "<card number in decimal>", card: <same number>, boundary: <int>}` with `ts` the `read_utc` of the board read that saw the card Done (4.14); `boundary` is the highest ledger `seq` that `gc --apply` had read before it started that board read (4.14); and no `path` or `ref`; `kind` `card` occurs on no other op. `kind` is one of `card`, `job`, `run`, `artifact`, `artifact-partial`, `toolchain-partial`, `reference`, `work`, `wip-ref`, `queue-ref`, `tool`, `toolchain`, `mirror`, `cache`, and (v7.3, PT-40-1) `nvos-inputs`, `nvos-inputs-partial` (4.17). Temporary files are not ledgered (8.1). `gc` acts only on paths and refs named here. | every command, under lock `ledger` |
| (definition) | **Pending result envelope** (v4, PT-15 request 2). The `spec` of a job `intent`, and the content of `state/queue/<job-id>.json`, is a `rounds.result/1` object (6.1) holding every envelope field known at admission or submission: `schema`, `kind`, `job_id`, `created_utc`, `tool`, `caller`, `request` (the parsed argv), `inputs` and `admission` (null while queued), plus `priority` and `submitter` for queued jobs. The fields fixed at the end (`status`, `exit_code`, `summary`, `started_utc`, `finished_utc`, `timings`, `infra_events`, `evidence`, `binding`, the kind block) are absent. Recovery writes a result by adding them, so a pre-start result needs nothing else. | `run`, `queue`, `serve`, every job command |
| `versions.jsonl` | Version registry (2.3). Never removed. | `build` |
| `queue/<job-id>.json` | One file per waiting job (4.9): the pending result envelope (above) plus `queued_utc` and (v7.3 revision 3, PT-22-1) `wait: {first_utc, last_utc, count: int, last_reason} \| null`, the durable admission-wait record (8.6), and (v7.4 r3, 16.11 D4) `queue_seq: int`, the FIFO tie-break (optional to readers, v7.4 r4, 16.10 D1: a queue file without it sorts before every file with it within its priority, by `queued_utc`, then `job_id`). Removed at admission. | `run`, `queue`, `serve` |
| `recent-admissions.json` | (v7.4 r3, 16.11 D7) `{schema:"rounds.recent/1", entries: [{job_id, step, at_utc, cpus, mem_gib}]}`: the shared 8.6 `recent` list, rewritten atomically (8.1) under `scheduler` at each admission and heavy-step admission, dropping entries older than `admitted_grace_s` or whose job is no longer live. Not ledgered. Missing = empty. | `rounds-core::admission` (PT-15), used by PT-22 |
| `slots/<slot>.json` | Slot record (keys fixed v7.3 revision 3, PT-22-1): `{schema:"rounds.slot/1", slot, state: "free\|leased\|needs-reset\|quarantined", lease_job: str\|null, leased_utc: str\|null, base_id: str\|null, last_driver_key: str\|null, edi_fingerprint: str\|null (10.2), quarantine: {reason, at_utc, job_id, xid: int\|null, released_utc: str\|null, released_by: str\|null, release_reason: str\|null} \| null, updated_utc}`. A pinned slot is `request.slot` in the pending envelope (`--slot`, 4.9). | scheduler |
| `custody.json` | `rounds.custody/1`: `{schema, taken_utc, agent, reason, edi_seq, slots: [..], builder: "c00"}`, written once by `custody take` (10.2). Guest commands are refused (2) while it is absent. | `custody take` |
| `host.json` | Host-wide state: `admission` (`open`, `stopped`), the stop record (8.8), and (v7.4 r3, 16.11 D4) `queue_seq_next: int`, the next FIFO sequence number (when `host.json` or the field is missing: 1 + the largest `queue_seq` in `state/queue/`, or 1 when none has one; v7.4 r4) | scheduler |
| `gate/<cache-key>.json` | Pointer to a gate pass: `{tree, key_text, job_id, status}`. Only `pass` entries are written, after the job's `result.json` is published (v7.4 r4, 16.12 F12); no lock (4.5). | `gate` |
| `reviews/<tree-id>/<n>.json` | Review records (6.5) | `review` |
| `queue-refs/<card>/<n>.json` | `rounds.queue-ref/1`: `{schema, ref, card, n, commit, tree, base_commit, submitter, state, state_reason (nullable), gate_job, reviews: [review_id,...], native_jobs: [job_id,...], merge_job (nullable)}`. `state` is the lifecycle only: `submitting`, `gated`, `merging`, `merged`, `returned`, `withdrawn` (4.6–4.8). Reviews and native runs are separate fields and never change `state`, except a `changes` verdict (→ `returned`). | `submit`, `review`, `run`, `merge` |
| `overrides/<tree-id>.json` | Owner risk override record (PT-14) | `review override` |
| `merge/<merge-job-id>.json` | Merge intent record (4.8, 8.3 e) | `merge` |
| `cards/<card>.json` | Last read board state of a card: `{card, column, read_utc}` (4.14) | `gc --apply` (v7.3 revision 10, review PT-01-20 F3), `result post` |
| `posts/<job-id>.json` | `rounds.post/1` post record (4.13, v7.3 revision 3, PT-34-1): the state of each board call of `result post`, for a retry without duplicates. Not ledgered and never removed (under 1 KiB each, like `audit.jsonl` lines). | `result post`, `serve` |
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
job.json          the pending result envelope, the state machine (8.3), `resources` (8.3 f) and `artifact_keys`
                  ([key], written at creation step 4 and never changed; absent when creation has not resolved the
                  keys, 16.3; v7.4 r2, r10), rewritten atomically
steps.jsonl       one line per step start and end, appended and fsynced. A start line for a step that runs a local
                  process carries {pgid, pid, starttime}: starttime is field 22 of /proc/<pid>/stat, read right
                  after spawn (8.3 b). The end line of the `wineserver -k` step also carries `exit_code` (int, or
                  null for a signal; v7.3 revision 4, 8.3 b "Wine stop"). Before the spawn, a `spawning` line
                  {step, marker} is appended and fsynced;
                  the child gets ROUNDS_STEP=<marker> (= <job-id>:<step index>) in its environment, which its
                  descendants inherit. The Wine stop of end step 3 (8.3 b) has the step name
                  `wineserver -k` at a job end and in recovery, and `wine-stop-retry` in `rounds recover --retry`
                  (4.16); both carry `exit_code` on their end line. Its lines go to the job's **current journal**:
                  tmp/runs/<job-id>/logs/steps.jsonl when it exists and tmp/runs/<job-id>/result.json does not
                  (end step 2 has moved the journal: a normal end, recovery cases 2–4), otherwise
                  tmp/jobs/<job-id>/steps.jsonl (case 1: the published run is never changed). This is main's
                  `stop_wine` behaviour (`job.rs:576`, `:1487`; v7.3 revision 6, review PT-01-16 F1).
                  The stop after a build (4.3 "Wine stop after a build") or after a gate Wine suite (6.4)
                  has the step name `wineserver -k` too (v7.3 revision 10, review PT-01-20 N1).
                  A host step also carries {edi_slot_lock: true|false} (10.1).
                  Note lines (v7.4 r7, review PT-01-28 nit 1): every line has {step, op, ts}; `op` is
                  `spawning`, `start` or `end`, or one of two note ops that neither open nor close a step:
                  `admission`, {step: <heavy step name>, op: "admission", ts: <admission.checked_utc>,
                  admission: <the 6.1 admission object of that check>}, one per admitted heavy step (8.6;
                  PT-09-5's form), and `retry`, {step: "end-1-scheduler", op: "retry", ts}, one per timed-out
                  30 s `scheduler` attempt of end step 1 (PT-15-9's form). Every rule that reads steps from
                  the journal (8.3 b case 4 step 1, the `tool-recovered` step, a new step's "previous step
                  ended" check, 16.11 D1's `queue list` `step`; v7.4 r8, review PT-01-29 nit 4) skips note
                  lines.
scratch/          TMPDIR=TMP=TEMP=scratch/tmp and WINEPREFIX=scratch/wine: the job's only Wine TMPDIR and
                  prefix (8.5), shared by every build side and gate suite of the job; CARGO_HOME,
                  CARGO_TARGET_DIR, build dirs, clones; logs/multicall.jsonl of a build (6.2, v7.2).
                  Build sides (v7.3 revision 8, review PT-01-18 F1; scoped in revision 9, review PT-01-19
                  F2): a plain rounds build and the first build of --verify-repro use scratch/ itself; the
                  second build of --verify-repro uses scratch/verify/; in a --compare job and in a gate job's
                  default-unchanged every build is a compare side, scratch/compare/base/ (a base key built in
                  the job) or scratch/compare/candidate/ (the compare build), even when it is the job's first
                  or only build. A path that 4.3, 4.4 or 8.5 writes as <scratch>/... for a build (src/,
                  build/, stage/, bin/, home/, logs/, cargo-home/, cargo-target/, iso-root/, out.iso, and the
                  6.2 proof directory repro/) is <side>/... for a side. Only wine/ and tmp/ (WINEPREFIX,
                  TMPDIR=TMP=TEMP, CCACHE_TEMPDIR) and the view's bind (4.4) are always the job's scratch/; a
                  side never has a wine/ or tmp/ of its own. Compared profiles run one at a time: once a
                  profile's file lists, logs (7.1) and any 6.2 proof result are recorded, the tool removes
                  scratch/compare/base/ and scratch/compare/candidate/ (those exact paths) before the next
                  profile's build.
                  scratch/repro/ is only the 6.2 item 5 proof directory of the first side, never a build side.
                  The builds of one job run one after another, with the 8.3 b Wine stop after each build
                  (a failed stop: 4.3 "Wine stop after a build").
                  Removed when the job ends, whatever its status.
```

At the end of the job (v5, review PT-01-4 R1), the tool first stops every step process group that is still running
(a timed-out or cancelled step; normally none), with the group rules of 8.3 b step 1, so nothing writes into the job
directory any more. Then it:

1. rewrites `job.json` atomically with state `done:<status>` and **every end field of the result document** (6.1:
   `status`, `summary`, timings, `infra_events`, `evidence`, the kind block), so that `job.json` alone is enough to
   write `result.json`. This step runs under `scheduler`, after a last check for the cancel marker
   `tmp/jobs/<job-id>/cancel`, which then sets the status (v7.4 r5, review PT-01-26 B2; 16.11 D5). The job waits
   for `scheduler` here, and in step 5, without the 30 s limit of 8.2: it keeps retrying the wait (v7.4 r6, review
   PT-01-27 S1; 16.11 D5), and in step 1 appends one `retry` note line per timed-out attempt (v7.4 r7);
2. moves `steps.jsonl`, then `job.json`, into `tmp/runs/<job-id>/logs/` (each a `rename` on the same file system);
   `logs/job.json` therefore exists only when step 1 is complete and `steps.jsonl` has moved. Step 2 is idempotent
   (v6, review PT-01-5 N6): a source that is already gone while its destination exists is skipped; a source that is
   gone with no destination is `internal` (70);
3. stops Wine if the job had a `scratch/wine` copy (a gate job too: its Wine suites share that one prefix
   and `TMPDIR`, 6.4; v7.3 revisions 6 and 7), and removes `scratch/`. The stop is the procedure "Wine stop"
   of 8.3 b (v7.3 revision 4, PT-15-5 review F1): it succeeds when no process carries the job's `WINEPREFIX` any
   more, and it runs `<toolchain>/bin/wineserver -k` only while such a process exists. The tool may also stop Wine
   earlier (for example after a Wine step), but this stop at step 3 is never skipped (v6, review PT-15-2 conformance
   item 3). If the stop fails, `scratch/` and `tmp/jobs/<job-id>/` stay, the process exits `internal` (70) and
   reports it in `status`; recovery then makes one more attempt (8.3 b);
4. writes `tmp/runs/<job-id>/result.json` (7.2) by **reading `logs/job.json` back from disk**, never from memory;
   if that file is missing or not in state `done:*`, the process exits `internal` (70), leaves `tmp/jobs/<job-id>/`
   in place and reports it in `status` (recovery then finds it, 8.3 b) (v6, review PT-15-2 conformance item 2);
5. waits for `scheduler` (no limit, as in step 1), holding only its own `slot-<slot>` locks, `job.lock` and, in a
   `serve` worker, `serve`. Under that one hold, in this order, it writes each leased slot's record (16.11 D9,
   D12), closes its `slot-<slot>` locks, removes `tmp/jobs/<job-id>/` (with the removal checks of 16.3 "Removals
   and mounts"), and then releases `scheduler` (v7.4 r10, review PT-01-33 B2: records, then locks, then removal).
   A slotless job does the removal only. The job takes this hold once. No end-5 action takes `scheduler` a second
   time: a second `flock` from the same process on a new open file description would wait for itself (v7.4 r10,
   PT-01-32 Q2). A job that recovery (8.3 b) or `rounds recover --retry` (4.16) ends runs step 5 inside that
   command's own `scheduler` hold, which the command keeps for its whole pass, and takes no hold of its own (review
   PT-01-33 nit 4).

**Finish error with leased slots (v7.4 r10, review PT-01-33 B1; PT-29-4; relaxed in r10 PT-01-35, review PT-01-34
F1).** A live job process whose finish fails after its slots were leased and before step 5 has written their records
(for example a result that cannot be encoded or published at step 1 or 4, or a failed Wine stop at step 3) still
writes those records under `scheduler`, in one hold. It never waits for `scheduler` while it holds it (a second
`flock` from the same process would wait for itself, 8.2): a failure inside step 1 or step 5 either writes the
records and closes the locks inside the hold it already has, or releases that hold first and then takes exactly one
new hold for that write. A failure outside any hold (step 2, 3 or 4) waits for `scheduler` (no limit, as in step 1)
and takes one hold. Either form is safe: until the write, the slot reads `leased`, its `lease_job` names a live job
(`job.lock` held) and `slot-<slot>` is still locked, so the scheduler does not lease it and recovery does not
release it (16.11 D8). Inside that hold, in this order, it writes each leased slot's record with `lease_job` cleared, closes
its `slot-<slot>` locks, and then releases `scheduler`. The record is `quarantined` (the 16.11 D9 object) when the
job's status is `quarantined`, and `needs-reset` otherwise (an error document, D9). `tmp/jobs/<job-id>/` stays for
recovery (8.3 b), and the process exits `internal` (70) as the failing step says. A failure inside step 5 after the
records were written (for example a removal refused by 16.3 "Removals and mounts") keeps the records as written and
closes the locks in the same hold. If a slot-record write itself fails (an I/O error on `state/slots/<slot>.json`),
the job writes the other slots' records, closes all its `slot-<slot>` locks, releases `scheduler` and exits
`internal` (70); that record stays `leased`, which the scheduler never leases (review PT-01-34 nit 3). Once the
process has exited, recovery releases it as 16.11 D8 says (v7.4 r11, review PT-01-35 S1, N2): recovery (8.3 b) first
publishes the job's `result.json` (cases 2 and 3 republish the status end step 1 recorded), and its released-slot
pass then writes the D9 state for that result's status: `quarantined` (the D9 object) for a `quarantined` result,
`needs-reset` otherwise. The slot of a job whose result is `quarantined` never becomes `needs-reset` this way. Until
`result.json` exists (for example while recovery of the job fails and is reported in `status`), the record stays
`leased`. So a slot record is left `leased` after its job only by a job process that dies (is killed) before step 5 or by a failed
slot-record write; recovery then releases it (16.11 D8: the `slot-lease` hook for a job that still held its
`slot-lease` resource, the released-slot pass otherwise). Test hooks on this path (test-only
names, the ones PT-15-11 uses): `queue-error-before-slot-write`, after the path holds `scheduler` (the hold it kept
or its new one) and before its first slot-record write; `queue-error-slot-unlocked`, after the lock close with
`scheduler` still held (16.9 r10 PT-15 row).

Each move and removal is ledgered. Recovery (8.3 b) classifies a dead job by which of these steps completed, so a
kill at any point never rewrites a valid `result.json`. Recovered jobs end through the same steps 1–5.

**Ledger sequences of a job entry (v6, review PT-15-2 A4).** A job's ledger entry ends in exactly one of three ways (the third since v7.3 revision 4):

- `intent, created, …, removing, removed`: the job started (`job.json` was written);
- `intent, failed`: the job never started (8.3 b case 5, or case 1 for a job without `created`). This includes a
  job killed between steps 4 and 5 above: a `job.json` in state `admitted` with no `created` line counts as no
  `job.json` (case 5), and its result carries `tool-recovered` with detail `before-start` (v7.1, reviews PT-01-7 F1
  and PT-15-3 finding 1). The removal of such a directory is covered by the open `intent` (8.3 a) and gets no
  `removing`/`removed` lines.
- `intent, created, …, failed` with `keep = true` and a `detail` (v7.3 revision 4, PT-15-5 review F1): the job
  started, and recovery could not stop its Wine (8.3 b "Wine stop"). `scratch/` and `tmp/jobs/<job-id>/` stay, a
  missing `result.json` is not written (one written before, 8.3 b case 1, stays as it is), and `status` lists the
  entry until the coordinator releases it with `rounds recover --retry <job-id>` (4.16; v7.3 revision 5, coordinator
  decision on 15.2 O3). Recovery never acts on such a job again. Each failed retry appends one more such `failed`
  line (with `retries` counted up); a successful retry appends `removing, removed`, so the entry then ends
  `intent, created, …, failed, [failed, …,] removing, removed`. Such an entry, ending in `removing` without `removed`
  after a kill, is finished by rule (a) of 8.3 like any other.

**One `removed` per entry (v7.1, review PT-15-3 finding 3).** Whoever removes a job directory (the owner's end step
5 or recovery) appends `removed` only if, under the same `ledger` acquisition, the entry's latest line is still
`removing`; otherwise it appends nothing. A removal that finds the path already gone counts as done. No entry
therefore has two `removed` lines.

`status` and `gc` accept these sequences and nothing else; any other sequence is reported as `internal` in `status`.

### 3.4 On Edi

The existing managed root and its rules (`vgpu-rounds-spec.md`) stay. The port uses the same root, ledger format,
`config.json`, control files and audit. Everything the new tool adds under `/mnt/vgpu` is an Edi ledger entry with
`paths`, so the ported `audit` counts it as owned.

| Item | Path | Since |
|---|---|---|
| Managed root, ledger, bases, slots, evidence, dumps | `/mnt/vgpu/...` (unchanged) | existing |
| Custody record | Edi ledger event kind `custody`, id `custody/rounds`, op `created`, with `agent`, `reason`, `slots` and `"tool": "rounds"`. No file. (10.2) | PT-18 |
| Host evidence of a new-tool job | `/mnt/vgpu/evidence/jobs/<job-id>/<slot>/`, Edi ledger kind `evidence`, id `evidence/jobs/<job-id>`. The old layout `evidence/<rid>/<slot>` is for rounds, which the tool does not open after custody (10.2). The ported evidence expiry handles only `r<digits>` names the old way; `jobs/<job-id>/` is removed by `rounds host gc --apply` when aiswarm's `gc` has removed `tmp/runs/<job-id>/` (4.14), which passes the job IDs. It then removes `evidence/jobs/` when empty, under `ledger.lock` (v7.4 r3, review PT-01-24 S1: `jobs` is not in the old `CONTROL` set, so an empty `evidence/jobs/` is an audit orphan); the first `evidence` entry creates it under `ledger.lock` after its `intent` line. **These entries break the old tool (v7.4 r3, A1, nit 8):** the old `_expire_evidence` raises `KeyError('round')` (`vgpu_rounds.py:1384–1386`) on an `evidence` entry with no `round` and no `path`, so after the first new-tool job the old `round open` no longer works. This is acceptable only because the old tool never runs on Edi after the new tool takes custody (owner decision D9, no coexistence, 10.2). A rollback to the old tool would first have to remove every `evidence/jobs/*` entry. | PT-18 |
| Slot child state while leased by the new tool | Edi ledger kind `child`, id `child/rounds/<slot>`, `paths` = `disk.qcow2`, `nvram.fd`, `tpm-state`, `work.qcow2` in the slot directory (first path is the disk, as the old audit expects), plus `slot` and `base` | PT-18 |
| Per-slot host lock | `flock` on the existing ledgered file `/mnt/vgpu/slots/<slot>/slot.json`, opened read-only. No new file. (10.1) | PT-18 |
| Snapshots | `/mnt/vgpu/bases/<base-id>/snapshots/<snapshot-key>/`, Edi ledger kind `snapshot`. They live inside their base's directory, so retiring a base removes them. | PT-25 |
| New tool binary | `/usr/local/libexec/rounds/<tool-id>/rounds`. One or two versions are kept. Deployed by `rounds self deploy-host`. | PT-18 |
| Runner binary staged for `base build` (v7.4 r2, 16.1) | `/mnt/vgpu/inputs/runner/<tool-id>/rounds-runner.exe`, Edi ledger kind `input`, id `input/runner/<tool-id>`, `paths` = that file. Outside `slots/c00/`, so the deployed leftover-builder check and the 10.2 custody check never see it. Written only by `rounds host put` (10.1). | PT-29 |
| Runner channel socket | libvirt-generated path, read from the live domain XML (`virsh dumpxml` → `channel[target/@name='org.osvgpu.runner.0']/source/@path`) | PT-29 |
| SSH forced command | `command="/usr/local/libexec/rounds/current/rounds host --json --stdin-argv",no-pty,no-port-forwarding,no-agent-forwarding,no-X11-forwarding` in root's `authorized_keys`, for the tool's key only | PT-32 |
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
Owner 2026-12-07: `slot define` sets the top-level `<vcpu>` count from positive integer `config.json` `vcpus` (and `cpu/topology` `cores` to match, refusing any topology that is not one socket, die, cluster and thread), preserves its attributes, verifies inactive readback, and refuses unless four slots at `vcpus + 1` each fit the configured admission CPU quota.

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
  - `--help` prints the usage summary: one usage line per command, in the order of this section (v7.4 r3, PT-34-1
    review D9: the order of the section 4 subsections, 16.10).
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
    v7.4 r3 (PT-34-1 review D6, 16.10): a rehearsal root is identified by directory identity (`st_dev`, `st_ino`),
    not by path text, and an explicit `result post` there is refused (2).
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
    `result verify` 3 (with `bad: [{path, expected, actual}]`), `toolchain verify` 2 or 4 (with `mismatches: [..]`),
    `gc` 4 (with `board_error`), and (v7.3 revision 3, review PT-01-13 N1) `nvos inputs verify` 2 (with
    `mismatches: [..]`) and `nvos catalog generate` 1 (4.17 c), and (v7.3 revision 5) `recover --retry` 4 (with
    `outcome: "kept"`, 4.16).

  Invariant: when the document has an `exit_code` field, the process exit code equals it. A job that reaches an end
  status always prints a result document, never an error document. A job refused before it was created prints an error
  document. Exception (v7.3 revision 4; stated in revision 6, review PT-01-16 F3): a job whose end-step-3 Wine stop
  fails (3.3) exits `internal` (70) with an error document (`detail: null`, `reason` naming the cause, `job_id`
  the job's ID, never null; v7.3 revision 7, review PT-01-17 N3), although
  `logs/job.json` holds its end status; its `result.json` is written later by recovery or `rounds recover --retry`.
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
  - If `serve` is not running (no listener on `state/rounds.sock`: the socket file is missing, or `connect`
    fails), `--no-wait` is refused (2): `refused: no scheduler (rounds serve is not running)`. Nothing is queued in
    that case, and nothing runs in-process (v7.3 revision 7, review PT-09-1 finding 4). The check is the first step
    of every job command given `--no-wait` after argument parsing (64) and the role check (2) (v7.3 revision 8,
    review PT-01-18 N4), before tree resolution, the key lookup, admission or job creation. So
    it applies equally to a `build` cache hit (4.3): without `serve`, `rounds build <tree> --profile <name>
    --no-wait` is refused (2) even when the key is published, and never answers with the reused result. With
    `--json` the refusal is an error document (`exit_code: 2`, `name: "refused"`, `job_id: null`,
    `detail: null`). When `serve` is running, every `--no-wait` job, a cache hit included, is queued and the
    command exits 7 with the pending document; `serve` makes the lookup when the job is admitted. Tests (PT-22,
    with PT-09 for the cache hit): `--no-wait` with no socket file, and with a stale socket file and no listener,
    exits 2 with no entry in `state/queue/` and no `tmp/jobs/` directory, for a plain build, a cache hit and a gate.
    Mutant: falling back to an in-process run when the connect fails (caught by the exit code).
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
| 1 | `fail` | The job ran and its verdict is `fail` (a test or suite failed, a mutant survived, a test passed on base), or a non-job check's verdict is negative (`migration check`, `rounds gen` `differs`/`error`; v7.2; `nvos catalog generate` `differs`/`error`, v7.3). |
| 2 | `refused` | A rule, role, precondition or limit forbade it. Nothing was changed. |
| 3 | `invalid` | The job ran, but its result cannot be trusted: binding mismatch, unrecorded base, stale tree. |
| 4 | `infra` | Infrastructure failure: timeout of an external step, boot failure after retries, host command failure, lost guest, disk limit, tool crash recovery, push failure, a corrupt version registry (2.3, v7.3 revision 8). |
| 5 | `quarantined` | The slot was quarantined during the job (Xid, foreign change, or uncertain guest state, 8.8). |
| 6 | `conflict` | `merge`: the rebase conflicted or changed the diff. `work drop`: unsubmitted work. |
| 7 | `pending` | Accepted and queued with `--no-wait`, or the job is still running (`result show`). |
| 64 | `usage` | Bad arguments, or no command. The usage line for the command is printed to stderr. |
| 70 | `internal` | A tool bug: a broken invariant or panic (for example a registry key whose line has a different tree or profile, 2.3, v7.3 revision 8). Recorded with a backtrace in the job log when a job exists. |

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
rounds build --compare <base-tree> <tree> [--profile <name>]...    (default: every profile both trees define, "Profiles compared" below)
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
- **Admission only when a build runs (v7.3 revision 6, coordinator decision on PT-09-1; scope narrowed in
  revision 7, coordinator decision on review PT-01-17 R2).** A **cache hit** is exactly a plain
  `rounds build <tree> --profile <name>` job, **without** `--verify-repro`, whose key is already published as
  `tmp/artifacts/<key>/` when the job looks it up, and which therefore compiles nothing. Only a cache hit is exempt:
  it is not a heavy step, and it takes no 8.6 heavy-step admission, no 1 s CPU sample and no `artifact-<key>`.
  A `--verify-repro` job and a `--compare` job are **never** cache hits, whatever the state of their keys, because
  they always compile (`--verify-repro` builds both sides in the job's scratch, 6.2 item 1; `--compare` always runs
  its compare build). Every path that compiles, in any `build` form, passes the 8.6 heavy-step admission (with its
  1 s sample) under `scheduler` before each compile (for a build that publishes, before it takes `artifact-<key>`);
  a compile that takes no `artifact-<key>` (the second `--verify-repro` build, a compare build) passes it after
  any `artifact-<key>` of the job is released, so no holder waits for `scheduler` (8.2; v7.3 revision 8, review
  PT-01-18 N5); the job's start admission
  of such a job measures as for any job. A reused `--compare` base side compiles nothing and takes no heavy-step
  admission of its own. When the key is not published, the build passes that admission under
  `scheduler`, then releases `scheduler` and takes `artifact-<key>`. If the key was published meanwhile (found
  again under `artifact-<key>`), the job reuses it, and the admission it already passed is not undone. The job's own
  start admission (8.6 "Before a job starts") follows the same rule: the lookup is made first, under `scheduler`,
  and only a cache-hit job is admitted without a measurement, with `admission` =
  `{checked_utc, cpu_percent: null, mem_percent: null, mem_available_gib: null, free_gib: null, job_dir_gib_max,
  waited_ms, planned: {cpus: 0, mem_gib: 0}, recent_admitted: [], edi: null}` (6.1). Host admission `stopped` (8.8)
  and the queue order still apply to a cache hit; only the measurement is skipped. The scheduled
  `repro-main-default` job (5.1, `--verify-repro`) is therefore always measured and admitted like any other job
  submitted to `serve` (4.16). Tests (PT-09): a reuse records no heavy-step admission line in `steps.jsonl` and
  returns within 1 s; a `--verify-repro` job whose key is published records a measured `admission` and two
  heavy-step admission lines, one per compile; a `--compare` job whose base key is published records a measured
  `admission` and a heavy-step admission line for the compare build. Mutants: admission before the lookup (the 1 s
  sample alone breaks the 1 s limit); the cache-hit test without the `--verify-repro` exclusion (caught by the
  second test).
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

  `genisoimage` is the path `Verified::program("genisoimage")` of the driver toolchain verified (`Verified::open`)
  in this job, never a raw `<toolchain>/bin/...` string or a `PATH` lookup; the same holds for every toolchain
  program the 6.2 replay runs (v7.3 revision 6, coordinator decision on review PT-08-2 F3). The `-o` argument is
  spelled `<scratch>/out.iso` (absolute), as in the golden argv.

  - **Joliet only, no Rock Ridge** (`-r`/`-R` are not passed). Rock Ridge records each file's access and
    status-change times, which the tool cannot fix (the build reads the files, and `ctime` cannot be set). Measured
    on 2026-12-03 (`tmp/runs/PT-01/r6-20261203T1615Z/logs/iso.log`): with fixed times and `-creation-date`, `-J`
    builds one second apart and from different absolute paths and inodes are byte-identical; `-J -r` and `-J -R`
    differ in 17 bytes of directory records. Windows reads the Joliet names.
  - `genisoimage` 1.1.11 (Debian `9:1.1.11-5`) does not read `SOURCE_DATE_EPOCH`. Its `-creation-date <epoch>`
    (Debian addition) sets the creation, modification and effective dates of every volume descriptor; without it,
    those dates are the current time (measured: 6 bytes differ).
  - The arguments are part of `BUILD_RECIPE`'s golden argv (2.1).
- **`--verify-repro`.** Builds the key a second time in `scratch/verify/` (3.3), a different absolute path, on the
  job's one Wine prefix and Wine `TMPDIR` (8.5) after the first build and its Wine stop (v7.3 revision 8, review
  PT-01-18 F1),
  with the same identity (2.1) and the same relative `BUILD=../../build` (8.5, v7), and compares every output under
  the rule in 6.2: every file byte-identical. The
  result is `pass` when the outputs are identical and `fail` otherwise.
  **Side A and `artifact-<key>` (v7.3 revision 9, review PT-01-19 F4, coordinator decision).** Side A (`scratch/`)
  is built as a plain build. When the key is not published, side A passes its heavy-step admission, takes
  `artifact-<key>`, publishes (or removes its own partial on failure) and releases `artifact-<key>`, all before
  side B passes its heavy-step admission. The publication never waits for side B and does not depend on the repro
  outcome. A `fail` result leaves the published artifact in place; it reports that the key did not rebuild to the
  same bytes. When the key is already published at lookup, side A compiles without taking `artifact-<key>`. The
  8.2 re-check ("found published once `artifact-<key>` is held, reuse it") does not apply to `--verify-repro`:
  when the key turns out to be published only once side A holds `artifact-<key>`, the job releases the lock
  without publishing and still compiles side A, under the admission it already passed. In every case both sides
  are compiled in the job (6.2 item 1), and the comparison uses side A's outputs, never the published artifact's
  files. Side A's publish and the release of `artifact-<key>` precede its Wine stop (below, "Wine stop after a
  build"), as for a plain build, whose publish precedes end step 3; the same holds for a `--compare` base side that
  publishes (v7.3 revision 10, review PT-01-20 N1). Test (PT-09): for an unpublished key, `steps.jsonl` shows the
  publish and the `artifact-<key>` release
  before side B's heavy-step admission line; for a published key, two compile steps and two heavy-step admission
  lines. Mutant: holding `artifact-<key>` until the comparison.
- **`--compare` (v6, review PT-01-5 R1; PT-10).** **Profiles compared (v7.3 revision 7, PT-10-1).** Only profiles
  whose name is in both the base tree's and the candidate tree's `windrivers2/profiles.toml` are compared. Without
  `--profile`, that is every profile of `<tree>` that the base tree also defines. A named `--profile` that the
  candidate does not define is refused (2) as an unknown profile (as above). A profile defined only in the candidate
  (added by the change), or only in the base (removed by the change), is neither built nor compared. It is reported
  in the build block's `compare_unmatched` (6.1) and never changes the result status. When no profile is in both
  sides, `compare` is `[]` and the result is `pass`. A new profile is not gated, because only `default` ships
  binaries (6.8 `default-unchanged`). For each compared profile:
  1. the base side is the base tree's key, built or reused as usual (its own identity, allocated if new);
  2. the candidate side is a **compare build**: the candidate tree with the same profile, toolchain and
     `BUILD_RECIPE`, built with the **base key's identity** (2.1: its `WDDM_DRIVER_VER`, `SOURCE_DATE_EPOCH`,
     catalogue GUID and signing time, ISO label). A compare build runs in `scratch/compare/candidate/` (3.3; a base side built in the job uses
     `scratch/compare/base/`), on the job's one Wine prefix and Wine `TMPDIR` (8.5), one build at a time with the
     8.3 b Wine stop after each (v7.3 revision 8, review PT-01-18 F1); it allocates no
     version, is never published as an artifact and is never reused (it uses the same relative `BUILD=../../build`,
     8.5, so its scratch path is in no output); only its file list (`path`, `sha256`, `bytes`, `role`) is kept, in the `compare` block of the result (6.1) and in the evidence file
     `evidence/build/compare-<profile>.json` (7.1); the build log of each side built in the job is kept as
     `evidence/build/compare-<profile>-base.log` or `evidence/build/compare-<profile>-candidate.log` (7.1; a reused
     base side has none; v7.3 revision 10, review PT-01-20 N5);
  3. every shipped file (6.2 `files[]`, the ISO included) is compared byte for byte; no normalisation applies.
     The **gated set** (v7, review PT-01-6 R3) is every file whose `role` is not `test` or `iso`, that is, the
     driver package. `test` files and the ISO are compared and listed too, but each `differs` entry carries `gated`
     (bool), and only `gated: true` entries can fail `default-unchanged` (6.8). The ISO is not gated because it
     contains the test programs; the package files inside it are gated as files.

  **Where each build goes (v7.3 revision 9, review PT-01-19 F2).** With an unpublished base key, the base side is
  built first, in `scratch/compare/base/`, and the compare build follows in `scratch/compare/candidate/`. With a
  published base key, the base side is reused and the compare build in `scratch/compare/candidate/` is the
  profile's only build. No `--compare` build and no `default-unchanged` build uses `scratch/` itself (3.3). Before
  each compared profile's first build, the tool removes the previous profile's side directories (3.3), so no
  profile's `build/` holds another profile's files.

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
- **Wine stop after a build (v7.3 revision 9, review PT-01-19 F3, coordinator decision).** After each build of a
  job (3.3 build sides) and before the next one starts, the tool runs the procedure "Wine stop" of 8.3 b
  unchanged. No `-k` runs when `S(P)` is empty; otherwise at most one runs, and its exit status is recorded, never
  judged. A failed stop (cause `toolchain-unverified`, `kill-timeout`, `server-alive` or `scan-error`) ends the
  job `infra` (4; the result's status; the process exit follows 3.3 step 3, so a job-end stop that also fails
  exits `internal` (70) and keeps the job; v7.3 revision 10, review PT-01-20 N2), and its `summary` names the
  cause. No further build of the job starts, and nothing more is compared. The `compare` block keeps the entries
  of the profiles whose comparison was recorded before the failed stop and has none for the profile being built.
  A `--verify-repro` job whose stop after side A fails has `repro` null (v7.3 revision 11, review PT-01-21 N4).
  In a gate job, the `default-unchanged` suite ends `infra` with the cause in its suite log, and the
  gate ends there, exactly as after a failed Wine suite stop (6.4). `P` is not removed or re-copied: the prefix
  stays for the job-end stop (end step 3, 3.3), which runs its own stop as always and keeps the job for recovery
  if `P` still cannot be stopped (8.3 b, 8.4), and then for `rounds recover --retry` (4.16; coordinator decision
  on 15.2 O3, opened in revision 4). An artifact that the job already published stays published. Test (PT-09):
  with a stubbed `S(P)` that never empties after `--verify-repro` side A, the job ends `infra` and has no step
  line for side B. Mutant: continuing to side B after the failed stop.
- **Environment and toolchain.** The tool sets the build environment entirely (8.5). Before every compile, the driver
  toolchain is verified (4.4). **Where the mismatch is found decides the status (v7.4 r5, PT-09-4 review F1,
  coordinator decision; modelled on the gate's v7.3 change, 4.5).** A mismatch found before the job exists (3.3;
  nothing was changed, 4.1) is refused (2): `refused: toolchain <digest> modified: <path>`, as an
  error document (4.0). A mismatch, or a check that cannot finish (I/O error, the 8.4 600 s limit), found after
  the job exists (before a compile, a `--verify-repro` side or a `--compare` side) ends the job `infra` (4) through
  3.3 with a result document: infra event `toolchain-unverified` whose `detail` is `{toolchain: <digest>, path:
  <first modified path> | null, message}` (as 4.5 names the toolchain), and `summary` `refused: toolchain <digest>
  modified: <path>` (for a check that could not finish, `refused: toolchain <digest> unverified: <message>`).
  No later build of the job starts, nothing more is published and the artifact key of the build that was about to
  run is not cached (a side A already published stays published, as after a failed Wine stop). A `--verify-repro`
  job ended so before side B is compared has `build.repro` null (v7.4 r6, nit 4; as after a failed stop after side
  A). Test (PT-09): a
  `--verify-repro` job whose toolchain file is changed after side A publishes ends `infra` with
  `toolchain-unverified`, no side B step line, and exit 4; the same change before submission is refused (2) with
  no job. Mutant: exit 2 after the job exists (caught: an exit-2 error document while `tmp/runs/<job>/` exists).
- **Compile failure in the verify build (v7.4 r5, PT-09-4 review F1).** A compile error in `--verify-repro` side
  B (the second build of a key whose side A compiled) is `infra` (4), not `fail`: the same tree, toolchain and
  identity already compiled, so the failure is the environment's. A compile error in side A, or in a plain build,
  stays `fail` (8.4). A side B compile error leaves `build.repro` null (nothing was compared) and adds no infra event; its `summary`
  names side B's compile error and its log (v7.4 r6, nit 4). Test (PT-09): a side B whose make is stubbed to exit 2 ends `infra` (4),
  keeps side B's log `evidence/build/verify-<profile>-b.log` (16.3) and leaves side A's artifact published. Mutant: side B compile error → `fail` (caught).

### 4.4 `rounds toolchain` (PT-07)

```
rounds toolchain import <staging-dir> --system-list <file>   (coordinator) -> {schema:"rounds.toolchain/1", digest}
rounds toolchain verify [<digest>|rust-1.100.0]                            -> 0 if it matches, 2 otherwise
rounds toolchain list                                                      -> {schema:"rounds.toolchain-list/1", toolchains:[..]}
```

**`toolchain verify` without a name (v7.3 revision 6, coordinator decision on review PT-08-2 F5).** It verifies
the driver toolchain named by `[toolchain] driver` of `config/rounds.toml` (1.6, 5.1). The minimum `[toolchain]`
keys are `driver` (64 lowercase hex, a published `tmp/toolchain/<digest>/`) and `rust` (`"rust-1.100.0"`, 1.3);
builds and driver gate suites need `driver`, the tool suites need `rust`, and nothing else in `[toolchain]` is
read. Without a name, a missing `rounds.toml` is refused (2) `refused: missing tools/rounds/config/rounds.toml`, and
a file without `[toolchain]` or without a string `driver` is refused (2) `refused: missing [toolchain].driver` (the
message main prints, `rounds-cli/src/toolchain.rs`); a `driver` value that is not 64 lowercase hex is refused (2)
`refused: invalid [toolchain].driver`. Each refusal is an error document (4.0) and verifies nothing. Until PT-12's
`self install` provides the installed `config/`, the development binary reads
`W/src/tools/rounds/config/rounds.toml`, as main does; from the first `self install` on, only 1.6 applies.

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
- `d3dcompiler/d3dcompiler_47.dll` (v7.3, PT-20-4 review finding 2): Microsoft's x64 `d3dcompiler_47.dll`, the
  `UMD_SWEEP_D3DCOMPILER` input of the `umd-sweep` goal (6.4 `offline-goals`). The import takes the same bytes as the
  retained F368 copy below (the kit staging `tmp/toolchains/windows-10.0.26100.0/sdk` has no `Redist/`, so the
  redistributable path could not be confirmed; v7.3 revision 3, review PT-01-13 N11). The copy that `tools/umd_sweep.sh` runs used, retained read-only
  in `tmp/runs/F368/20261203T0850Z/default/umd-sweep/run/generate/`, is 4,691,496 bytes with SHA-256
  `9489124759292316d11eae5ffb67b74bfaf0e1853b968137b047567f31c76232`. The first import with this entry uses that
  digest unless `--shader-compiler-note` records why it differs. A missing file is a refusal (required content, below).
  No build reads it and no package ships it. It changes the toolchain digest, so it arrives with the coordinator's
  next `toolchain import`.

  **Sequencing rule** (v7.3 revision 3, review PT-01-13 R3). Verification checks the required content of the
  running tool (4.4 "Required content", 4.5) on every open, not only at import. A toolchain imported without a path
  that is later made required therefore fails verification, which under 4.5 makes every gate `infra` and refuses
  every build. So:
  - PT-07's patch that adds `d3dcompiler/` to the required content lands **before** the coordinator's first driver
    `toolchain import` (today `tmp/toolchain/` holds only the Rust toolchain, so no driver toolchain exists yet);
  - PT-40's snapshot import and its legacy recording depend on that first driver import (4.17 "First snapshot and
    recording");
  - any later addition to the required content ships together with a re-import.

  Before PT-07's patch, a toolchain without the file is valid, and `offline-goals` records goal `umd-sweep` as
  `cannot-run` (exit null) without running `make` when `d3dcompiler/d3dcompiler_47.dll` is not a `file` line of the
  verified toolchain.
- Optional `cuda-fixture/` contains the four pinned NVIDIA 539.72 test inputs listed in
  `toolchain/inputs.rs`. Import verifies each copied file before sealing the toolchain.
  Builds receive `CUDA_FIXTURE_DIR` when this directory is present. The CUDA test requests
  these inputs as manifest support files. Driver packages do not include them.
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
    `mkdir`, `mv`, `rm`, `sed`, `sha1sum`, `sha256sum`, `sort`, `tee`, `tr`, `wc`, `test`, `printf`, `true`, `false`,
    and (v7.3 revision 6, coordinator decision on review PT-12-2 F5) `grep` and `tail` (the host-test guard,
    `windrivers2/mk/check-host-test.mk:25-26`) and `realpath` (`Makefile:126-133` `native-etw-collector` and
    `:1807-1815` `opencl-discovery-*`; opt-in goals outside the gate, pinned so that no recipe of the tree needs a
    program outside the list), and `timeout` (`/usr/bin/timeout`; `windrivers2/mk/tests/d3d11-clear-test.mk:16`,
    `d3d11-default-sampler-test.mk:23`, `d3d11-picture-probe-cli.mk:10`: the probe CLI goals, outside the gate
    today; v7.3 revision 7, review PT-01-17 R4);
  - compilers: `clang`, `clang++`, `lld-link` (`/usr/lib/llvm-21/bin/{clang,lld,llvm-readobj}` resolved), host `gcc`,
    `g++`, `cc` and `ld` (`/usr/bin/x86_64-linux-gnu-gcc-16` and `/usr/bin/x86_64-linux-gnu-ld.bfd` resolved),
    and host `as` (`/usr/bin/x86_64-linux-gnu-as`; v7.3 revision 6, PT-12-2 F5: host `gcc`/`cc` run it by name
    and fail with `cannot execute 'as'` without it);
  - `spirv-as` (`/usr/bin/spirv-as`, `SPIRV_AS ?= spirv-as`, `Makefile:1425`; goal `vulkan-raster-state-replay`;
    v7.3 revision 6, PT-12-2 F5) and `spirv-val` (`/usr/bin/spirv-val`, `SPIRV_VAL ?= spirv-val`,
    `mk/tests/vulkan-storage-images-test.mk:12`, run at `:32`; goal `vulkan-storage-images-shaders`; v7.3 revision
    7, review PT-01-17 R4);
    `x86_64-w64-mingw32-{gcc,g++,gcc-posix,g++-posix,as,ld,ld.bfd,objdump,strip,windres}` and the same set for
    `i686-w64-mingw32-`; `x86_64-w64-mingw32-ar` (v7.3 revision 4, PT-07-4 review finding 5: PT-07-3 pins it for
    the native harness library, `inputs.rs` `PROGRAMS`; it changes the toolchain digest; there is no `i686` `ar`) and `x86_64-w64-mingw32-dlltool` (v7.3 revision 7, review PT-01-17 R4: the
    loader import libraries of
    `mk/tests/vulkan-{allocation-churn,storage-images,maintenance3-execution,memory-allocation-boundary}-test.mk`,
    literal at `vulkan-allocation-churn-test.mk:14` and `$(subst -gcc,-dlltool,$(WINCC))` in the other three;
    needed by `rounds build` once a manifest names one of those programs; there is no `i686` `dlltool`);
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
  - **Recipe scan (v7.3 revision 6, PT-12-2 F5; scope corrected in revision 7, review PT-01-17 R4).** The recipes
    of `windrivers2/Makefile` and every file it includes (`mk/*.mk`, `mk/trial-switches/*.mk` (`Makefile:156`; none
    exist today), `mk/host-tests/*.mk`, and the `-include`d `tests/gl_rules/*.mk` and `mk/tests/*.mk`,
    `Makefile:1900-1902`) at `cfdf400e1` were scanned for every program they run under
    `PATH=<scratch>/bin:<toolchain>/bin`: recipe first words, `$$(...)` and `$(shell ...)` substitutions, pipeline
    stages and the `?=` tool variables (`CC`, `WINDOWS_TEST_RUNNER`, `WINAR`, `CLANG`, `CLANGXX`, `LLD_LINK`,
    `WINRC`, `OSVGPU_SIGN`, `OPENSSL`, `WIN32CC`, `WIN32RC`, `WIN32CXX`, `SPIRV_AS`, `SPIRV_VAL`, `OPENCL_CC`,
    `OPENCL_WINCC`), plus `$(subst -gcc,-dlltool,$(WINCC))`. Outside the list above they call only `grep`, `tail`,
    `realpath`, `timeout`, `spirv-as`, `spirv-val` and `x86_64-w64-mingw32-dlltool`, plus `as` through host `gcc`;
    shell builtins (`echo`, `case`, `set`, `exit`, `cd`) need no program. A `make -nB` dry run of
    `wddm-trial-package`, the manifest programs, `test`, `test-c`, the gate suites' goals and the 19 offline goals
    reaches none outside the list (review PT-01-17). The recipe changes between `cfdf400e1` and `a51f420c2`
    (`mk/host-tests/305-c_test_umd_sweep_list.mk`, `mk/tests/umd-sweep.mk`) add only `mkdir`, `printf`, `mv`,
    `cp` and `test`, all in the list (revision 7). **Scan method:** tokenize every included file and keep each
    token that names an executable in `/usr/bin` or `/bin`, take away the listed programs and the multicall names,
    and read each remaining hit in context; then confirm with the dry run above (`WINDOWS_TEST_RUNNER=/bin/false`,
    and `BUILD`, `HOME`, `TMPDIR` and `WINEPREFIX` in a run directory). A later change that adds a recipe program
    repeats this scan for the files it touches and names the program in its handoff. The list (`inputs.rs`
    `PROGRAMS`) therefore gains exactly these eight (`grep`, `tail`, `realpath`, `timeout`, `spirv-as`,
    `spirv-val`, `x86_64-w64-mingw32-dlltool`, host `as`), PT-07-6 (`a32272b5b`) pinned the first five (`grep`, `tail`, `realpath`, `spirv-as`, host `as`); the next PT-07
    patch (PT-07-7) adds `timeout`, `spirv-val` and `x86_64-w64-mingw32-dlltool` and lands before the coordinator's
    driver `toolchain import`, so **one** import still covers all eight (v7.3 revision 8, review PT-01-18 F2); this changes the driver toolchain digest, so PT-07 imports a new toolchain
    and the gate and `rounds.toml` `[toolchain] driver` move to it. Programs that the recipes' Python scripts start
    (until PT-43) are not visible to this scan; a missing one fails closed in the view with `not found`, and the
    builder reports it as a contract request.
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
  stderr is expected. Wine 11's server directory is under `$TMPDIR`; the view still gets a private 1 GiB `/tmp`
  for host tests (v7.4 r1, 16.4 (a), which also adds the host C toolchain and host-test programs).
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
differ), `d3dcompiler/d3dcompiler_47.dll` (v7.3), every program in the list above, `cc`, `ld`, both mingw copyright files, both Vulkan header roots, `vk.xml`,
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
      --chdir <side>/src/windrivers2 -- <command>
```

- `bwrap` is `/usr/bin/bwrap` from `bubblewrap` 0.13.1 (installed). It is itself a `system` line, run outside the
  view. The argument list is generated by `rounds-core::toolchain::view_args`, passed on a file descriptor
  (`--args <fd>`), and golden-tested. No `--new-session`: the step's process group (3.3, 8.3 b) contains `bwrap`
  and everything below it.
- **Build sides (v7.3 revision 9, review PT-01-19 F1).** `<scratch>` in the `--bind` line is always the job's
  `tmp/jobs/<job-id>/scratch/`, also for a build side of 3.3 (`scratch/verify/`, `scratch/compare/base/`,
  `scratch/compare/candidate/`). Only `--chdir` names the side; `<side>` is `<scratch>` for a build that uses
  `scratch/` itself. Since every side lies below the job's scratch, the one bind makes the side's own paths
  (3.3) visible too. So `WINEPREFIX=<scratch>/wine`, `TMPDIR=<scratch>/tmp` and the 8.3 b `P` are the same paths
  inside and outside the view for every build of the job. `view_args` already takes `scratch` and `cwd`
  separately; `Build::make` passes the job's scratch as `scratch` and `<side>/src/windrivers2` as `cwd`. Test
  (PT-07): a make in `scratch/verify/` inside the view reads `$WINEPREFIX/system.reg` and creates a file in
  `$TMPDIR`, both under the job's `scratch/`. Mutant: binding the side directory instead of the job's scratch
  (caught by that test).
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
- **Toolchain executables (v7.3, PT-12-1 note on PT-15 `stop_wine`).** The tool runs toolchain programs by the
  path `<toolchain>/bin/<name>`. Examples are `wineserver -k` (3.3 step 3, 8.3 b), `wine` as `WINDOWS_TEST_RUNNER`
  and `osslsigncode` in `osvgpu-sign`. Each `bin/` entry is a symlink by design (above). Such a path is validated
  **through the verified toolchain**, never through the state-path guard (`State::path`, PT-15). That guard is
  for tool-owned paths under `tmp/state/`, `tmp/jobs/` and `tmp/runs/`, and it refuses symlinks. The rule:
  1. `<toolchain>` is the published directory `tmp/toolchain/<digest>/` of a toolchain whose inventory verified in
     this job or command (`rounds-core::toolchain::Verified`: every line, no extra file). Job finish and recovery
     (3.3 step 3, 8.3 b) use the inventory check alone (`Verified::open_inventory`), without the required-content
     check, so that a job started on an older toolchain can still be cleaned up (v7.3 revision 3, review PT-01-13
     R5). `<name>` is one path component.
     **Inventory-only verification (v7.3 revision 4, PT-15-5 review F4), as built on main `2b7c2cdee`.**
     `Verified::open_inventory(toolchains: &Path, name: &str) -> io::Result<Verified>` (crate-visible) canonicalises
     `<toolchains>/<name>`, checks the manifest digest, rehashes every `file` and `system` line through the stat
     cache, checks every `link` target and walks the copied part and every included system root for extra files:
     every check of `toolchain verify` (8.4). It does **not** run the import requirements check
     (`provision::check_manifest_requirements`: required staging content, every `PROGRAMS` link ending at a `system`
     line). `Verified::open(toolchains, name) -> io::Result<Verified>` is `open_inventory` followed by that check for
     a driver toolchain; builds, gate suites and `toolchain verify` use `open`. Wine cleanup (8.3 b "Wine stop") uses
     `open_inventory`, and only while a process of the job's prefix is alive. `program()` proves the one chain
     cleanup needs, so the requirements check adds nothing there. `open_inventory` stops with `TimedOut` once it has
     spent 600 s (checked before each manifest line); the job-start verification normally warms the stat cache.
  2. `bin/<name>` is resolved one link at a time. Every link met (the `bin/` entry itself and each later link) must
     be a symlink that the manifest records as a `link` line: for the `bin/` entry the relative path `bin/<name>`,
     as PT-07 records it; outside the root, its absolute path. The chain ends at a regular file that is a `file` line below `<toolchain>` or a `system` line. Any
     other target is a failed verification (4.5 for the gate; refused (2) elsewhere, as 8.4 `toolchain verify`).
     Examples are a missing entry, a link that is not in the manifest, a target that differs from its `link` line,
     a cycle, or a `..` that leaves the allowed roots (below).
     **Normalization and `..` targets (v7.3 revision 4, PT-07-4 review finding 4, replacing the r3 refusal of every
     `..`).** On this host the chains of `clang`, `clang++`, `lld-link` and `wineboot` go through relative `..`
     targets (for example `/usr/bin/clang-21 → ../lib/llvm-21/bin/clang`, `/usr/bin/wineboot-stable →
     ../libexec/wine/apploader`); PT-07's manifest records 3,468 such `link` lines. They are accepted under this
     rule, which is the kernel's own resolution written out:
     - The resolver walks a path one component at a time from `/`, keeping `P`, the **physical prefix**: every
       component of `P` has been checked with `lstat` and is a directory that is not a symlink (or `P` is `/`).
       - `Normal(c)`: `lstat(P/c)`. A symlink is a hop (below); anything else is appended to `P`.
       - `CurDir` (`.`): skipped.
       - `ParentDir` (`..`): removes the last component of `P`; at `/` it stays `/`. Because `P` is physical, this
         equals the kernel's `..` (no bind mounts are involved; the view binds every path at its own place).
       - `RootDir`: `P` becomes `/`.
     - **A hop** at `P/c`: the link is looked up in the manifest by its key, `P/c` relative to `<toolchain>` when it is
       below it and absolute otherwise. It must be a `link` line whose recorded target is byte-equal to
       `readlink(P/c)`, `..` and `.` included. The walk then restarts on the path `target` (absolute) or `P/target`
       (relative), followed by the components not yet walked, with `P` = `/`. At most 40 hops per program (the
       kernel's limit); the 41st is a failed verification.
     - **Allowed roots.** After the components of each hop's target are walked, the resolved destination `D` (the
       physical path the hop's target reaches before any further hop it triggers; each further hop is checked in its
       own right; v7.3 revision 6, review PT-01-16 N5) must be
       below `<toolchain>`, or be a manifest `link` or `system` path, or be a directory that is a proper ancestor of a
       manifest `system` path (for directory links such as `/bin → usr/bin`). A link below `<toolchain>` whose
       target walks above `<toolchain>` (for example `bin/x → ../../x`) is refused, whatever `D` is: a link below the
       root leaves it only through an absolute target. PT-07 writes the `bin/` program links absolute
       (`provision.rs` `versions`) and the catalogue-tool links as `../<path>`, which stay in the root. The end of the chain is a `file` or `system` line,
       as above.
     - Keys are always formed from the normalized `P`, never from a string that still holds `..`, so a `link` key, a
       `file` key (by `strip_prefix(<toolchain>)`) and a `system` key are looked up exactly as import recorded them
       (`provision.rs` `System::resolve` builds them the same way).
     Tests (PT-07, with the import check below): the recorded `/usr/bin/clang-21 → ../lib/llvm-21/bin/clang` shape is
     accepted; the same link with a different target string, a `..` link that is not in the manifest, a root link
     `bin/x → ../../x`, and `..` at `/` (`/../usr/bin/x` resolves as `/usr/bin/x`) are each tested; mutants: lexical
     `..` on the unresolved string (`a/link/..`), the target compare removed.
  3. The program is then executed by its `bin/` path, and the kernel follows the same links. Verification already
     checked the target's bytes (hash or stat cache). The stat cache is kept per final target, not per link.

  `Verified::program(&self, name: &str) -> io::Result<PathBuf>` (a mismatch is `InvalidData`, `refused: toolchain
  <digest> modified: bin/<name>`; v7.3 revision 3, review PT-01-13 R5) is the only way the tool names a toolchain program.
  It returns the unresolved `<toolchain>/bin/<name>` path (rule 3); the link chain is resolved only to check it, at
  most 40 links (the kernel's limit), restarting from `/` at each link with relative targets taken against the
  link's physical parent (v7.3 revision 4, as built and reviewed in PT-15-5).
  **Import checks the same rule (v7.3 revision 4, PT-15-5 review F5 as corrected by the PT-07-4 review finding 4;
  PT-07).** One resolver implements rule 2, as a function of `(root, manifest entries, name)`; `program()` calls it
  on a verified toolchain, and PT-07's `check_manifest_requirements` calls it on the staged manifest for every
  `PROGRAMS` name, refusing the import (2) with `refused: toolchain program <name> does not resolve: <reason>`. A
  chain that would fail at use therefore fails at import. Import's `System::resolve` already resolves `..` against
  the physical prefix, so every `PROGRAMS` chain of this host is expected to pass; PT-07's handoff shows it on a real
  import. PT-07 lands the resolver change and the import check in one patch, with the tests and mutants above and an import test whose `bin/<name>` chain is refused
  (expected refusal at import).
  PT-15's `stop_wine` uses `program("wineserver")` and is unchanged by the `..` rule. Its test builds a PT-07-shaped
  toolchain in a temporary directory, with `bin/wineserver` a symlink to a `system`-line file through one `link`
  line. The test expects that path to be accepted, and a symlink outside the manifest to be refused.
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
  Wine registry stamps differ between imports, so re-importing the same inputs produces a new digest and
  does not take the existing-directory reuse branch (v7.4 r1, PT-07-8; 16.8).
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

**Mesa compiler preparation (PT-07, #481).** Add `rounds toolchain mesa-prepare` with required
`--mode <attach|standalone|full>`, `--out <private-build-root>`, `--mesa <repo>`,
`--vkd3d <repo>` and `--recipe <toml>`. The recipe pins `project_commit`, `mesa_commit`,
`vkd3d_commit` and `arch`. Use the one §8.4 deadline for the entire command.

| Input | Contract |
|---|---|
| Toolchain | Verify §5.1 `[toolchain].driver` and resolve its tools through §4.4. Recipe `tools` maps missing tools listed below to absolute `{path, sha256}`; verify before invocation. No PATH fallback. |
| All modes | `git` and `tar` archive the pinned Mesa tree, vkd3d headers and project inputs. Take `windrivers2/{include,src/compiler/compiler.c,src/compiler/compiler.def,src/shader.c,tools/nak_shader_probe.c,tools/patches/mesa-26.3-nak-only.patch}` from the project commit. Use archived paths in the attachment and bridge. |
| Meson backend (standalone/full) | Resolve pinned `ninja`, `bindgen`, `cbindgen` and libclang through the same verified inputs; pass their paths to setup. |
| Attach | amd64; use the common tools. Require `host_frontend`, `windows_frontend` as `{path, sha256}` for libraries built against the pinned vkd3d revision. |
| Standalone | amd64 or x86; also require `patch`, `meson`, `rustc`, `pkg-config`, and target-prefixed `gcc-posix`, `g++-posix`, `ar`, `strip`, `windres`, `objdump`, `dlltool`. Prefix is `x86_64-w64-mingw32-` or `i686-w64-mingw32-` respectively. Require `frontend_dll` as `{path, sha256}` and the matching PE format and exports. |
| Full | amd64; attach inputs plus `meson`, `rustc`, `pkg-config`, `x86_64-w64-mingw32-{gcc-posix,g++-posix,ar,strip,windres}` and the host `mesa_clc`, `spirv-as` and `spirv-val` executables. |

For vkd3d, resolve the pinned commit in the supplied repository and archive its headers from that
commit. The recipe's verified library hashes and revision are the preparation inputs; do not infer
a source revision from library bytes. Refuse missing or mismatched pins and shared or nonempty output
roots (2). Keep bounded failure logs; publish only a completed private tree and `preparation.json`
(mode, inputs, argv, generated file digests). No network, installation or deployment.

- `attach`: add one marked NAK probe target and one compiler bridge target with the legacy
  source/dependency lists. Identical inputs emit one copy of each target.
- `standalone`: require Mesa 26.3.0 at `0a6fa60abb737d26ac8a316a4aad7c9ddf64f9e4`, apply the
  archived NAK-only patch and generate the bridge. Sort and deduplicate the required frontend
  export definition and generate the deterministic import library. Generate `compiler-config/windows.ini`
  and `native.ini` with the selected MinGW/Rust target and legacy prefix remaps. Run the NAK-only Meson setup.
- `full`: configure the attached full Nouveau tree with the pinned host CLC/SPIR-V tools and
  legacy amd64 cross/native flags and Meson options.

Preparation is outside the round loop. Import the built compiler and closure under §§4.4/8.5.

### 4.5 `rounds gate` (PT-12, PT-13, PT-10)

```
rounds gate <tree> [--base <tree>] [--card <card>] [--suite <name>]... [--no-cache] [--no-step-cache] [--no-wait]
```

- Runs every suite in `gate.toml` (6.4), or only the named suites. A run restricted with `--suite` does not use or publish a whole-gate cache entry and
  cannot satisfy `submit`, `merge` or `run`. Bounded parallelism follows 8.6, except that suites whose `needs`
  include `wine`, `offline-goals` goals and the builds of `default-unchanged` run one at a time on the job's one
  prefix (6.4 "Wine stop after a gate suite", v7.3 revisions 7 and 8).
- The tool-lint and tool-tests builtins can reuse an individually verified pass. Both toolchains must verify first.
  Each direct pass in a passing gate records a step key. The index at `state/gate/steps/<key>.json` points to the
  source job. Lookup verifies the passing result, suite name, recorded key and original evidence digest. A hit
  records the source job and a provenance line followed by the verified original log. The key includes the suite definition, worker count, installed
  tool identity, driver and Rust toolchain digests, and Git inputs enumerated in `gate/step_cache.rs`. Changes
  to external inputs of these builtins require reviewing that enumeration. Both `--no-step-cache` and
  `--no-cache` force execution, including when a whole-gate pass exists.
- This step reuse is the gate's only tool-step skip. A change outside `tools/` still runs a step when it touches
  that step's keyed inputs, for example `windrivers2/nvos/`, test manifests, `profiles.toml` or the INF for
  tool-tests. When the `--base` tree has the same step key (every keyed input, tool and toolchain identity
  match), the row reads `skipped: inputs unchanged vs <base short id>, cached pass from <job>`; otherwise
  `skipped: cached pass from <job>`. A tree that changes `tools/` changes the key and runs both steps.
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

  - `tool <tool-id>` covers the gate's own code (builtin suites, and the 8.4 timeouts, which are constants in the code) and `gate.toml`. All of them are in
    the `tools` subtree of the installed tool (1.6). Installing a new tool therefore invalidates every cached pass.
    There is no separate gate recipe number.
  - The card and base are in the key because the change-dependent suites read `changes/<card>/` and compare against
    the base.
- A cached `pass` returns with `cache.hit = true` once every toolchain that the selected suites need is `verified`
  by the `toolchain-verify` step below (v7.3 revision 3, review PT-01-13 N2: an `absent` toolchain also yields no
  hit, and the cache key has no digest to name it). With the stat
  cache (4.4) that step is fast. Failures are never cached. (v7.3, PT-12-1: v7.2 returned a cached pass before
  verification.) **Cache pointer and misses (v7.4 r4, PT-12 review F12; 16.12).** The pointer `state/gate/<key>.json`
  is written (8.1) only after the job's `result.json` is published (7.2); a kill between the two leaves no pointer
  and the next gate runs. A pointer whose `result.json` is missing, unreadable (16.10 D1), not `pass`, for another
  key or tree, or whose evidence digests do not verify is a **miss**: the gate runs its suites as if no pointer
  existed (never `infra`) and, on a pass, replaces the pointer. No lock guards the cache: two gates of one key may
  both run, and the later pointer rename wins (both name valid passes). PT-12's cache lock (3,600 s acquire) is
  withdrawn.
- **Change-dependent suites** run when `--card` is given and `changes/<card>/change.toml` exists in the tree:
  `fails-on-base`, `mutants` and `default-unchanged` (6.8). They need `--base`. `submit` and `merge` always pass
  `--card` and `--base`.
- **Toolchains are verified as units (v7.3, PT-12-1; coordinator decision 2026-12-03).** The gate job's first step
  after admission is `toolchain-verify`. It runs before the cache lookup and before any suite.
  - The step checks the driver toolchain named in 5.1 with the full PT-07 verification (4.4: every line, the
    required content and no extra file). It checks the Rust toolchain with `rounds toolchain verify rust-1.100.0`.
    It covers only toolchains that some selected suite needs (table below). Each toolchain gets one status:
    - `verified`: the toolchain passed;
    - `absent`: the toolchain cannot be used. For the driver toolchain, 5.1 names no digest or
      `tmp/toolchain/<digest>/` does not exist. For Rust, `tmp/toolchain/rust-1.100.0/` does not exist;
    - `failed`: the directory exists but does not verify. Examples are a missing Wine, `wine-base/system.reg`, MinGW
      program or kit file, a changed byte, an extra file or a `bin/` link outside the manifest (4.4 "Toolchain
      executables"). It is also `failed` when the check cannot finish (an I/O error, or the 600 s limit of 8.4).
  - **`failed` is an infra refusal of the gate.** No suite runs. The job ends with status `infra` and exit 4 (4.1).
    This reading is confirmed (v7.3, coordinator answer to 15.2 item 5): never a pre-job refusal (exit 2).
    It writes a result document with `gate.suites = []` and `gate.toolchain_check` (6.1), plus an `infra_events`
    entry of kind `toolchain-unverified` whose `detail` names the toolchain. Nothing is cached. A failed toolchain is
    never `skipped-missing`. The job does not try to decide which suites could have run without the missing part.
  - **`skipped-missing` covers only prerequisites outside a verified toolchain.** These are an `absent` toolchain
    that a suite needs, and `compare-unavailable` (below). Each such suite gets status `skipped-missing` with a
    `skip_reason` (6.1). The other suites run. The gate is `fail`.

  Today every host program that a suite runs is a `system` line of the driver toolchain (4.4). So a "host tool
  absent" cannot be a separate case: a missing one is a failed verification. A suite that needs a program outside
  both toolchains would need a contract change first.

  | `needs` | Toolchain the suite needs | `skip_reason` when that toolchain is `absent` |
  |---|---|---|
  | `host` | the driver toolchain, if the suite runs `make` or is the builtin `generated`, `gen-parity`, `offline-goals` or `inventory-live` (6.4); otherwise none | `no-driver-toolchain` |
  | `wdk`, `wine`, `mingw` | the driver toolchain (a verified driver toolchain always contains all three, 4.4 required content) | `no-driver-toolchain` |
  | `rust` | the Rust toolchain and the driver toolchain (8.5: the tool-suite `PATH` takes `cc` and `ld` from the driver toolchain's `bin/`; v7.3 revision 3, review PT-01-13 R2) | `no-driver-toolchain` when the driver toolchain is `absent` (also when both are, 6.1); `no-rust-toolchain` when only the Rust toolchain is `absent` |

  So `wdk`, `wine` and `mingw` no longer test parts of the toolchain one by one. They stay in `gate.toml` as
  documentation and for the Wine prefix copy (8.5: the job makes its one copy only when a selected suite has `wine`; all such suites share it, 6.4, v7.3 revision 7).
- **`default-unchanged` until PT-10 lands (v7.3, PT-12-1 note).** PT-12 implements the suite as a call to the hook
  `rounds_core::gate::default_unchanged(job, base_tree, tree) -> Result<DefaultUnchanged, Unavailable>` (signature
  and dispatcher mapping replaced in v7.4 r1, 16.5). Until PT-10
  provides the hook's body, the hook returns `Unavailable`. The suite is then `skipped-missing` with
  `skip_reason: "compare-unavailable"`, `gate.default_unchanged` is `null`, and the gate is `fail`. This affects
  only runs where the change-dependent suites run (`--card` with a `change.toml`). Gates without them are not
  affected. No status lets such a gate pass without the comparison (brief rule 6).

  **What PT-10 provides:** the hook's body. It runs 4.3 `--compare` for profile `default`: the base key built or
  reused, then the compare build under the base key's identity. It is the same code path as `rounds build --compare`,
  inside the gate job, with no separate job; its builds use the 3.3 build sides `scratch/compare/base/` and
  `scratch/compare/candidate/` on the gate job's one Wine prefix and `TMPDIR`, one after another and never
  beside a Wine suite, with the 8.3 b Wine stop after each build (v7.3 revision 8, review PT-01-18 F1). It returns the `compare[]` entry of 6.1 for `default`. The gate maps
  that entry to `default_unchanged` (6.1, 6.8): `declared_gated` from `change.toml`, `differs` copied,
  `candidate_only_profiles` from the two `profiles.toml` files (6.8, v7.3 revision 7), `accepted` by the 6.1 rule. A build failure on either side is suite status `fail`, and the build log is the suite log.
  `compare-unavailable` is not used after that. PT-10's test runs a gate on its three 4.3 trees and expects
  `default-unchanged` to be `pass`, `fail` and `pass` in turn.
- **Writes.** `tmp/runs/<job>/result.json` (kind `gate`), the per-suite logs under `evidence/gate/<suite>/`, the
  `toolchain-verify` report `evidence/gate/toolchain-verify.json` (v7.3: the `toolchain_check` object with every
  failure), and `state/gate/<key>.json` on pass.
- **Exit codes.** 0 pass, 1 fail (`skipped-missing` included), 2 refused (unknown suite or tree; nothing was
  created), 4 infra (a `failed` toolchain (v7.3; v7.2 made a modified toolchain a refusal (2)), disk limit, or a
  recovered crash).

### 4.6 `rounds submit` (PT-16)

```
rounds submit --title <text> [--card <card>] [--path <work-clone>]
   -> {schema:"rounds.submit/1", ref, commit, tree, base_commit, gate_job}
```

Run it inside a work clone, or name one with `--path`. The card defaults to the clone's card. The title is 1–100
characters, a single line.

1. Refused (2) if the clone has unstaged changes to tracked files or untracked non-ignored files. It lists them. The
   agent stages or deletes them; the submission is exactly the index.
2. Writes the index tree. If it equals the base commit's tree, the submission is refused (2) `refused: nothing to
   submit (the index tree equals the base tree)` (v7.3 revision 5, PT-16-1 question 4: every submission has a
   non-empty diff, so its patch ID is defined, 6.5). Then creates one commit on the clone's base. The message is
   this fixed format (v7.3 revision 5, PT-16-1 question 3; the queue, review, gate and native lines of 4.8 belong
   to the merge commit only, because none of them exists yet at submit):

   ```
   <title> (#<card>)

   Rounds-Card: <card>
   Rounds-Base: <base commit, 40 hex>
   Rounds-Submitted-By: <ROUNDS_AGENT, or the token subject after PT-32>
   ```

   `<title>` is the `--title` text as given; it must contain `: ` (refused (2) otherwise, 4.8 step 3). The subject
   line, one empty line and the three trailers in this order, each line ending in `\n`, with no other body. Author
   and committer are `[git] user_name` and the email that 5.1 `user_email_from` names; the dates are the clock's
   (the commit ID is not a reproducibility claim; the tree is the binding).
3. Runs `rounds gate <tree> --base <base-tree> --card <card>`. If the gate does not pass, the exit code is the gate's
   and no ref is written.
4. Under the lock `mirror`:
   1. Allocate `n`.
   2. Write `state/queue-refs/<card>/<n>.json` with state `submitting`, the commit and the gate job.
   3. Push the commit to `refs/queue/<card>/<n>`.
   4. Rewrite the state to `gated`.

   Recovery for a kill between these steps is in 8.3 (e).

The commit is the handoff. No patch file is made.

**Legacy queue close-out (v7.3 revision 5, PT-16-1 question 1; PT-16 scope item "imported or closed out").** The
tool never reads or writes `tmp/qualification-queue/` (nor `tmp/lanes/`); there is no importer. A legacy handoff is
a patch, a recorded tree and a Markdown note whose gate evidence and review were not produced by the tool, so
nothing in it can be bound to a `rounds.review/1` or gate record without trusting free text. The close-out rule is:

1. **Freeze point.** The first live `rounds merge` (PT-17) is the freeze point. Before it, the coordinator resolves
   every legacy handoff that is not yet merged on the legacy route (X01 applying a reviewed patch to `W/src`):
   merge it there, or mark it superseded or abandoned on its card. After it, X01 applies no legacy patch (no
   coexistence on `main`, like D9 for slots).
2. **Resubmission.** A legacy change still wanted after the freeze point is resubmitted by an agent of its card:
   `rounds work start`, `git apply --index` of the legacy patch in the work clone (after checking its recorded
   SHA-256), resolving any conflict as ordinary work, then `rounds submit`. The gate runs fresh and the change needs
   a new `rounds review` on its new tree; the reviewer may cite the legacy review in the findings. A legacy review
   never counts for 4.8.
3. **Record.** The coordinator lists each legacy queue directory with its outcome (`merged <commit>`,
   `resubmitted refs/queue/<card>/<n>`, `superseded by …`, `abandoned`) in a card comment on the PT-16 card. The
   directories themselves stay untouched until PT-43 archives or removes them with owner review (13, wave 7).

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
     - A rebased diff that is empty has no patch ID and is `changed diff` too (v7.3 revision 5, 6.5).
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
  1. Admission and slot lease (8.6; one decision under `scheduler`: the job is admitted only with a **leasable** slot
     (16.11 D2: `free` or `needs-reset`; a run leases with reset, so step 4 resets a `needs-reset` slot), one of `c01`..`c04`, all in the tool's
     custody, 10.2, which is marked `leased` to it at once; v7.4 r3, 16.11 D2; "leasable" v7.4 r4).
  2. Slot lock: the process that runs the job takes `slot-<slot>` `LOCK_NB` (8.2) before any other step.
  3. Artifact (`build`), holding the slot lease (8.2 allows waiting for `artifact-<key>` while holding `slot-<slot>`).
  4. Child reset, or snapshot restore (a reset always when the slot was `needs-reset` at admission: `reset = true`).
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
rounds queue refs [--card <card>] [--all]  -> {schema:"rounds.queue-refs/1", refs:[..], exit_code: 0}   (PT-16; v7.3 revision 5)
```

- **`queue refs` (v7.3 revision 5, PT-16-1 question 2; corrects PT-16-1, which used `queue list` and a bare
  `queue`).** `queue` and `queue list` are the scheduler's job queue (PT-22, `rounds.queue/1`) and do not list
  queue refs. `queue refs` lists the handoffs of 4.6. It reads `state/queue-refs/`, `state/reviews/` and the
  `tmp/runs/<job>/result.json` of the listed jobs under no lock (each file is written atomically, 8.1), works
  without `serve`, and may be called by every role (5.2). Each element of `refs` is

  `{record: <rounds.queue-ref/1, 3.2, verbatim>, latest_review: {review_id, verdict, reviewer_agent} | null,
  native: [{job_id, status: str | null}], merge_status: str | null}`

  `latest_review` is the highest-numbered review record for exactly `record.tree` (a review of another tree is
  never shown as this ref's); `native` follows `record.native_jobs` in order, with each job's result `status`, or
  null while it has no result; `merge_status` is the status of `record.merge_job`'s result, or null. Refs are
  ordered by card, then `n`, ascending. Without `--all`, refs in the states `merged` and `withdrawn` are omitted.
  `--card` keeps one card's refs; an unknown card gives an empty list. The text form prints one line per ref:
  `<ref> <state> gate <gate_job> review <verdict|-> native <status,...|-> merge <status|->`. Exit 0, or 64 for bad
  arguments.

- A cancelled waiting job is removed. Its `state/queue/<job>.json` is replaced by a `cancelled` line in `audit.jsonl`,
  and no result is written. Under `scheduler`, the audit line is appended (and synced) first and is the commit
  point; the queue file is removed after it. Recovery removes a queue file whose job has such a line (v7.3
  revision 3, PT-22-1, as implemented).
- A cancelled running job stops at the next step boundary. It ends as `infra` with the infra event `cancelled`, after
  evidence collection. A marker written after its last step is still seen at end step 1, under `scheduler`; a cancel
  after that is refused `finished` (v7.4 r5, 16.11 D5).
- v7.4 r3 (PT-22-1 review D1–D11): element shapes, `queue_seq` and the dispatch order, the cancellation line and
  marker, priority semantics and slot states after a job are in 16.11.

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
  - v7.4 r1 (PT-27-1): per-attempt classification, evidence names, `boot.json` and recovery are in 16.2.
- **`slot define`** (PT-29) runs `rounds host slot define <N>` (aiswarm uses the `--slot <slot> --job <id>` form,
  16.1; v7.4 r3, nit 6), which redefines the shut-off slot domain
  with the current domain XML (3.4, including the runner channel) and keeps its UUID, as the deployed tool's
  redefine does. It is a job of kind `child` (`action: "define"`) and needs custody.
  Owner 2026-12-07 / #571: under the existing define authorization and locks, discard any child before redefining and record its ID as `child_released` in the define evidence and result.
- **Quarantine.** A slot in `quarantined` refuses leases until `quarantine-release`. That command records the reason,
  agent and time in the slot record and in `audit.jsonl`. Before release, under the slot lock,
  check any paint disposition for the quarantined job (§16.8); refuse (2) if kept, unresolved or unreadable.
- **Host admission.** `host-admission resume` reopens admission after a host-wide stop (8.8).
- **Custody.** `custody take` and `custody show` are defined in 10.2. `child reset|start|stop|runner-check`, `slot define`,
  `base build|publish` and `run` are refused (2) until custody has been taken: `refused: custody not taken (10.2)`. The read-only
  `child status` and `slot status` work without custody.

### 4.12 `rounds base` (PT-18, PT-29)

```
rounds base build --recipe <name> [--publish] [--no-wait]   (coordinator)   recipe from config/bases/<name>.toml (1.6); --no-wait v7.4 r4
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

v7.4 r1 (PT-29-1): the recipe schema `rounds.base-recipe/1`, what the build sets and checks, `base.json`, the
recorded-base rule, `rounds.base-list/1` and the single-slot host define are in 16.1.

`base build` runs on the builder domain `c00`, which borrows c01's mdev (as in the installed tool). It is refused (2)
unless custody is taken. It needs **all four slots c01–c04** idle (not leased to any job) with their domains shut off
(v7.4 r3, review PT-01-24 A1): the scheduler admits the base job only when all four are leasable (16.11 D2) and
marks all four `leased` to the base job for its duration, so no run job takes a slot meanwhile; the host refuses
(2) when any slot domain is not shut off, and that refusal ends the job `infra` with each slot returned to its
admission state (16.11 D12; v7.4 r5, review PT-01-26 S1). Leasing a `needs-reset` slot is allowed: `base` leases
without reset (16.11 D2 "Leasable"). **Waiting (v7.4 r4, review PT-01-25 B2).** Without `--no-wait`, `base build`
runs in the CLI process and is refused (2) with one of the three in-process refusal texts of 16.11 D2 (`slot <slot>
is <state>`, `slot <slot> is wanted by waiting job <job-id>`, `admission <reason>`; `<slot>` the first of
c01..c04 refused) unless all four are leasable at once (16.11 D2, in-process rule). With `--no-wait` it is queued
like any job (4.0 "Waiting"; `serve` must run) and waits with `last_reason` `no-slot`; as the head of line for
slots it is passed by no later slot job, so slots drain to it (16.11 D6). Queueing is the only way to wait, because
an in-process waiter has no queue position and freed slots would go to queued run jobs first. While a `base` waits,
the coordinator stops running slot domains with an in-process `rounds child stop <slot>`, which is never ordered
against the queue (16.11 D2, v7.4 r5) and so is admitted on a free slot the base is draining. The host holds `ledger.lock` for the whole
build, as deployed (16.1 "Parent"). In the deployed tool an open round excluded every slot during a build
(`vgpu_rounds.py:816–817`); the four leases replace that exclusion.

The base build writes `base.json` on Edi, including `recipe_sha256`, `components` and `runner_tool_id`. It also writes
a kind `base` result on aiswarm. The memory rule stays: `currentMemory` equals `memory`, and the balloon device has
statistics on (3.4).

### 4.13 `rounds result` (PT-34)

```
rounds result show <job> [--candidate <commit>]
rounds result diff <job-a> <job-b> [--candidate <commit>]   -> {schema:"rounds.result-diff/1", tests:[{name, a, b}], binding:{..}, judged:[..]}
rounds result post <job> [--card <card>]  (coordinator, and the tool itself; agents never post result comments by hand)
rounds result verify <job>                -> schema check plus every evidence digest; 0 or 3
```

- `post` writes one generated comment through `t3-kb` on the card (7.3) and attaches `result.json`. It is refused (2)
  for a run result without a binding block, unless its status is `infra` or `quarantined` with every test `not-run`
  (6.1 "Run status" check 2, 6.3, 16.6; v7.4 r9, review PT-01-30 nit 1).
- v7.4 r9 (PT-34-4 review F4): `--candidate` names a commit (16.6 "Ancestry"), never a work-clone path. v7.4 r10
  (review PT-01-31 S2): `diff` compares the two stored binding blocks first and then annotates both sides against the
  same candidate (16.6).
- v7.4 r3 (PT-34-1 review D1–D9): reader strictness, the board argv and target, exit codes for unknown, pending,
  kept and removed jobs, rehearsal roots and the ancestry candidate are in 16.10.
- `show` of an unfinished job prints the pending document and exits 7.

**`result diff` fields (v7.3 revision 3, PT-34-1).**

```
{schema:"rounds.result-diff/1",
 a: {job_id, kind, status}, b: {job_id, kind, status},
 tests:   [{name, a: str|null, b: str|null}],
 binding: {a: object|null, b: object|null} | null,
 judged:  [{name, a: [judged_line..]|null, b: [judged_line..]|null}],
 exit_code: 0}
```

- The compared items are `run.tests` for `run` results and `gate.suites` for `gate` results, matched by `name`;
  other kinds compare no items (`tests: []`, `judged: []`). Two results of different kinds are refused (2).
- `tests` lists every name whose `status` differs, in code-point order of `name`; a side without the item is `null`.
- `judged` lists every run test whose `judged_lines` array (6.1) differs, with both whole arrays (`null` for a missing
  test); gate suites have none.
- `binding` is `null` when both binding blocks are equal (both null included), otherwise the two blocks in full.
- The verdict is informational: `diff` exits 0 whenever both results read and validate, and 3 (as `verify`) when
  either fails schema validation.

**`result post` (v7.3 revision 3, PT-34-1).**

- The card is `--card`, else the result's `caller.card`; with neither it is refused (2) `refused: result has no
  card`. `serve`'s retry uses the card recorded in the post record (below).
- Two board calls, in this order: the comment (7.3), then the attachment `result-<job-id>.json` (kind `text`, the
  exact bytes of `result.json`). Each has the 60 s limit of 8.4.
- **Post record** `tmp/state/posts/<job-id>.json` (3.2), written atomically (8.1) before and after each call:
  `{schema:"rounds.post/1", job_id, card, result_sha256, comment: "pending|started|done", attachment:
  "pending|started|done", attempts: int, last_error: str|null, updated_utc}`. A step is set `started` before its call
  and `done` after it returns success.
- **Retry without duplicates.** A step recorded `done` is never repeated. A step recorded `started` (a timeout or a
  kill during the call, which may have landed) is first checked by reading the card (`t3-kb` card read, 60 s): the
  comment counts as done when a comment on the card has the same first line (`rounds <kind> <job-id>: …`); the
  attachment counts as done when an asset named `result-<job-id>.json` exists. Only otherwise is the call repeated.
  `result_sha256` must equal the current `result.json` digest; a mismatch is `internal` (70), since results are
  never rewritten.
- **Output.** Success prints `{schema:"rounds.result-post/1", job_id, card, comment: "posted|already-present",
  attachment: "posted|already-present", attempts, exit_code: 0}` (`already-present`: found by the check above,
  or recorded `done` before this call). A board failure or timeout exits 4 with an error document (4.0, `detail:
  {step: "post-comment"|"post-attachment", timeout_s}`); the post record keeps the state for the retry.
- **Retry by `serve` (PT-34, after PT-22).** `serve` retries every post record that is not `done` in both steps, every
  10 minutes, for at most 24 hours from the first attempt; then it leaves the record with `last_error` and reports it
  in `rounds status`. The run status never changes (8.4). A job finished with `--no-post` has no post record.
  Retries run on one `serve` worker thread, never on the dispatch thread (16.11 D11); each takes `post-<job-id>`
  `LOCK_NB` and, when it is held, leaves that record to the next retry (v7.4 r5, review PT-01-26 nit 4).

### 4.14 `rounds gc` (PT-33): retention by reference (decision D7)

```
rounds gc [--apply] [--report]
```

- Without `--apply`, `gc` prints the removals it would make and the reason for each. With `--apply`, it removes them.
  `--report` with `--apply` is refused as a usage error (64) (v7.3 revision 10, review PT-01-20 N4).
- **Locks and writes (v7.3 revision 9, PT-33-1 question 3; locks qualified in revision 10, review PT-01-20 F3).**
  `gc` without `--apply` (the dry run) and `gc --report` are read-only: they take no lock except `ledger` around
  their one `audit.jsonl` append (8.1), and never `scheduler`, `mirror` or `toolchain`; they read `ledger.jsonl`
  without a lock (8.1); they run no recovery (8.3), read the board but write nothing under `tmp/` except the
  command's `audit.jsonl` line (no `state/cards/` file, no `card-done` line), and report a card whose column reads
  `done` as Done for the plan. Their output is advisory; `--apply` computes its own plan. Test: a dry run beside a
  dead job leaves `ledger.jsonl` and `tmp/jobs/` byte-identical and does not wait for a held `scheduler`. Mutant:
  the dry run taking `scheduler` (it then waits on a held lock).
- **`gc --apply` and `scheduler` (v7.3 revision 10, review PT-01-20 F1, coordinator decision).** `gc --apply` reads
  the board first, holding no lock. Before each card's read it notes the highest ledger `seq` (read without a lock,
  8.1); that number becomes the card's `boundary` if the read sees `done`. Then it takes `scheduler` (8.2, 30 s)
  and runs recovery, as every `scheduler` user does. While still holding `scheduler`, it computes the plan from the
  ledger, `tmp/jobs/` and the board reads, appends its `card-done` lines and, for each planned removal of a path
  under `tmp/` other than a toolchain (run directories, artifacts, clean work clones, gate pointers), appends the
  `removing` line and removes the path. Then it releases `scheduler`. Every later removal appends its `removing`
  line only under the lock that guards it, right before it acts: a WIP ref under `mirror`, after reading
  `tmp/jobs/`, `state/queue/` and `state/gate/` again and keeping any ref whose tree a job directory, a queued job
  or a gate pointer now names (for a job directory or a queued job, its `inputs.tree` or its non-null
  `inputs.base_tree`, so a queued `--compare` naming a WIP base keeps that ref; v7.4 r8, review PT-01-29 nit 5, 16.3); a toolchain under `toolchain`, after the item 8 read of `tmp/jobs/` ("Toolchain
  removal"; with `toolchain` held, no toolchain `removing` line is written); a snapshot through `rounds host`,
  which records it in the Edi ledger. No `removing` line is therefore left for a removal the run did not make, and
  rule (a) of 8.3 completes only removals that were decided under their own lock (v7.3 revision 11, review
  PT-01-21 F1). It never holds `scheduler` across a board read, a git command or an Edi call (8.2). Test: with
  `toolchain` held by a stub import, `gc --apply` writes no toolchain `removing` line, and the next recovery pass
  removes no toolchain. Test: a job admitted after `gc --apply` releases `scheduler` and before its ref removals,
  naming a planned WIP ref's tree, keeps that ref. Mutants: toolchain `removing` lines appended under `scheduler`
  (the recovery then removes the toolchain); no re-read under `mirror` (the ref is removed).
- **v7.4 r1 (16.3).** The ref and toolchain removals are decided and made while `scheduler` is held (ref phase:
  `scheduler` then `mirror` `LOCK_NB`; toolchains: `scheduler` then `toolchain` `LOCK_NB` and a rename), artifacts
  only with `artifact-<key>` `LOCK_NB` and after re-reading `job.json` `artifact_keys`, the boundary is the largest
  `boundary`, and a moved `main` skips artifact removal. 16.3 governs where the bullets above differ.
- Only paths and refs named in `state/ledger.jsonl` are touched. It acts on exact paths only, with no globs.
- There is **no age-based retention**. Retention follows references only.

**At job end (not `gc`).** Everything the job does not need is removed at once by the job itself:

- `scratch/`, with its build trees, Wine prefix, clones and copies;
- `tmp/jobs/<job>/`.

**What remains.** `tmp/runs/<job>/` (result and evidence), artifacts, reference captures, snapshots, WIP refs and work
clones. Each is kept while at least one *live reference* holds it. A live reference is one of:

1. a non-Done card, held through any of:
   - a result posted to that card (7.3);
   - the caller card (`caller.card`) of an open job (item 2) or of a finished job whose `tmp/runs/<job>/` still
     exists; there is no time window, so "recent" means no more than that (v7.3 revision 9, PT-33-1 question 1);
   - a queue ref of that card that is not `merged` or `withdrawn`;
   - a review record of a tree of such a queue ref;
2. an open job: queued, admitted or running, or any job whose `tmp/jobs/<job>/` still exists (dead and not yet
   recovered, finishing, or kept after a failed Wine stop, 8.3 b; v7.3 revision 6, review PT-01-16 F2): its
   `tmp/runs/<job>/` is never removed while that directory exists;
3. for an artifact: a kept run that used it; or a live snapshot;
4. for a snapshot: its artifact being kept *and* its base being live in the Edi ledger;
5. for a reference capture: a kept run that used it;
6. for a WIP ref: a kept run or a gate pointer naming its tree. A kept run names its result's `inputs.tree` and its
   non-null `inputs.base_tree`, as a live or queued job does (16.3), so a kept `--compare` or `default-unchanged`
   result can be re-run (v7.4 r10, PT-01-32 Q1). Kept runs are read by the plan only. The `gc --apply` re-read
   under `scheduler` and `mirror` reads live and queued jobs and gate pointers (16.3), not `tmp/runs/` (review
   PT-01-33 S1);
7. for a work clone: its card not being Done, or the clone holding unsubmitted changes;
8. for a driver toolchain: a kept artifact built with it (a rebuild and `--verify-repro` of that key need it),
   being named in 5.1, or having been imported by a `toolchain import` job whose `caller.card` is not Done (its
   result names the digest; v7.2 revision 3, F6, PT-33). An import with `caller.card` null has no such reference, so
   the coordinator imports with `ROUNDS_CARD` set to the card that will name the digest in 5.1.
   **An uncleaned job (v7.3 revision 4, PT-15-5 review F3).** Every directory `tmp/jobs/<job>/` that still exists,
   in any state (running, dead and not yet recovered, finishing, or kept after a failed Wine stop), references the
   toolchain named in its `inputs.toolchain`: read from `tmp/jobs/<job>/job.json`, else from
   `tmp/runs/<job>/logs/job.json` (end steps 2–3), else from the pending envelope in the job's ledger `intent`. A job
   directory whose digest cannot be read that way references every toolchain, so that `gc --apply` removes no
   toolchain in that run (it reports why). `gc` reads `tmp/jobs/` after it has taken `toolchain` (4.14 "Toolchain
   removal"). Cleanup needs the toolchain only while a Wine process of the job lives (8.3 b "Wine stop"); this
   reference keeps it for that case.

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
  board from 5.1 `[board]`). `gc --apply` records `{card, column, read_utc}` in `state/cards/<card>.json`; the dry
  run and `--report` record nothing (above; v7.3 revision 10, review PT-01-20 F3).
- The card is Done when its column is `done`. On that first observation, `gc --apply` appends a ledger line
  `card-done` (3.2: `kind` `card`, `id` the card number, `ts` = the read's `read_utc`, `boundary`).
- A card with a `card-done` ledger line counts as Done from then on for every entry at or below its boundary
  (below), even if it is later reopened. A reopened card creates fresh references through new jobs.
- **Reopening and later Done cycles (v7.3 revision 9, PT-33-1 question 1).** Reopening is not recorded; it shows only
  as new references. The `boundary` field of the card's latest `card-done` line (3.2) is its **boundary**: the
  highest ledger `seq` before the board read that saw it Done, so an entry appended during or after that read is
  never below it (v7.3 revision 10, review PT-01-20 F1). Whatever the card holds
  through ledger entries at or below the boundary (a job by its `intent` `seq`, every other entry by its `created`
  `seq`; results, reviews and queue refs through the job or ref they belong to) is released for good and is never
  held by that card again. Whatever it holds through entries above the boundary is held as by a non-Done card until
  `gc --apply` reads the column `done` again, appends a new `card-done` line and so moves the boundary. A new
  `card-done` line is appended only when the card holds at least one entry above its boundary; otherwise a further
  read of `done` appends nothing. Test: card done (line 1), a new job for it, `gc --apply` keeps that job's run,
  card done again, `gc --apply` appends line 2 and removes it; a third `done` read appends nothing. A `created`
  line appended for the card between the board read and the `card-done` append is above the boundary and is kept
  (v7.3 revision 10, review PT-01-20 F1). A `created` line appended while the board read is in progress (a stub
  `kb_get_card` that appends one before replying) is above the boundary and is kept (v7.3 revision 11, review
  PT-01-21 N1). Mutants: the boundary kept at the first `card-done` line (the new run is
  never removed); the card treated as Done for every entry once it has any `card-done` line (the new run is
  removed while the card is open); the boundary taken as the `card-done` line's own `seq` (the entry created
  between the read and the append is then removed); the `seq` noted after the board read (the entry created
  during the read is then removed).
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
toolchains named in 5.1, and every `nvos-inputs` snapshot (v7.3, 4.17). `tmp/migration-helpers/` is not in the ledger, so `gc` cannot see it (3.1).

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
| `rounds status` | any | Slots (state and custody), queue summary, admission numbers and disk (PT-22), and `attention` (PT-15, v7.3 revision 6, review PT-01-16 F3): with `--json`, `{schema:"rounds.status/1", …, attention: [{kind, id, path, reason, detail: object\|null}], exit_code: 0}`, one element per ledger entry that ends in `failed` with `keep = true` (`reason` `"kept"`, `detail` the ledger `detail`, which is null for kinds other than `job`) and per job that recovery left with `internal` (`reason` `"internal"`, `detail` `{message}`), ordered by `kind`, then `id`. Recovery records nothing durable for such a job, so `status` finds it itself (v7.3 revision 7, review PT-01-17 N6): it classifies, read only and without taking any lock but a `LOCK_NB` test, each `tmp/jobs/<job>/` whose `job.lock` is free by the rules of 8.3 b, and lists those that classify as `internal`; `message` is the classification's reason text. The `LOCK_NB` test takes `job.lock` for a moment and releases it at once (v7.3 revision 8, review PT-01-18 N3). Other commands can see that moment, and each effect is transient and fail-safe: a concurrent recovery treats the held lock as a live owner and skips that job for this pass only (8.3 b); a concurrent `rounds recover --retry` may be refused (2) once with `job lock held` (4.16), and can be repeated; a concurrent `result show` may report the job pending (7) once (7.2). `status` never changes a job's files and never keeps `job.lock`, so the test is harmless. `path` is the entry's ledger path. PT-22 adds the other members; until then the document has only `schema`, `attention` and `exit_code`. |
| `rounds self install <commit>` | coordinator | **PT-12.** A job of kind `self`: builds the tool from the commit (both targets), copies the configuration (1.6) into `tmp/tool/<tool-id>/`, and switches `current`. It writes a `self` result. |
| `rounds self deploy-host` | coordinator | Copies the current Linux binary to Edi (`/usr/local/libexec/rounds/<tool-id>/`), verifies its digest there, and switches the Edi `current` link. |
| `rounds serve` | system | The daemon (see the split below). Listens on `tmp/state/rounds.sock` (mode 0600). One instance; it holds the lock `serve`. |
| `rounds serve stop` | coordinator | Drains and stops `serve` (v7.3 revision 3, below). Refused (2) when `serve` is not running. |
| `rounds recover --retry <job-id>` | coordinator, owner | **PT-15** (v7.3 revision 5, coordinator decision on 15.2 O3). Releases a job kept after a failed Wine stop (8.3 b): one more Wine stop and, on success, the remaining end steps. Below. |
| `rounds mcp` | system | MCP stdio adapter (decision D2). It exposes every command of section 4 except `host`, `serve` (including `serve stop`), `mcp` and `recover` (v7.3 revision 6, review PT-01-16 F7: run by hand in the CLI) as an MCP tool named `<command>_<sub>` (for example `work_start`, `build`, `result_show`), with a JSON Schema per tool generated from the grammar here, and returns the same JSON documents. It forwards to `serve` and is refused (2) when `serve` is not running. |
| `rounds host <...>` | Edi only | 10.1 |

**`serve` is delivered in parts:**

- **PT-22** delivers `serve`: the socket, the scheduler (queue, admission, slot leases), recovery at start (8.3), and
  the `[[schedule]]` runner. `[[schedule]]` entries in 5.1 are commands that `serve` runs daily at a fixed UTC time,
  as the coordinator role. A scheduled job enters the same queue and passes the same admission (8.6) as a job
  submitted with `--no-wait`; `repro-main-default` is never a cache hit (4.3, v7.3 revision 7).
- **PT-08** adds the schedule entry for the repro check, `rounds build main --profile default --verify-repro`.
- **PT-33** adds the schedule entry `gc-daily` (`rounds gc --apply`).
- **PT-30** adds the Xid watcher (8.8), which runs inside `serve` while any job holds a slot.
- **PT-34** adds the retry of failed result posts.
- **PT-32** adds credentials (the Edi SSH key), role tokens and their authentication on the socket.
- Before PT-32, `serve` runs as root like the CLI, and the socket accepts the caller's environment identity.

**`serve` protocol and lifecycle (v7.3 revision 3, PT-22-1).**

- **Socket framing.** One request per connection on `tmp/state/rounds.sock` (mode 0600). The client writes one
  JSON object on one line, UTF-8, ending with `\n`, at most 1 MiB including the newline:
  `{"schema":"rounds.serve-request/1","caller":{"role","agent","card"},"argv":[str,...],"json":bool}`.
  `caller` follows 4.0 "Caller identity" (from the client's environment before PT-32; PT-32 replaces it with a
  token field). `argv` is the command's arguments after the global options, as given (for example
  `["queue","cancel","<job>"]`). `serve` reads it with a 10 s deadline, parses `argv` with the same parser as the
  CLI (`rounds-core::args`), and answers with one line, then closes:
  `{"schema":"rounds.serve-response/1","exit_code":int,"document":object|null,"stderr":str}`. `document` is exactly
  the object the CLI prints with `--json` (4.0), `stderr` the human stderr text (at most 64 KiB). The client prints
  `document` (or the summary without `--json`), writes `stderr` and exits with `exit_code`. A request that is not
  valid JSON, is too long, or times out gets `exit_code` 64 with an error document and is not audited as a command;
  every parsed request is audited (`audit.jsonl`) by `serve` with the caller it carried. `serve` handles at most 16
  connections at a time; further connections wait in the listen backlog.
  With `"progress":true` in the request, `{"schema":"rounds.serve-progress/1","stderr":str}` lines precede it (#588).
- **Commands over the socket** (PT-22): `queue list|priority|cancel`, job submission with `--no-wait` (4.0; refused (2)
  when `serve` is not running, a cache hit included, v7.3 revision 7), and `status`. Others are added by their cards (PT-32 `mcp` forwarding, PT-34 none: post retries are internal).
- **Start.** `serve` takes the `serve` lock (`LOCK_NB`; held → refused (2)), takes `scheduler`, runs recovery (8.3),
  releases `scheduler`, removes a leftover `rounds.sock` (the lock proves no other `serve` owns it), binds, then
  sets mode 0600 before accepting.
- **Stop.** `rounds serve stop` (coordinator) sends a request with `argv` `["serve","stop"]`: `serve` stops admitting (waiting
  jobs stay in `state/queue/` with their order), waits until no job it runs is running, removes `rounds.sock`,
  releases `serve` and exits 0. The client waits for that answer without a deadline; it prints
  `{schema:"rounds.serve-stop/1", drained_jobs: int, exit_code: 0}`. An interactive `serve` also stops this way
  on stdin EOF.
- **SIGTERM and other signals (1.4 forbids `sigaction`/`signalfd`, and none is added).** `serve` installs no
  handler, so SIGTERM from a service manager terminates it at once with the default action. This is a designed
  path, not an error: every state `serve` keeps is written atomically and recoverable (brief rule 7). The
  consequences are fixed: jobs `serve` was running end at the next `serve` (or any `scheduler` user) start through
  recovery, 8.3 b, as `infra` with `tool-recovered`, and their step process groups are killed there
  (`orphan-killed`); waiting jobs keep their `state/queue/` files and order; slot leases are released by recovery's
  `slot-lease` hook (8.3 f); the socket file is replaced at the next start. Planned stops use `rounds serve stop`
  first; SIGTERM is for when draining is not wanted.

**`rounds recover --retry` (PT-15; v7.3 revision 5, coordinator decision on 15.2 O3).**

```
rounds recover --retry <job-id>     (coordinator, owner)
   -> {schema:"rounds.recover/1", job_id, outcome: "released"|"kept", case: 1|2,
       wine_stop: {ran_wineserver: bool, exit_code: int|null, cause: str|null, processes: [{pid, comm}]},
       result: {path, sha256} | null, retries: int, exit_code}
```

The Wine branch below releases a job whose ledger entry ends in `failed` with `keep = true` and `detail.reason = "wine-stop"` (3.2,
3.3, 8.3 b). It is a non-job command: it creates no job, it runs in the CLI process (not over the `serve` socket),
and it is audited like every command. It is the only command that acts on such an entry; recovery never does.

1. **Arguments.** A `<job-id>` that does not match the job ID regex of 2 is a usage error (64).
2. **Locks (8.2).** Take `scheduler` (30 s, then 4) and run recovery (8.3) as every `scheduler` user does; recovery
   skips the kept entry. Keep `scheduler` for the whole command, as recovery does for its own Wine stop. Then open
   `tmp/jobs/<job-id>/job.lock` **without `O_CREAT`** and take it with `LOCK_NB`: held is refused (2) `refused: job
   lock held`; `ENOENT` is allowed (a job killed in end step 5 has none). `job.lock` is taken only with `LOCK_NB`,
   so it closes no wait cycle (8.2). `ledger` is taken only around each append. No other lock is taken: not
   `mirror`, not `toolchain` (the toolchain is only opened and verified, and `gc` keeps the toolchain of every
   uncleaned job, 4.14 item 8), and no `artifact-<key>`. Wine takes no `slot-<slot>` lock; the paint
   branch below is the sole exception.
3. **Refusals (2), nothing changed.** The ledger's latest line for the job's entry (kind `job`) is not such a
   `failed` line (`refused: <job-id> is not a job kept after a failed Wine stop`; this covers an unknown ID, a
   finished job, a kept entry of another kind or reason, and an entry already released); `tmp/jobs/<job-id>/`
   does not exist (`refused: tmp/jobs/<job-id> is missing`; the entry stays listed in `status`, and the
   coordinator reports it on the card); the role is not coordinator or owner.
4. **Classify the Wine job** the job by 8.3 b: case 1 (`tmp/runs/<job-id>/result.json` exists) or case 2
   (`tmp/runs/<job-id>/logs/job.json` exists in state `done:*`). A kept job is always one of the two, because the
   Wine stop is end step 3 (3.3). Anything else, or an unreadable `job.json`, is `internal` (70) with nothing
   changed.
5. **Unfinished stop step.** If the job's current journal (3.3) ends with a `spawning` or start line of a step named
   `wineserver -k` or `wine-stop-retry` without its end line (a job end, recovery or retry killed during the `-k`;
   v7.3 revision 6, review PT-01-16 F1), stop that group first,
   with the group rules of 8.3 b case 4 step 1 (proof by `ROUNDS_STEP` marker; no proof is `internal` (70),
   nothing else changed).
6. **Wine stop.** Run the procedure "Wine stop" of 8.3 b once, unchanged: `P` is `tmp/jobs/<job-id>/scratch/wine`;
   the `-k` step, if it runs, gets the job's `WINEPREFIX=<P>`, `HOME=<scratch>/home` and `TMPDIR=<scratch>/tmp`
   (8.5) and the toolchain `inputs.toolchain` of the job's pending result envelope; its `spawning`, start and end
   lines go to the job's current journal (3.3) with the step name `wine-stop-retry`, so that step 5 of a later
   retry finds an interrupted one.
7. **Done.** Remove `scratch/`. Case 2: write `tmp/runs/<job-id>/result.json` from `logs/job.json` (3.3 end step 4,
   read back from disk; the result is the job's own, with no event added, because `logs/job.json` is final). Case 1:
   the existing `result.json` is never rewritten. Then append `removing`, remove `tmp/jobs/<job-id>/` and append
   `removed` under the 3.3 "One `removed` per entry" check. `outcome` is `released`, `result` names the result file
   and its SHA-256, exit 0. `status` no longer lists the entry.
8. **Failed** (cause `toolchain-unverified`, `kill-timeout`, `server-alive` or `scan-error`): nothing under
   `scratch/` or `tmp/jobs/<job-id>/` is removed. Append one more `failed` line with `keep = true` and the new
   `detail` (cause, digest, processes and message of this attempt; `retries` = the previous line's `retries` + 1).
   `outcome` is `kept`, `result` is null, exit 4 (4.0: the command's output object, not an error document). The
   entry stays kept and listed in `status`; recovery still skips it.

A kill at any point is safe: before step 7's `removing`, the entry still ends in a kept `failed` line and the job is
in case 1 or 2 again (step 5 handles a killed `-k`; a removed `scratch/` makes the next stop a no-op at its
step 1); after `removing`, rule (a) of 8.3 finishes the removal (a missing `result.json` in case 2 cannot occur
there, because step 7 writes it before `removing`). Hand action is limited to what the tool may not do: stopping a
Wine server reached only through another `TMPDIR` (cause `server-alive`), or restoring the toolchain by importing
the same digest again (cause `toolchain-unverified`); the coordinator then runs the retry. The coordinator never
removes `tmp/jobs/<job-id>/` by hand (the interim procedure of revision 4 is withdrawn).

**Paint retry (case 4).** A job ledger entry ending in `failed` with `keep = true` and
`detail.reason = "paint-retained"` selects this branch before the Wine-specific refusal. Shared
authorization, job-directory and lock checks still apply. Run §8.3 case 4; only this branch lets
the existing `slot-lease` hook take `slot-<slot>` with `LOCK_NB` under the scheduler and job locks.
A held slot lock is refused (2) before paint readback. The hook uses the existing journal and
§16.8 custody and deadline checks.

```
{schema:"rounds.recover/1", job_id, outcome: "released"|"kept", case: 4,
 result: {path, sha256} | null, retries: int, exit_code}
```

Omit `wine_stop` and its fields for paint. `retries` is the prior explicit retry count (default
zero) plus one. On `HookOutcome.keep = true`, append the kept failure with that count and return
`outcome: "kept"`, `result: null`, exit 4 as this response object. Otherwise finish case 4 and
return `outcome: "released"`, the published result path and digest, and exit 0. Release here
means job finalization; slot quarantine release still uses §4.11.

*Tests PT-15 adds* (offline, in `rounds-core` and `rounds-cli`, with the fixtures and `/usr/bin/wineserver`
conditions of the 8.3 b Wine stop tests; the kept job is made by that section's `server-alive` test):

- **released from case 2:** stop the test's server with its own `TMPDIR`, then retry: exit 0, `outcome`
  `released`, `wine_stop.ran_wineserver` false (the prefix scan is empty), `result.json` byte-equal to the one a
  case 2 recovery writes from the same `logs/job.json`, `tmp/jobs/<job-id>/` gone, the entry ends `failed, removing,
  removed`, `status` no longer lists it, and the next recovery pass appends nothing;
- **released from case 1:** a kept job whose `result.json` existed: its SHA-256 is the same before and after, and
  no `result.json` write happens;
- **still failing:** retry with the server still alive through the other `TMPDIR`: exit 4, `outcome` `kept`,
  `wine_stop.cause` `server-alive`, one new `failed` line with `retries` 1 (a second retry gives 2), directory and
  `scratch/` untouched, and a recovery pass still skips the entry;
- **refusals:** an unknown job ID, a finished job, a `keep = true` entry of kind `work`, a kept entry whose
  directory is missing, a held `job.lock`, role `worker`: each exit 2 with the ledger unchanged; a malformed ID
  exit 64;
- **kill points** (`SIGKILL` at each boundary, as the kill tests of 13.1): after the `-k` spawn (the next
  retry stops the group in step 5 and completes), after the `-k` spawn **in a case 2 job** (the interrupted group
  is found in `logs/steps.jsonl`; v7.3 revision 6, review PT-01-16 F1), after the `scratch/` removal (the next retry finds no
  `scratch/wine` and completes), after `result.json` (the next retry is case 1), after `removing` (recovery appends
  exactly one `removed`).

Mutants: a retry that acts on an entry that is not a kept Wine-stop entry (caught by the refusal tests); a retry
that rewrites an existing `result.json` (case 1 test); a retry that treats `wineserver -k` exit 1 as done without
the prefix scan (still-failing test); a retry that appends `removed` without `removing`, or a second `removed`
(kill-point tests); a retry that reads only `tmp/jobs/<job-id>/steps.jsonl` (the case 2 kill-point test; v7.3
revision 6).

### 4.17 `nvos` (PT-40, PT-41)

This is a separate binary in the same workspace. It uses the same global options, the same exit-code table (4.1) and
the same caller identity rules.

```
nvos catalog generate [--check | --adopt] [--path <work-clone>]   -> {schema:"nvos.catalog/1", ...} (PT-40; v7.3, below)
nvos inputs import <staging-dir>          (coordinator) -> {schema:"nvos.inputs/1", ...} (PT-40; v7.3)
nvos inputs verify [<digest>] [--path <work-clone>]     -> {schema:"nvos.inputs-verify/1", ...} (PT-40; v7.3)
nvos inputs list                                        -> {schema:"nvos.inputs-list/1", ...} (PT-40; v7.3)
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

#### `nvos catalog generate` (PT-40; v7.3, PT-40-1)

The catalogue is made in three stages. Each stage has fixed, checked-in or digest-pinned inputs:

1. **Base catalogue.** A port of `windrivers2/nvos/catalog.py`. It has the same row extraction, the same fixed rows
   and edits written in the script, and the same `accepted-row-evidence.json` overlay. The script at the PT-40 base
   commit is the specification of the base catalogue's content, as 4.18 makes the legacy script the specification
   of a generator. Python `re` semantics are kept. Lookarounds such as the `words()` split
   `(?<=[a-z0-9])(?=[A-Z])` are written as code, because the Rust regex engine has none. `sorted()` is code-point
   order. The inputs are the snapshot below and the clone's `windrivers2/nvos/accepted-row-evidence.json`.
2. **Overrides.** The entries of `windrivers2/nvos/catalog-overrides.json` (below) are applied in file order.
3. **Serialisation.** The legacy form `json.dumps(dict(sorted(catalog.items())), ensure_ascii=False,
   separators=(',',':'))`, exactly:
   - API keys in code-point order, each `{"scope":<str>,"rows":[[7 strings],...]}` with rows in catalogue order;
   - no spaces, no trailing newline;
   - in strings, `"` and `\` escaped, `\b \f \n \r \t` as such, other code points below `0x20` as `\u00xx`
     (lowercase hex), and everything else (non-ASCII, `0x7F`, U+2028) raw UTF-8.

   The writer is code in `nvos`, not a generic JSON serialiser. It is pinned by a golden test.

A row is the legacy seven-element array. Its fields are named, in this order, `name`, `description`, `status`,
`scope`, `layer`, `label` and `url` (the order of the legacy row list, `catalog.py:16`; `add()` takes `status` last;
v7.3 revision 3, review PT-01-13 N3).

**(a) Input snapshot.** The legacy script reads a registry directory (its argument `inputs`), the Windows SDK
headers (its argument `sdk`) and a file beside itself.

- **Content.** The registry directory holds these files, flat, with these exact names: `gl.xml`, `wgl.xml`,
  `vk.xml`, `cl.xml`, `egl.xml`, `xr.xml`, `nvenc.h`, `nvdec.h`, `nvapi.h`, `webgpu.idl`, `webgl.idl`,
  `webgl2.idl`, `group__CUDA__TYPES.html`, at least one other `group__CUDA*.html` (driver API) and at least one
  `group__CUDART*.html` (runtime API). The SDK headers are the files that the legacy `families` globs
  (`sdk.glob('*/<pattern>')`) match in the driver toolchain's copied `sdk/` (4.4). The snapshot's `vk.xml` is its
  own pinned copy. It is never the toolchain's `/usr/share/vulkan/registry/vk.xml`, so a host package upgrade cannot
  change the catalogue.
- **Why not vendored in Git.** The two Khronos XML registries alone are about 6 MB (Mesa's `gl.xml` is 2,760,519
  bytes and the system `vk.xml` 1.4.363 is 3,312,019 bytes, measured 2026-12-03). The CUDA documentation pages,
  `nvapi.h` and the Video Codec SDK headers come on top. They are NVIDIA material that the project does not
  redistribute in the repository. Git therefore pins every byte through a checked-in manifest, and the bytes live
  under `tmp/`, as for the driver toolchain (4.4). Data is vendored in Git only when it is small and freely
  redistributable, like `windrivers2/tests/vulkan_registry_supplement.xml`.
- **Location.** `tmp/nvos-inputs/<digest>/` (3.1) holds:
  - `MANIFEST`;
  - `PROVENANCE.toml`;
  - `inputs/<name>` for each registry file above.

  `<digest>` is the SHA-256 of `MANIFEST`. The checked-in `windrivers2/nvos/inputs.manifest` is byte-identical to
  that `MANIFEST`. **The tree names its snapshot:** the command looks for
  `tmp/nvos-inputs/<sha256 of the clone's inputs.manifest>/`. A change of snapshot is a source change. It changes
  `inputs.manifest` and the regenerated `catalog.json` in the same submitted tree.
- **`MANIFEST`** uses the 4.4 line format, sorted by kind, then path:

  ```
  file  <sha256>  <mode>  inputs/<name>          a registry file of the snapshot (mode 444)
  file  <sha256>  <mode>  PROVENANCE.toml
  sdk   <sha256>  -       sdk/<dir>/<file>       an SDK header read from the driver toolchain's copied part
  ```

  The `sdk` lines pin the SDK bytes and the matched set. Re-importing the driver toolchain with the same SDK leaves
  them valid.
- **`PROVENANCE.toml`**: `schema = 1`, then one `[[file]]` per `inputs/` file, with `path`, `source` (upstream
  project or product, for example `https://github.com/KhronosGroup/OpenGL-Registry` or `CUDA 13.0.0 documentation`),
  `version` (commit, tag or release) and `retrieved` (the URL or retained path it was copied from). Each field is a
  non-empty string. Import refuses an `inputs/` file without an entry, and an entry without a file.
- **Import:** `nvos inputs import <staging-dir>` (coordinator). The staging directory holds `inputs/` and
  `PROVENANCE.toml`. The import:
  1. refuses (2), naming each path, if a required file is missing, there is an extra file, a subdirectory or a
     symlink in `inputs/`, or the provenance does not match;
  2. verifies the current driver toolchain (5.1, 4.4) and refuses (2) if it does not verify. It then computes the
     `sdk` lines from that toolchain's `file` lines below `sdk/`;
  3. takes `scheduler` (8.2) and runs recovery (8.3), then, still holding `scheduler`, takes `toolchain` with
     `LOCK_NB` and releases `scheduler`, exactly as 4.4 "Import lock" steps 1–3. If `toolchain` is held, it releases
     `scheduler` and is refused (2) with `refused: toolchain lock held (another import or gc)`; nothing has been
     created. Holding `toolchain` and taking `ledger` only around each append, it appends `intent` (kind
     `nvos-inputs-partial`, path `tmp/nvos-inputs/<digest>.partial.<id>/`, `<id>` = `<yyyymmddThhmmssZ>-<8 hex>`),
     copies and writes `MANIFEST`, appends `intent` (kind `nvos-inputs`, path `tmp/nvos-inputs/<digest>/`),
     publishes by `rename` (8.1 directory publish; an existing `<digest>/` wins, and the import then removes its
     partial), appends `created` for `nvos-inputs`, then `removed` for the partial (as `toolchain import`, PT-07)
     (v7.3 revision 3, review PT-01-13 R4);
  4. prints `{schema:"nvos.inputs/1", digest, files: int, bytes: int, exit_code: 0}`. The coordinator copies
     `MANIFEST` to `windrivers2/nvos/inputs.manifest` in a work clone and submits it.

  The 600 s timeout of 8.4 applies. A partial directory left by a killed import is removed by recovery, like a
  `toolchain-partial` (8.3 a). `gc` never removes `nvos-inputs` (4.14).
- **Verify:** `nvos inputs verify [<digest>]` rehashes every `file` line and checks that no extra file exists. It
  checks each `sdk` line against the current driver toolchain's `file` line of the same path. It also checks that
  the `families` globs match no file of that toolchain's `sdk/` beyond the `sdk` lines. The default `<digest>` is
  the SHA-256 of `windrivers2/nvos/inputs.manifest` in the work clone (current directory or `--path`) or in `W/src`.
  A missing snapshot directory is refused (2), `refused: nvos inputs <digest> not imported`, as for `catalog
  generate`; 5.1 naming no driver toolchain, or a current driver toolchain that does not verify, is refused (2)
  (v7.3 revision 3, review PT-01-13 N4). It prints `{schema:"nvos.inputs-verify/1", digest, mismatches: [{path, expected, actual}], exit_code}`: exit 0
  when there is no mismatch, 2 otherwise (`actual` is null for a missing file). `nvos inputs list` prints
  `{schema:"nvos.inputs-list/1", snapshots: [{digest, files, bytes, imported_utc}], exit_code: 0}`.
- **Before stage 1, `catalog generate`** runs this verification. A missing snapshot directory is refused (2):
  `refused: nvos inputs <digest> not imported`. A mismatch is refused (2): `refused: nvos inputs <digest>
  modified: <path>` (an `sdk` line counts too). It reads the registry files from the snapshot and the SDK headers
  from `<driver toolchain>/sdk/`.
- **First snapshot and recording.** The files that produced today's `catalog.json` are not retained. The PT-40 builder
  chooses the upstream versions: the candidate for which `--adopt` (below) gives the fewest override entries. It
  assembles that staging directory in its run directory and records the choice (each file's `source` and `version`)
  and the entry count in its handoff; the coordinator imports it (`nvos inputs import`) (v7.3, coordinator answer to
  15.2 item 1, 2026-12-03 23:05Z). PT-40 then records the legacy output (testing rule 3):
  `LC_ALL=C.UTF-8 python3 -I -B windrivers2/nvos/catalog.py <snapshot>/inputs <driver toolchain>/sdk <run>/legacy.json`
  (the locale is pinned because `catalog.py:426` writes with the locale encoding and `-I` ignores `PYTHONUTF8`;
  v7.3 revision 3, review PT-01-13 N5), with the
  script and the clone's `accepted-row-evidence.json` at the base commit. The recording goes in
  `tools/nvos/tests/fixtures/catalog/` with `RECORDING.txt` (command, base, snapshot digest and SHA-256 of the
  output). Only digests and a reduced input set are recorded in Git, not the NVIDIA files. Stage 1 must reproduce
  `legacy.json` byte for byte (result field `base_sha256`).

  **Sequencing** (v7.3 revision 3, review PT-01-13 R3). Import and recording need an imported driver toolchain
  (5.1): import step 2 verifies it, and the recording reads `<driver toolchain>/sdk`. They therefore follow the
  coordinator's first driver `toolchain import` (4.4), which itself follows PT-07's `d3dcompiler/` change. PT-40 may
  build and test the code with fixtures before then. `nvos inputs import` is used only after PT-15's recovery
  handles `nvos-inputs-partial` (8.3 a, §14).

**(b) Parity target and overrides (coordinator decision 2026-12-03: the checked-in catalogue governs).** The
checked-in `windrivers2/nvos/catalog.json` carries release edits that the legacy script cannot produce. For
example, `vkCmdDrawIndirectCountKHR` is `Native pass`, with label `Native integrated trial (c04)`, in the file,
while `catalog.py:421–424` writes `Offline pass`. Those edits move into a checked-in input:
`windrivers2/nvos/catalog-overrides.json`. Stages 1–3 must then reproduce the checked-in `catalog.json` byte for
byte.

- **Format** (JSON, two-space indentation, trailing newline; a reader refuses another `schema`):

  ```json
  { "schema": "nvos.catalog-overrides/1",
    "entries": [
      { "op": "set", "api": "Vulkan", "name": "vkCmdDrawIndirectCountKHR",
        "fields": { "description": "...", "status": "Native pass", "label": "Native integrated trial (c04)",
                    "url": "./evidence.html#vulkan-integrated-native-9a579e49" },
        "card": 123, "reason": "..." },
      { "op": "add", "api": "Direct3D 11", "after": "<row name> or null", "row": ["<name>", "...", "...", "...", "...", "...", "..."],
        "card": 123, "reason": "..." },
      { "op": "move", "api": "OpenGL", "name": "<row name>", "after": "<row name> or null", "card": 123, "reason": "..." },
      { "op": "remove", "api": "OpenGL", "name": "<row name>", "card": 123, "reason": "..." },
      { "op": "scope", "api": "Vulkan", "scope": "...", "card": 123, "reason": "..." } ] }
  ```

  - `set` replaces the named fields of one row. The keys of `fields` are row field names other than `name`; a
    rename is a `remove` plus an `add`.
  - `add` inserts a row after the row named by `after`, or first when `after` is `null`.
  - `move` (`{"op":"move","api","name","after"}`) moves an existing row to just after `after`, or first when `after`
    is `null` (v7.3 revision 3, review PT-01-13 R1).
  - `remove` deletes one row. An API left with no rows is omitted from the output.
  - `scope` sets an API's scope text. A `scope` for an API that does not exist creates it with no rows. This is the
    only way to create an API; an `add`, `set`, `move` or `remove` for an API that does not exist is `unknown-row`
    (v7.3 revision 3, review PT-01-13 R1).
  - The op `scope` (the API's scope text) is distinct from the row field `scope` (the fourth row element), which a
    `set` may name (v7.3 revision 3, review PT-01-13 N3).
  - `card` (int) and `reason` (a non-empty single line of at most 500 characters) are required on every entry.
  - Entries apply in file order. `api`, `name` and `after` resolve against the catalogue as it is when the entry is
    applied.
- **Validation.** Every problem is reported in `errors[]` (kinds in brackets). Any error is status `error` (exit 1),
  and nothing is written.
  - Schema: an unknown or missing key, a wrong type, an `add` whose `row` is not seven strings, a `set` naming
    `name` or no field (`schema`).
  - **Unknown entries** (v7.3 revision 3, review PT-01-13 R1): a `set`, `move` or `remove` naming a row that does
    not exist at that point, or any entry but `scope` naming an API that does not exist (`unknown-row`); an `add` or
    `move` whose `after` row does not exist, or names the moved row itself (`unknown-anchor`); an `add` of an
    existing name (`exists`; use `set` or `move`).
  - **Stale entries:** a `set` in which any named field already has the given value; a `scope` equal to the current
    scope; a `move` that leaves the row where it is (`stale`). Such an entry describes no release edit, for example
    after the base catalogue caught up.
  - **Redundant entries:** two entries with the same `op` for the same row, or two `scope` entries for one API
    (`duplicate`; merge them); an entry whose effect a later entry undoes or overwrites, for example a `set` or
    `move` of a row that a later entry removes, or a `remove` followed by an `add` of the same name (`superseded`;
    use `set` and `move`).

  Errors of stage 1 are kind `generator`, with the comparable legacy message (4.18 rule). Examples are a duplicate
  or missing `accepted-row-evidence.json` row, and a `KeyError` in a fixed edit.
- **Who edits it.** Release edits are made only in `catalog-overrides.json`, by a worker or fixer in a work clone
  under their card. They then run `nvos catalog generate` and submit both files. Review and merge treat it like any
  change. The reviewer checks that a `Native pass` entry's `reason` names the native evidence (a job ID, or an old-route
  run before cutover). Entries whose `reason` is exactly `"adopted from catalog.json at <commit>"` (written by
  `--adopt`) are exempt from that rule; their evidence is the adopted file itself (v7.3 revision 3, review PT-01-13
  N6). `catalog.json` is never edited by hand. A hand edit shows up as `differs` under `--check`.
- **Bootstrap: `--adopt`.** This is a one-time conversion. It computes stages 1 and 3 without overrides, compares
  the result with the clone's current `catalog.json`, and writes `catalog-overrides.json` with the fewest entries
  that reproduce it. Entry order (v7.3 revision 3, review PT-01-13 R1): per API, in code-point order of API names:
  the `scope` entry, then the `remove` entries in base order, then `add`, `move` and `set` entries in output row
  order. Each `add` and `move` anchors on the preceding output row, which earlier entries have already placed. The
  moves are the fewest that make the remaining rows' order match (rows outside one longest common subsequence). The
  same inputs always give the same bytes, which a test checks. Every entry has `card` = the caller's
  `ROUNDS_CARD` and `reason` = `"adopted from catalog.json at <commit>"`. `--adopt` is refused (2) when
  `catalog-overrides.json` already exists, when `ROUNDS_CARD` is unset, and with `--check`. It writes
  `catalog.json` first and `catalog-overrides.json` last, each atomically (8.1), so a crash between the two leaves no
  overrides file and `--adopt` can simply be rerun (v7.3 revision 3, review PT-01-13 N7). After `--adopt`,
  `--check` passes on the same clone. PT-40's patch carries the adopted file. The coordinator reviews its entry
  counts (output `inputs.overrides`).
- **Canonical form of the checked-in file.** The checked-in `catalog.json` is not exactly in the legacy
  serialisation (3). Hand edits left 12 extra bytes of whitespace; the first difference is at byte 523,203, after
  `["Flip discard",`, measured 2026-12-03. `--adopt` therefore compares parsed values and writes stage 3's bytes,
  so PT-40's patch rewrites `catalog.json` once to the canonical bytes. The JSON value is unchanged, so the
  catalogue sweep (4.18) and the site read the same data. This rewrite is accepted (v7.3, coordinator answer to 15.2
  item 2): `catalog.json` is a source file in Git, and the rewrite is a source change, not a publish. PT-40's handoff
  shows a semantic JSON equality check of the old and the new file (equal parsed values) and the whitespace-only
  diff. From then on the parity is byte for byte.

**(c) Output and exit codes.** `catalog generate` is not a job. It writes no ledger entry, appends to `audit.jsonl`
(4.0), and works in a work clone, like `rounds gen` (4.18). Its output object:

```
{schema:"nvos.catalog/1", mode: "write"|"check"|"adopt", path, output: "windrivers2/nvos/catalog.json",
 inputs: {digest, manifest: "windrivers2/nvos/inputs.manifest", driver_toolchain, sdk_files: int,
          accepted_evidence_sha256,
          overrides: {path: "windrivers2/nvos/catalog-overrides.json", sha256 (null if absent), entries: int,
                      set: int, add: int, move: int, remove: int, scope: int}},
 base_sha256, sha256, bytes, expected_sha256, status,
 first_difference: {offset: int, api: str|null, name: str|null} | null,
 errors: [{entry: int|null, kind, detail}], exit_code}
```

- `base_sha256` is the stage 1 bytes before overrides, serialised as in stage 3. PT-40's parity test compares it
  with `legacy.json`.
- `sha256` and `bytes` describe the generated catalogue. They are null when `status` is `error`.
- `expected_sha256` is the file's digest before the command. It is null when the file is missing.
- `entry` is the index of the override entry, or null for a stage 1 error.
- `first_difference` is set for `differs`. `offset` is the first differing byte (the shorter length when one is a
  prefix of the other). `api` and `name` give the first row, in output order, whose serialised bytes differ, when
  the file parses as a catalogue; otherwise they are null.
- `status` uses the 4.18 values plus one:
  - `written`, `unchanged` (write);
  - `matches`, `differs` (check; a missing file is `differs`);
  - `adopted` (adopt: the overrides file was written, and `catalog.json` was rewritten in canonical bytes);
  - `error`.

| Exit | When |
|---:|---|
| 0 | `written`, `unchanged`, `matches`, `adopted` |
| 1 | `differs`, `error` (verdicts; the output object is printed, 4.0) |
| 2 | refused: `W/src` or not a work clone; snapshot not imported or modified; driver toolchain modified; `--adopt` refusals above; role |
| 4 | an I/O error on an input or the output, or the 300 s timeout of 8.4 (error document, `detail: {step: "nvos-catalog", timeout_s}`) |
| 64 | usage, for example `--check` with `--adopt` |
| 70 | internal |

The output is written atomically (8.1). On any error nothing is written. Running it twice from two clones gives the
same bytes (PT-40's determinism test). The gate does not run `catalog generate` in v7.3. Once PT-40 is Done and the snapshot is
imported, a contract amendment adds `nvos catalog generate --check` as a gate suite, with the snapshot as a declared
gate prerequisite (`skipped-missing` while it is not imported, 4.5) (v7.3, coordinator answer to 15.2 item 3).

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
	$(or $(OSVGPU_GEN),osvgpu-gen) vulkan-unsupported "$(VK_REGISTRY)" tests/vulkan_unsupported_commands.txt $(VULKAN_UNSUPPORTED_TABLE)
vulkan-unsupported-table-check:
	$(or $(OSVGPU_GEN),osvgpu-gen) vulkan-unsupported --check "$(VK_REGISTRY)" tests/vulkan_unsupported_commands.txt $(VULKAN_UNSUPPORTED_TABLE)
$(VULKAN_CATALOG_TABLE): ...unchanged prerequisites...
	@mkdir -p "$(@D)"
	$(or $(OSVGPU_GEN),osvgpu-gen) vulkan-catalog-sweep nvos/catalog.json "$(VK_CATALOG_REGISTRY)" tests/vulkan_registry_supplement.xml "$@"
$(BUILD)/production_gl_fragment.h: ...unchanged prerequisites...
	$(WDDM_PACKAGE_TOOL) gl-fragment --source "$<" --output "$@"
$(BUILD)/vulkan-icd-argv.record: FORCE
	@mkdir -p "$(BUILD)"
	@$(WDDM_PACKAGE_TOOL) vulkan-icd-argv --output "$@.new" -- $(vulkan_icd_compile_args)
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
board = "thread"                  # must be "thread"; any other value is refused (2) at config load (v7.4 r3, 16.10)
board_id = "2be1385d-e88c-4b31-a894-b20561201f3b"   # the thread board's id, checked against every reply's /board/id (16.10)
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

- **Board argv.** Superseded by v7.4 r3 (16.10 D2; the argv below the bullet list is the contract): `t3-kb` was
  called with `T3_KB_THREAD=<thread_id>` and `<tool> card=<n> board=<board> thread_id=<thread_id> cwd=<cwd>
  agent=<agent> ...`, and the tool read only `column`.
  - `kb_get_card` is used for reads (4.14) and `kb_comment`/`kb_attach` for posts (7.3).
  - The output is JSON. Fields read: 16.10 D2 (`/board/kind`, `/board/id`, `/column`, `/number`, and for `result
    post` `/comments/*/body` and `/assets/*/name`).
  - PT-34 records the real exchanges as fixtures (9.8).
  - v7.4 r3 (PT-34-1 review D2, 16.10): `board=` is never passed (the MCP schemas of `kb_comment` and `kb_attach`
    have no such field); `board` must be `"thread"`. Every **read** is checked against the reply's `/board/kind` and
    `/board/id` (new key `board_id`), and every **write** is preceded by a read that proved the thread board (16.10
    D2); write replies are not checked for a board (v7.4 r4, review PT-01-25 S2). So the project board cannot be
    addressed.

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
| `queue list`, `queue refs` (v7.3 revision 5), `result show/diff/verify`, `status`, `version`, `slot status`, `custody show`, `base list`, `toolchain verify/list`, `gc` (dry run), `gc --report`, `migration *` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `queue cancel` of the caller's own waiting job | ✓ | ✓ | ✓ | ✓ | | ✓ |
| `queue priority`, `queue cancel` (any job), `run --slot/--no-post`, `result post` | | | | ✓ | | ✓ |
| `child *`, `slot quarantine-release`, `custody take`, `host-admission resume`, `base build/publish`, `self *`, `gc --apply`, `toolchain import`, `nvos inputs import` (v7.3), `recover --retry` (v7.3 revision 5) | | | | ✓ | | ✓ |
| `nvos inputs verify/list` (v7.3) | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `gen <name>` (with or without `--check`; writes only in a work clone, 4.18, v7.2) | ✓ | ✓ | ✓ | ✓ | | ✓ |
| `gen list` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| `nvos catalog generate` (with or without `--check`; `--adopt` once, 4.17, v7.3), `nvos changelog add` (both write only in a work clone; the result is submitted like any change) | ✓ | ✓ | ✓ | ✓ | | ✓ |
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

**Audited child release permit (card #506).** Edi cannot read the scheduler slot state. After custody, every
host `child reset|release` therefore requires a permit over the scheduler's SSH stdin-argv transport. The
scheduler signs a reset for the current lease after writing its audit entry. For a quarantined slot,
`quarantine-release` records the coordinator's audit, signs a release and waits for Edi to release the child
before making the slot eligible for a reset. The scheduler reads the permit scope and sends the mutation as
fingerprint-checked child steps. The release uses the quarantine's recorded fingerprint while holding the
scheduler slot lock and records the post-release fingerprint before making the slot eligible.

The scheduler uses its dedicated Edi SSH private key (`~/.ssh/rounds-edi`) with OpenSSH SSHSIG namespace
`rounds-child-release`. Install the corresponding public key for principal `rounds-scheduler` in Edi's root-owned
`/etc/rounds/scheduler-signers`. Role tokens stay on the scheduler. The scheduler reads the current scope via
`host child permit-scope <slot>` and signs the JSON body covering slot, child ID, latest child ledger sequence
(zero for a slot with no child history), current host stop-hold sequence if present, action, issuance time
(UTC microseconds), and the audited quarantine release time if present. It passes body and signature in
`--permit <body> <signature>`. Under the slot and ledger locks, Edi verifies the signature and current scope,
rejects future permits or permits aged 60 seconds or more, and records the consumed issuance time durably
before any mutation. A permit at or below the last consumed issuance time for the slot is refused. A host stop
hold also requires a signed release time at or after the hold. A successful reset or release clears that hold.

## 6. Schemas

Every JSON document has a `schema` string `"<name>/<major>"`. A reader MUST refuse a major it does not know. Additive
fields do not change the major; they get a changelog line here. Objects are serialised with fields in the order listed
here, maps as sorted objects, two-space indentation and a trailing newline, so the same content gives the same bytes.
v7.4 r4 (review PT-01-25 B1; replaces r3's strict rule; 16.10 D1): within a major, readers accept unknown fields
and use the stated default for an absent optional field; they refuse a type error, a missing required field, a value
outside a closed enum and an unknown major. Documents written by an earlier tool of the same major (results until
`gc`, post records, queue files, slot records) stay readable after `self install`. v7.4 r5 (review PT-01-26 B1):
"required" is measured against the baseline, this contract at v7.4 revision 5; a field added after it within a major
is optional and its line states its default; an absent optional object is absent, never `{}` (16.10 D1). The envelope of `rounds.result/1` follows the listed order; kind blocks and every object nested in
them are in code-point key order.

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
| `admission` | object | `{checked_utc, cpu_percent, mem_percent, mem_available_gib, free_gib, job_dir_gib_max, waited_ms, planned: {cpus, mem_gib}, recent_admitted: [job_id,...], edi: object or null}` (8.6). The four measurements are null for `child stop` and for a `build` cache hit (4.3, v7.3 revision 6; never for `--verify-repro` or `--compare`, revision 7) |
| `timings` | object | `{total_ms, steps: [{name, started_utc, duration_ms, status}]}` |
| `infra_events` | array | `[{kind, at_utc, step, detail, evidence (nullable path)}]`. `kind` is one of `boot-retry`, `first-boot-failed`, `timeout`, `host-command-failed`, `runner-lost`, `cancelled`, `tool-recovered`, `admission-wait`, `xid-known`, `disk-limit`, `push-failed`, `foreign-change`, `host-instability`, `install-error`, `orphan-killed`, `clock-behind-registry` (v6, 2.3; informational, it never changes the status), `toolchain-unverified` (v7.3, 4.5: a gate toolchain `failed`; v7.4 r5, 4.3: a build job's toolchain check after the job exists), `ringlog-failed` (v7.3 revision 3, 9.4.4; informational, it never changes the status), `tree-removed` (v7.4 r1, 16.3). |
| `evidence` | array | `[{path, sha256, bytes, kind}]`. `path` is relative to `tmp/runs/<job>/`. `kind` is one of `log`, `capture`, `eventlog`, `dump`, `ringlog`, `screenshot`, `collector`, `journal`, `report`, `trace`, `other`. |
| `binding` | object or null | Required non-null for `run`; null for the others (6.3) |
| kind-specific block | object | Exactly one of `gate`, `build`, `run`, `merge`, `base`, `child`, `self`, named after the kind |

`admission.edi` is `{checked_utc, slot, mem_available_gib, slice_cpu_quota, slice_cpu_period, slice_memory_max_gib,
planned_vcpus_total, planned_mem_gib_total, gpu_free_mib, disk_free_gib}`, or null for jobs that do not start a guest.

`gate` block:

```
{ "cache": {"key", "key_text", "hit": bool, "source_job"},
  "toolchain_check": {"driver": {"digest": str|null, "status": "verified|absent|failed|not-needed",
                                 "failures": [{"path", "expected": str|null, "actual": str|null}]},
                      "rust": {"digest": "rust-1.100.0", "status": "verified|absent|failed|not-needed",
                               "failures": [..]}},
  "suites": [{ "name", "needs": [..], "status": "pass|fail|skipped-missing|timeout",
               "skip_reason": "no-driver-toolchain|no-rust-toolchain|compare-unavailable" | null,
               "duration_ms", "log": {"path","sha256"},       // v7.4 r1: status also "infra" (16.5);
                                                              // v7.4 r4: also "not-run", then log null (16.12 F14)
                                                              // v7.4 r5: log may also be null for "infra" (16.12)
               "cases": {"total","passed","failed"} | null,
               "failed_cases": ["<suite>::<case>", ...] }],
  "fails_on_base": [{"case", "status_on_base": "fail|fail-build|pass|no-result", "accepted": bool,
                     "detail": "suite-missing|case-missing|case-duplicate|protocol-invalid|timeout" | null}] | null,
  "mutants": [{"name", "test", "applied": bool, "caught": bool,
               "test_status": "fail|pass|fail-build|no-result" | null,
               "detail": "suite-missing|case-missing|case-duplicate|protocol-invalid|timeout" | null}] | null,
  "default_unchanged": {"declared_gated": bool,
                        "differs": [{"path","base_sha256","candidate_sha256","gated": bool}],
                        "candidate_only_profiles": [str],
                        "accepted": bool} | null,
  "case_compare": {"python_only": [..], "c_only": [..], "disagree": [..],
                   "mutants": [{"mutant", "python_case", "c_cases": [..],
                                "outcome": "agree|c-stricter|c-weaker|survived-both"}]} | null }
```

A gate `pass` requires every suite to be `pass`. A `timeout` suite is `fail`, and so is a `skipped-missing` suite.

v7.3 (PT-12-1, 4.5): `toolchain_check` records the `toolchain-verify` step. `not-needed` means no selected suite
needs that toolchain. `failures` is empty unless the status is `failed`. It lists every failing path, with `actual`
null for a missing path and both values null for a check that could not finish (the reason is in the step log).
`skip_reason` is non-null exactly when `status` is `skipped-missing`. With a `failed` toolchain, `suites` is `[]` and
the job status is `infra`. For `offline-goals` (6.4), `cases` counts goals and `failed_cases` uses
`offline-goals::<goal>`. When both toolchains a suite needs are `absent`, `skip_reason` is `no-driver-toolchain`
(v7.3 revision 3, review PT-01-13 R2). "Every failing path" needs a verifier that collects every mismatch instead
of returning at the first one (main's `Verified::open_inventory` returns at the first); PT-12 owns that collection
for `toolchain_check`, through a PT-07 verifier entry point that returns the full list (as 4.0's `toolchain verify`
`mismatches: [..]` already requires) (v7.3 revision 3, review PT-01-13 N10).

`build` block:

```
{ "artifact": {"key","key_text","path","manifest_sha256","reused": bool,
               "versions": {"driver_ver","file_version","iso_label"}} | null,
  "repro": {"checked": bool, "identical": bool, "outcome": "identical|masked-codeview|different",
            "reason": "rsds|multicall-log|replay-mismatch|replay-failed|scratch|toolchain"|null,
            "reason_detail": str|null,
            "differences": [{"path","sha256_a","sha256_b","unsigned_sha256_a","unsigned_sha256_b",
                             "masked": bool, "masked_sha256_a","masked_sha256_b"}]} | null,
  "compare": [{"profile","base_key","base_identity": {"seq","driver_ver","source_date_epoch"},
               "candidate_tree","files": [{"path","sha256","bytes","role"}],
               "differs": [{"path","base_sha256","candidate_sha256","gated": bool, "masked": bool}],
               "reason": str|null, "reason_detail": str|null}] | null,
  "compare_unmatched": {"candidate_only": [str], "base_only": [str]} | null }
```

v7.4 r7 (PT-09-5 review F2): `artifact` is nullable. It is null when the job published and reused no artifact for
its key, for example a `fail` from a side A or plain-build compile error, or a `fail` because the candidate tree's
`windrivers2/profiles.toml` (6.6) or its build inputs are missing, are not regular files, or could not be parsed or
validated once the job existed (nothing built; v7.4 r8, review PT-01-29 nit 3: PT-09-5's "candidate validation").
v7.4 r9 (review PT-01-30 nit 4, PT-09-5 review N2): an I/O error while reading such a file that exists as a regular
file in the extracted tree is an environment failure, not candidate validation: the job ends `infra` (4) and adds
no infra event, as a side B compile error (4.3); its `summary` is the generated line naming the file and the error,
with no fixed prefix (v7.4 r10, review PT-01-31 nit 1). `repro`, `compare` and
`compare_unmatched` are then null unless 4.3 already recorded them. In a `--compare` job (v7.4 r8, nit 3; PT-10)
the compare build is never an artifact (4.3), so `artifact` is the base side's artifact of the first `compare[]`
entry, published or reused in the job; it is null when `compare` is `[]` or that base side published and reused
nothing. Every compared base key is in `compare[].base_key`. A failed compile
therefore writes `{"artifact": null, "compare": null, "compare_unmatched": null, "repro": null}`, never `{}`. A
`build` job has no `invalid` path in 4.3; the same rule would apply. The reader accepts `{}` only for `infra`
(recovery before the producer wrote a block), as before. No result with a null `artifact` was written before r7, so
widening the type breaks no stored document (16.10 D1). Build logs (`evidence/build/*.log`, 4.3, 7.1) are evidence
`kind` `log` (PT-09-5 review F1).

v7.2 (PT-08-1): `repro.outcome`, and `masked` on every `differences` and `differs` entry (`false` except under the
CodeView mask of 6.2); `masked_sha256_*` are `null` except on the signed SYS entry under 6.2's mask, where they are
the masked digests of the two unsigned images (6.2 step 1). v7.3 revision 6 (review PT-08-2 F2; made to agree with 6.2 item 5 in
revision 7, review PT-01-17 R3): `reason` and `reason_detail` are non-null exactly when the 6.2 CodeView proof ran
for a symbol-enabled profile and failed (6.2 item 5). The proof runs only when every differing file is in the
masked set (signed SYS, PDB, `cat`, `SHA256SUMS`, ISO) **and present on both sides** (v7.3 revision 8, review
PT-01-18 N2: a masked-set file present on one side only is a plain difference, with no proof). When any other file differs, or the profile sets no
symbols, or (in `--compare`) the base side was reused (6.2 item 1), the outcome is `different` without a proof and
both fields are null. A byte of the unsigned SYS that differs outside the 16 GUID bytes is a failed proof:
`reason` = `rsds`, not a plain difference. The value set of `reason` is unchanged from revision 6:
`rsds`, `multicall-log`, `replay-mismatch`, `replay-failed`, `scratch`, `toolchain`, or null.
`compare[].reason` and `reason_detail` carry the same values for that profile's file pairs in `--compare`.
v7.3 revision 7 (PT-10-1): `compare_unmatched` is non-null exactly when `compare` is non-null. It lists the profile
names, in code-point order, that only one side's `profiles.toml` defines (4.3 `--compare` "Profiles compared");
both lists are empty when the two sides define the same names. It is informational and never changes the status.
`outcome` is `identical` when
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

The **verdict status** is the worst test status, ordered `quarantined > invalid > infra > fail > pass` (`pass` when
no test ran), raised to `invalid` when the binding is bad (6.3) unless it is `quarantined`. A test that did not run
because of an earlier status is `not-run` and does not change the order.

Run status (v7.4 r8, review PT-01-29 S1, coordinator decision; replaces "the run status is the worst test status"):

- A run status of `pass`, `fail` or `invalid` **equals** the verdict status.
- `infra` and `quarantined` are set by the job and may carry tests with **any** recorded status, `pass` included:
  a cancel (end step 1 of 3.3 turns `pass`, `fail` or `invalid` into `infra` with `cancelled`; 16.11 D5), a
  recovery (`tool-recovered`, 8.3 b case 4, after `binding.json` existed; or `quarantined` set by a recovery
  hook), or any other infra event after tests ran. Tests keep the statuses they recorded (3.3 step 1; r5 PT-15
  row of 16.9); the job's status is never written back into its tests.
- The reader (`validate_run`) keeps exactly these consistency checks for a `run` result:
  1. a status of `pass`, `fail` or `invalid` equals the verdict status (so a `pass` with a non-`pass` test, or with
     a bad binding, is refused);
  2. `binding` is null only for `infra` or `quarantined` with every test `not-run` (6.3, 16.6);
  3. the block and binding types, and every evidence path (tests, collectors, `ring_log`, `quarantine.journal`),
     as before.
  It makes no check between an `infra` or `quarantined` status and the test statuses or the binding.
- Other kinds follow the same rule: `infra` and `quarantined` may carry suites or sides with any recorded status. The
  `gate` check ("a passing gate contains only passing suites") constrains only `pass`; the `build` block has no
  status check beyond the `{}` rule above (`{}` accepted only for `infra`; v7.4 r9, review PT-01-30 nit 3).

`merge` block: `{refs: [{ref, old_tree, new_tree, patch_id, review_id, carried_review: bool, gate_job, commit}], main_before, main_after, pushed: bool}`.

`base` block: replaced in v7.4 r3 by 16.1 "aiswarm `base` result block" (`base_id` and `components` nullable, `components`, `gate.result` `pass|fail` with `mismatches`).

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

   Each re-made file MUST be byte-identical to that side's file. The replay runs toolchain programs only through
   the verified toolchain (v7.3 revision 6, coordinator decision on review PT-08-2 F3): PT-08's `ScratchBuild`
   carries the job's `Verified` handle (4.4 "Toolchain executables"), not a raw toolchain path; `osslsigncode`
   and `genisoimage` are named by `Verified::program`. The replay runs in the tool's own process and does not
   execute the multicall binaries or read `ROUNDS_DRIVER_TOOLCHAIN`: it calls the library entry points that the
   `osvgpu-sign` and `osvgpu-catgen` multicalls call (`toolchain::sign_arguments` followed by the verified
   `osslsigncode`; `catgen::generate_at`, of which the multicall's `generate` is the `"."` case) with the
   verified handle, so a replayed step makes the same argv as the recorded multicall step, with paths below the
   side's `stage/` moved to `repro/stage/` (v7.3 revision 9, review PT-08-3 nit 4; path wording v7.3 revision 10,
   review PT-01-20 N3). PT-09 passes the handle of the toolchain it
   verified before the compile; no second verification is needed in the same job. Together with step 1 and item 4, this proves that
   the two sides' derived files differ only through the SYS and the PDB, without parsing a signature, a catalogue or
   an ISO. For this purpose the `osvgpu-catgen` and `osvgpu-sign` multicalls append their exact argv and working
   directory (relative to `<scratch>/src/windrivers2`) to `<scratch>/logs/multicall.jsonl` during every build (PT-07
   records them, PT-08 replays them).
3. **PDB.** The `pdb` file of that SYS is recorded with both digests and not compared (it carries the absolute
   paths).
4. **Everything else** is compared exactly as above. Any other difference makes the files different. So does a
   missing, second or differently placed `RSDS` record, or a failure of step 1 or 2.
5. **Proof failures and the proof scratch (v7.3 revision 6, coordinator decision on review PT-08-2 F2).** Steps 1
   and 2 work in `<scratch-x>/repro/` of each side, where `<scratch-x>` is that side's build directory of 3.3
   (`scratch/` for a plain build and the first `--verify-repro` build, `scratch/verify/` for the second,
   `scratch/compare/base/` or `scratch/compare/candidate/` in `--compare` and `default-unchanged`; v7.3 revisions 8
   and 9, reviews PT-01-18 F1 and PT-01-19 F2). No build side is ever placed at
   `scratch/repro/`, which is the first side's proof directory. At the start of every comparison the tool removes an existing
   `<scratch-x>/repro/` (that exact path, which belongs to this job's scratch; a directory left by a killed run is
   not a difference) and creates it fresh. Any failure inside the proof (timeout, a missing or unreadable
   `logs/multicall.jsonl`, a replay or signer failure, a `repro/` that cannot be recreated) gives `different`, never
   an error, and is recorded in `repro.reason` (6.1) with one of: `rsds` (step 1: record missing, repeated,
   misplaced, or bytes outside the GUID differ), `multicall-log` (missing, unreadable, unmatched or duplicate rows),
   `replay-mismatch` (the replay's inputs or its result disagree: the two sides' signing keys or build identities
   differ, checked before any step is replayed; the two sides' replay recipes differ, compared after both sides are
   replayed; or a re-made file differs from that side's file; a replay step that fails before the recipes are
   compared is `replay-failed`; `reason_detail` says which, v7.3 revision 9, review PT-08-3 nit 4; order v7.3
   revision 10, review PT-01-20 F2), `replay-failed` (a replay step exited non-zero
   or timed out), `scratch` (`repro/` could not be removed or created), `toolchain` (`Verified::program` failed).
   `repro.reason_detail` holds the error text (at most 4 KiB), and the same line goes to the job's stderr log.
   Tests (PT-08): a leftover `repro/` from a killed run gives the same outcome as a clean run; each reason above
   from a fixture; mutant: `create_dir` without the removal (the leftover test then reports `different`).
   The proof is attempted only under the condition of the paragraph below (every differing file is in the masked
   set and present on both sides; v7.3 revision 8, review PT-01-18 N2); otherwise the outcome is `different` with `reason` null (v7.3 revision 7, review PT-01-17 R3). The third
   mask mutant below (one extra differing byte of the unsigned SYS outside the GUID) gives `different` with `reason`
   `rsds`; a test fixture in which a file outside the masked set (for example `select.exe`) also differs gives
   `different` with `reason` null; so does a fixture in which a masked-set file (for example `cat`) exists on one
   side only (`sha256_a` or `sha256_b` null), matching PT-08-3's `check_paths`.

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
v7.4 r1 (PT-11-1, 16.6): the one exception is a run that ends `infra` or `quarantined` with no test run (for
example recovered before binding); null values within `binaries[]`, the bound-file set, `binding.json` and
`--candidate` are in 16.6.

`tree_is_ancestor_of_candidate` is computed when the result is shown or diffed against a candidate commit. Despite its
name it compares commits, not trees (v7.4 r9, r10; review PT-01-31 S1): it is true when the result's `inputs.commit`
is the candidate or an ancestor of it (`git merge-base --is-ancestor`), and false otherwise, even when a different
commit with the same tree is in the candidate's history. A submitted ref's commit is never an ancestor of `main`,
because `rounds merge` rebases it (4.8 step 1) and commits the result anew with parent `main` and a generated message
(4.8 step 3), even when the rebase changes nothing; so `false` against `main` does not mean that its change is absent
(review PT-01-33 nit 1).
16.6 "Ancestry" has the forms, the null cases and the warning.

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
- `python-tests`, until PT-43 (four native-only capture validators are excluded, v7.4 r2, 16.4 g);
- `generated` and, until PT-43, `gen-parity` (v7.2, 4.18), both `builtin`, entries below;
- `c-tests` (PT-37+), `tool-lint` and `tool-tests` (1.1, 1.5);
- `manifests`, which validates every `*.test.toml` and `profiles.toml`, checks each manifest's make target (6.9), and
  checks switch names (6.6);
- `migration-ledger`, which is `rounds migration check` (12.3);
- `inventory-live` and `offline-goals` (v7.3, PT-20-4 review findings 1 and 2), both `builtin`, entries below;
- `case-compare` (PT-38), `fails-on-base`, `mutants` and `default-unchanged`;
- `script-ban`, after PT-43.

`builtin` suites are implemented in the tool. The tool sets `BUILD`, `TMPDIR`, `WINEPREFIX` and the toolchain
variables (8.5). A suite cannot set its own environment, and no suite command passes through a shell.

**Wine stop after a gate suite (v7.3 revision 6, coordinator decision on review PT-12-2 F1; one prefix per job,
v7.3 revision 7, coordinator decision on review PT-01-17 R1).** A gate job has exactly one Wine prefix,
`P` = `<scratch>/wine`, and one Wine `TMPDIR`, `<scratch>/tmp` (8.5). Its Wine suites and `offline-goals` goals
share them and run **sequentially**, never two at once. So do the builds of `default-unchanged` (4.5 "What PT-10
provides", 3.3 build sides `scratch/compare/{base,candidate}/`), with the stop after each build (v7.3 revision 8,
review PT-01-18 F1). Every step that may run Wine, in every suite, gets
`WINEPREFIX=<P>` and `TMPDIR=TMP=TEMP=<scratch>/tmp`. A suite may keep its own checkout, `HOME`, Cargo and build
directories, but a suite whose `needs` include `wine` never gets a private prefix or a private `TMPDIR`, so one `-k`
with the job's `TMPDIR` reaches any server of the job (8.3 b step 4). After each such suite's `make` exits, and after
each `offline-goals` goal, the tool runs the procedure "Wine stop" of 8.3 b unchanged. No `wineserver -k` runs when
`S(P)` is empty: this is the normal case, because the server exits by itself, and a view run with `--unshare-pid`, as
PT-12-2 builds the gate make commands, takes it down with the PID namespace. Otherwise one `-k` runs through
`Verified::program`, and its exit status is recorded (`exit_code` on its end line, 3.3) and never judged. An
unconditional `wineserver -k`, or judging its exit status, is a contract violation. A failed stop (cause
`toolchain-unverified`, `kill-timeout`, `server-alive` or `scan-error`) ends the suite `infra` with that cause in
the suite log, and the gate ends there (`infra`, 4.5). `P` is never removed or re-copied (for example, to give the
next suite a fresh prefix) until its stop has succeeded. The job's end step 3 (3.3) runs the same procedure for `P`
once more and keeps the job (8.3 b outcomes) if it cannot be stopped. Recovery (8.3 b cases 1 and 4) and
`rounds recover --retry` (4.16 step 6) use the same `P` and `TMPDIR`, so no list of prefixes is recorded. Tests
(PT-12): a Wine suite whose server already exited passes with no `-k` step line; a Wine suite's `make` sees
`WINEPREFIX=<scratch>/wine` and `TMPDIR=<scratch>/tmp`. Mutants: an unconditional `-k` whose exit 1 is judged (the
suite turns `infra`); a suite-private `TMPDIR` for a Wine suite (caught by the environment test).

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
  fails. After the GL fragment script is removed, this suite compares Rust output for
  `tools/rounds/tests/fixtures/gen/gl-fragment/output/fragment.cpp` with the recorded legacy bytes.
  Its log has the same shape with `expected_sha256` = legacy, `actual_sha256` = Rust.
- Both run without `make`, so `OSVGPU_GEN` does not apply. PT-12 adds the entries; PT-39 implements the builtins
  (`rounds-core::gen`) and PT-12 wires them, in whichever order they land (as for `c-tests`, 13).

**Native test inventory suites (v7.3, PT-20-4 review findings 1 and 2; owner card PT-12).** The inventory
`tools/rounds/crates/rounds-core/tests/test-manifest-inventory.txt` lists one row per program,
`<program><TAB><disposition>; <reason>`. Its snapshots `test-manifest-make-targets.txt` and
`test-manifest-source-only.txt` sit beside it, and all three are on main since `c3eda5e6e`. 6.9 defines `offline` as
"run on aiswarm by a gate suite". These two suites make that true and make Makefile drift fail the gate.

```toml
[[suite]]
name = "inventory-live"
needs = ["host", "rust"]
builtin = "inventory-live"
timeout_s = 900
results = "cargo-test"
[[suite]]
name = "offline-goals"
needs = ["host", "wdk", "wine", "mingw"]
builtin = "offline-goals"
timeout_s = 5400
results = "exit"
```

- **`inventory-live`** runs the tree's own live check against the tree's own Makefile. The check is the `#[ignore]`d
  test `live_inventory::live_make_inventory_matches_snapshots` of `rounds-core`'s `test_manifests`. `tool-tests`
  (1.1) never runs ignored tests, and a builtin compiled into the installed tool would check the tool's own copy of
  the snapshots instead of the gated tree's. The suite runs, from `<scratch>/src/tools`:

  ```
  cargo test --offline --locked --target x86_64-unknown-linux-musl -p rounds-core --test test_manifests
        -- --ignored --exact live_inventory::live_make_inventory_matches_snapshots
  ```

  - It runs with the tool-suite environment of 8.5 (Rust `bin/` then the driver toolchain's `bin/`, no build view)
    and `CARGO_TARGET_DIR` and `CARGO_HOME` under `scratch/`.
  - It adds the `make-test` host-only isolation (below): `deny-bin` first in `PATH`, no `WINEPREFIX`, and
    `TMPDIR=<scratch>/tmp` (absolute and private; the test panics without it).
  - The test itself passes `WINDOWS_TEST_RUNNER=/bin/false` and runs `make -pq` on a probe goal, so no recipe runs.
  - The suite passes only when cargo exits 0 and its summary reports exactly `1 passed; 0 failed`. A renamed or
    filtered-out test (`0 passed`) is `fail`.
  - The test calls `timeout 30s make`. PT-12 changes the test (kept in revision 7 although `timeout` is now pinned
    in 4.4 for the probe CLI goals, so that the test does not depend on the toolchain's program list), which is a `rounds-core` test and not an old-route file, to enforce the 30 s
    itself: spawn `make`, wait with a deadline, kill the child and fail on expiry. It does not add a program to the
    toolchain.
- **`offline-goals`** runs every `offline` row's goal, derived from the inventory, not from a hand list:
  1. It reads the gated tree's inventory. For each `offline` row it takes `<goal>` from the reason's required phrase
     `<goal> runs this program.` (the PT-20 rule that `inventory-live` enforces). It collects the distinct goals in
     code-point order.
  2. It drops every goal that another suite of `gate.toml` already runs as its `make` goal. Today the only one is
     `test-wddm-present-pitch` (suite `present-pitch`). `test_umd_draw.exe` names `umd-sweep`, so it runs here as
     well as in `test-umd`.
  3. For each remaining goal, it runs `make -C windrivers2 <goal>` once
     as a driver gate suite: inside the build view (4.4), with the 8.5 variables (`OSVGPU_GEN`, kit variables,
     `CCACHE_DISABLE=1`, `WINDOWS_TEST_RUNNER` = the toolchain's `wine`), and with the job's private Wine prefix copy.
     Goals run one after another. Each goal's limit is 1,800 s or the time left in the suite's `timeout_s`,
     whichever is less. A goal that fails or times out does not stop the others. A direct-runner goal is `pass`
     when make exits 0, `fail` otherwise, and `timeout` when killed. When the suite's time is used up, the running
     goal is `timeout`, every goal not started is `cannot-run`, the suite status is `timeout`, and the suite log is
     still written (v7.3 revision 3, review PT-01-13 R7). v7.4 r1 (16.4 (b), (c)): `test-gl-*` goals run under
     `osvgpu-xrun` with a private Xvfb, and `vulkan-raster-state-replay` gets `VULKAN_FIXTURE_COMPILER_DIR`. Measured on `c3eda5e6e`: the 40 `offline` rows name 19 distinct goals, and 18 remain after step 2.
     These are 17 direct-runner goals for 21 programs (`test-gl-*`, `test-wddm-*`, `test-active-display-paths`,
     `test-desktop-adapter-identity`, `vulkan-raster-state-replay`) plus `umd-sweep`, which runs 18 rows'
     programs. The suite log `evidence/gate/offline-goals/offline-goals.json` is
     `{schema:"rounds.offline-goals/1", inventory_sha256, goals: [{goal, programs: [..], status: "pass|fail|timeout|cannot-run", exit, duration_ms, log}], exit_code}`.
  4. For goal `umd-sweep`, the suite supplies the compiler inputs that `tools/umd_sweep.sh` supplied, from the
     verified driver toolchain:
     - it copies `<tc>/shader-compiler/build/mesa-nak-windows/src/nouveau/compiler/osvgpu-shader-compiler.dll`,
       `<tc>/shader-compiler/libvkd3d-shader-1.dll`, `libgcc_s_seh-1.dll` and `libwinpthread-1.dll` into
       `<scratch>/umd-sweep-compiler/`;
     - it passes these make arguments: `UMD_SWEEP_COMPILER=<scratch>/umd-sweep-compiler`,
       `UMD_SWEEP_TESS_COMPILER=<scratch>/umd-sweep-compiler/osvgpu-shader-compiler.dll` (the pinned DLL exports
       ordinal 13, `osvgpu_compile_tessellation_pair`, 4.4), `UMD_SWEEP_D3DCOMPILER=<tc>/d3dcompiler/d3dcompiler_47.dll`
       (4.4, v7.3), `WINCC=x86_64-w64-mingw32-gcc-posix`, `WINCXX=x86_64-w64-mingw32-g++-posix` and the 8.5 `WINRC`
       (the script's posix compilers and windres wrapper);
     - it passes no `CC`. The sweep's host programs (PT-39-1: `c_test_umd_sweep_list`, `c_run_umd_sweep`) build
       with `$(CC)`, which is make's built-in `cc` (`CC ?= gcc` at `Makefile:1` does not override a default).
       `cc` and `gcc` are driver toolchain programs (4.4 program list) and exist in the build view; they compile
       only with the host C toolchain files that v7.4 r1 adds (16.4 (a), PT-12-3 review; the v7.3 revision 3
       "needs no addition" was wrong);
     - before running `make` it removes `$(BUILD)/umd-sweep/run/result` if present (v7.3 revision 3, review
       PT-01-13 R7);
     - the goal's verdict is read the way the script read it: `$(BUILD)/umd-sweep/run/result` equal to `passed`
       with make exit 0 is `pass`, `failed` is `fail`, and anything else is `cannot-run`. Every status other than
       `pass` fails the suite.

     **Difference from the old route, accepted:** `umd_sweep.sh` relinked the tree's own compiler
     (`tools/replay_compiler_build.py`, from Mesa build objects). The gate uses the toolchain's pinned compiler, as
     the package build does (4.4 "Shader compiler DLL and the tree"). A tree that changes the compiler is swept
     against the pinned DLL until the coordinator imports a toolchain with a rebuilt one. Building the compiler
     stays outside the round loop (4.4).
  5. **Who supplies what before PT-43.**
     - PT-07 adds `d3dcompiler/` to the toolchain's required content. The coordinator's next `toolchain import`
       delivers it.
     - PT-12 implements both builtins, including the umd-sweep input staging in Rust. It owns the ledger row of
       `tools/umd_sweep.sh` (dest "rounds gate UMD sweep and isolated Wine setup").
     - PT-39 has ported the sweep runner (`c_run_umd_sweep`, PT-39-1). The `umd-sweep` recipe still calls
       `tests/run_umd_sweep.py`. Switching the recipe and the live check's sweep-list rule (the
       `--runner "$(WINDOWS_TEST_RUNNER)"` line and the `PLAIN` list) to the C runner is PT-39's, before PT-43.
       That switch is one patch with the matching change to PT-20's live check (`recipe_runs` in
       `tools/rounds/crates/rounds-core/tests/test_manifests.rs`): the C line passes `$(WINDOWS_TEST_RUNNER)`
       unquoted, and the sweep's program names come from the `X(test_umd_…)` entries of
       `windrivers2/tests/host/test_umd_sweep_cases.h`, not from quoted names in `run_umd_sweep.py`. `inventory-live` must pass
       on that tree, and a mutant that drops one `X(...)` entry must fail it (v7.3 revision 3, PT-39-1 review note).
       The recipe guarantees a verdict file on every path once PT-39-1 finding 1 is fixed (a failed list check writes
       `failed`); `offline-goals` keeps reading a missing verdict as `cannot-run`, which fails the suite either way.
     - PT-39/PT-12 switch the documented operator entry in `windrivers2/mk/tests/README.md` to
       `rounds gate <tree> --suite offline-goals` (which includes the UMD sweep). Before closing either
       legacy row, record the main gate result and an executable-path trace from this entry through the
       C sweep with the verified imported DLL, with no invocation of the legacy shell wrapper or Python
       relinker. Keep the old scripts through PT-43 (§15.2 item 4).

  6. With no `offline` row left after step 2, the suite passes with `cases.total = 0`.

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
  `SUITE` name is the name of the Python module the binary ports (`test_wddm_resource_handles` for
  `c_test_wddm_resource_handles`), unique within `c-tests`. **Suite naming rule (v7.3 revision 3, PT-39-1 review
  item 7):** the suite is the Python module, not the binary. For a binary that ports a whole module and is named
  `c_<module>`, the two coincide. A binary that ports a part of a module or a script-style module keeps a
  descriptive `c_` name and prints that module's name, which is also the `<suite>` of its case IDs and of its
  `case-map.toml` entries; for example `c_test_umd_sweep_list` (the `--check-list` part of `run_umd_sweep.py`)
  prints `SUITE run_umd_sweep`, and no rename is needed. Because `SUITE` names are unique within `c-tests`, at most
  one `test-c` binary ports a given module; a binary outside `test-c` (for example `c_run_umd_sweep`, run by the
  `umd-sweep` goal) is not counted. A suite with no Python counterpart (runner self-tests and `[[c_only]]` suites,
  below) is named after its binary without `c_`. The gate parses the output and fails the suite unless:
  the `SUITES <n>` line is present; exactly `n` `SUITE` lines with distinct names follow it; each has
  `total = passed + failed` and `total` equal to the number of `CASE` lines since the previous `SUITE` line; the
  sum of `failed` is 0; and make exits 0. The gate result carries the summed counts and one entry per suite.
  **Runner self-test (v7.1, PT-37-2 question; review PT-01-7 opinion).** A suite whose name starts with
  `test_ctest_` is the runner's own self-test: it has no Python counterpart (its `SUITE` name is the binary name
  without `c_`), its cases are listed only in `case-compare`'s `c_only` (not a `case-compare` failure), and it must pass like any other suite. Its
  shape is one binary `c_test_ctest_runner` (SUITE `test_ctest_runner`) whose cases run inner failing and hanging
  probes (a hung case, a signal, fork-then-return, fork-then-fail) through `ctest_run_case` in a child with stdout
  captured and stderr discarded (`/dev/null`; v7.4 r4, PT-38-10 review F5: the verdict and reason travel through
  stdout and the report pipe, never stderr text), and assert the timeout, the signal kill and that no descendant
  survives; no inner `CASE` or `SUITE` line reaches the gate's stdout. There are no expected-failure suites.
  **C-only infrastructure suites (v7.2, review PT-23-2 finding 3).** The rule generalises: a `test-c` suite that tests
  test infrastructure and ports no Python module (today `test_native_harness`, PT-23-2) is declared in
  `windrivers2/tests/host/case-map.toml` as

  ```toml
  [[c_only]]
  suite = "test_native_harness"     # the SUITE name; for such a suite, the binary name without a `c_` prefix if any
  reason = "PT-23 native probe harness self-test; no Python counterpart"   # non-empty
  ```

  Such a suite, and every `test_ctest_*` suite (declared or not), must pass like any other; its cases are listed
  in `case-compare`'s `c_only` and are not a `case-compare` failure. A `test_ctest_*` suite needs no declaration,
  and may have one `[[c_only]]` entry (v7.4 r4, PT-38-10 review F1: `case-map.toml` on main declares
  `test_ctest_runner`); that entry is its only declaration and is not a repeat of the implicit recognition by name.
  `case-compare` fails when a `[[c_only]]` suite
  names a Python module that exists (`python-tests::<suite>::…`), when it names a suite that `test-c` did not print,
  or when two `[[c_only]]` entries name the same suite. Any other suite whose name is not a Python module fails `case-compare` as before.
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

`patch_id` (v7.3 revision 5, PT-16-1 question 4) is the first field of `git diff --binary <parent> <commit> | git
patch-id --verbatim` for the queue commit and its parent (the 4.8 diff identity): 40 lowercase hex, never empty.
`submit` refuses an empty diff (4.6 step 2), so a review never sees one. In `merge`, a rebase whose diff becomes
empty (the change is already on `main`) has no patch ID and is `changed diff` (exit 6, the ref `returned`, 4.8
step 1).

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

- **`fails-on-base`.** Applies `test_paths` from the candidate on top of the base tree and reads each named case
  from the base trial (below). It accepts `fail` and `fail-build` and rejects `pass` (and `no-result`).
  `test_paths` must include everything the declared tests need to build on the base, in particular, for a test in a
  new C binary, that binary's `windrivers2/mk/host-tests/<nnn>-*.mk`; otherwise the base trial has no `SUITE` block
  and gives `no-result`/`suite-missing` (v7.3 revision 6, review PT-01-16 N8). Because `fail-build` is any make
  failure before `SUITES` (no binary-name check, which make `-j` makes unreliable), the reviewer of a
  `change.toml` reads `evidence/gate/<suite>/base.log` whenever `status_on_base` is `fail-build`.
- **`mutants`.** Every mutant must apply cleanly and its test must fail. A surviving mutant is reported by name.
- **Selecting a declared C case (v7.3 revision 5, PT-13-1 question 1).** `new_tests` entries and mutant `test`
  values are C case IDs `c-tests::<suite>::<case>` (6.4). Any other form, a duplicate `new_tests` entry, or a
  mutant `name` that is not unique, fails the suite at declaration validation, before any trial, with the reason
  in the suite log. There is no single-case selector: each **trial** runs the complete `c-tests` command (6.4,
  `make -C windrivers2 test-c` with the `c-tests` isolation and `build_jobs`) once in its private scratch checkout,
  and reads the declared cases from its `rounds-ctest` output. One trial serves every `new_tests` entry on the base
  (one base trial), and each mutant has its own trial on its own copy of the candidate. This is sufficient because
  the `test-c` recipe runs every binary whatever an earlier one returned (`… || status=1;` in
  `windrivers2/mk/host-tests/000-c-tests.mk`), so one run prints every case, and a per-case selector would need a
  suite-to-binary map that the suite naming rule (6.4) does not give. Each trial has the `c-tests` entry's
  `timeout_s` (600 s). Its stdout and stderr are the trial log
  `evidence/gate/<suite>/<trial>.log`, with `<trial>` `base` or `mutant-<name>`.
- **Reading a trial (v7.3 revision 5, PT-13-1 question 2).** For a declared case `c-tests::<suite>::<case>`:
  - `timeout` is decided first: a trial killed at its limit is `no-result` with `detail` `timeout`, even without
    a `SUITES` line, never `fail-build` (v7.3 revision 6, review PT-01-16 N7);
  - the trial's make exited non-zero and printed no `SUITES` line (a prerequisite of `test-c` did not build):
    `fail-build`. On the base trial this is accepted (the new test does not build against the base sources;
    the candidate's own `c-tests` suite in the same gate shows that it builds there). On a mutant trial it is not
    a catch: a mutant must build, and its test must fail (`caught: false`);
  - otherwise the case's status comes from the block that ends with the `SUITE <suite> …` line: exactly one
    `CASE <case> PASS` line is `pass`, exactly one `CASE <case> FAIL …` line is `fail`. A non-zero make exit after
    the `SUITES` line is expected (the declared test fails) and does not by itself change the status; a failure of
    any other case or suite of the trial is ignored, so an unrelated failure neither qualifies a new test nor
    kills a mutant;
  - every other outcome is **`no-result`**, with `detail`: `suite-missing` (no `SUITE <suite>` line, for example
    its binary crashed or is not in `test-c`), `case-missing` (the block has no line for the case),
    `case-duplicate` (more than one), `protocol-invalid` (make exited 0 without a `SUITES` line, or the block's
    `SUITE` counts do not match its `CASE` lines, 6.4), or `timeout` (the trial exceeded its timeout; its process
    group is stopped). `no-result` is never accepted and never a catch: in `fails_on_base` it gives
    `accepted: false`, in `mutants` `caught: false`, and the suite fails. The suite log names the case, the trial
    and the reason. (PT-13-1 recorded such a case as `fail` with `accepted: false`; that is corrected, because
    `fail` is always accepted.)
  - `detail` is non-null exactly when the status is `no-result`. In `mutants`, `test_status` is null exactly when
    `applied` is false (the mutant patch did not apply; the suite fails), and `caught` is true exactly when
    `test_status` is `fail`.
- **`default-unchanged`.** Runs `build --compare <base> <tree> --profile default` (4.3: the candidate is built with
  the base key's identity, so different version allocations never cause a difference). With `gated = true`, any
  entry in `compare[].differs` with `gated: true` (the driver package, 4.3 `--compare` step 3; v7, review PT-01-6
  R3) fails the check; `gated: false` entries (test programs and the ISO) are listed and never fail it. The gate
  result lists every entry with both digests and `gated`. With `gated = false` the differences are reported and the
  check passes. PT-10 implements `--compare`, the check and
  the gate block `default_unchanged`; PT-12's gate runs the check like any other (v6, review PT-01-5 R1). The
  `default` profile sets no symbols, so 6.2's CodeView mask never applies here; an entry with `masked: true` (another
  profile's `--compare`) never fails the check (v7.2).
  - **Profiles without a counterpart (v7.3 revision 7, PT-10-1).** The check compares `default` only, and only
    `default` ships binaries (it is the "Shipped configuration" of 6.6; other profiles are trial builds and never
    ship). A profile that the candidate adds, or that it removes, is not built and never gates. The check lists
    the candidate's added profiles in `default_unchanged.candidate_only_profiles` (6.1, code-point order) and in the
    suite log; a removed profile is named in the suite log only. If `default` is missing from either side's
    `profiles.toml`, no comparison is possible: the suite is `fail`, the suite log names the side, and
    `default_unchanged` is null (brief rule 6: no gate passes without the comparison). Tests (PT-10): a candidate
    that adds profile `x` passes with `candidate_only_profiles: ["x"]` and builds no `x`; `rounds build --compare`
    on the same pair lists `x` in `compare_unmatched.candidate_only` and has no `compare[]` entry for it; a
    candidate without `default` fails the suite. Mutant: comparing a candidate-only profile against an empty base
    (it then reports every file as a difference).

### 6.9 Test manifest, `windrivers2/tests/<name>.test.toml` (PT-20)

**Support files (owner 2026-12-07).** Optional `support_files` defaults to an empty list of plain filenames.
The build makes each file and includes it with its SHA-256 in the artifact beside the executable (4.3).
Runs require the files before guest preparation and stage them through the same transfer as the executable (4.9).
The binding records them with role `support-file` and treats a hash mismatch like an executable mismatch.
The executable runs from its directory. Tests with support files measure references without reusing executable-only cache keys.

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

**Interactive qualification plans (#478, #481).** A manifest may set `qualification` to a registry
variant below. Each uses `session = "interactive"`, `precondition = "desktop"` and
`reference = "none"`. Its existing `args` list contains the listed workload flags and values
(with legacy defaults if omitted), never executable, host, slot, policy, output or expected identity
overrides. Durations and counts must be positive and the work must fit `timeout_s` for the whole test.
Device and package identities come from the run binding. `collectors` must match the listed set.

| Variant | Manifest inputs beyond common fields | Required collectors | Verdict owner |
|---|---|---|---|
| `firefox` | `--webgl 1\|2` (default 2) | `visible_canvas`, `firefox_launch_boundary`, `firefox_gpu_activity` (strict) | PT-36 plan combines the collectors with page readback and renderer verdicts |
| `edge-desktop` | `--display <device>` (primary by default), `--seconds <n>` | none | PT-36 plan judges repeated colour blocks, renderer and legacy GPU observations |
| `desktop-updates` | `--display <device>` (legacy default) | none | PT-36 plan judges incremental and unchanged compositions |
| `display-changes` | `--topologies <comma-list>`, `--resolutions <comma-list>` | none | PT-36 plan judges legacy topology, mode and update sequence and restores topology |
| `window-drag` | `--attempts <n>`, `--method setcursor\|sendinput`, `--settle-ms <n>` | none | PT-36 plan judges legacy hit, response, move and position observations |
| `flip-logon` | `cold = true`, `--per-arm <n>`, `--block <n>`, `--logon-limit-s <n>` | none | PT-36 plan judges legacy per-boot logon, driver and host checks |
| `dwm-soak` | `cold = true`, `--seconds <n>` | `dwm_soak` | PT-35 collector judges one boot (§16.8) |
| `desktop-paint` | built `program`, `--display <device>`, `--budget-ms <n>`, `--watchdog-ms <n>` | `desktop_paint_recovery` | PT-35 collector judges verified exec and frames (§16.8) |

PT-36 owns the typed console workloads and per-boot flip receipt producer, using PT-19's
console worker and host cold-boot operations. Flip-logon retains the legacy per-boot diagnostics;
the standalone flip-order judge is not a required verdict for that workload. Other legacy
workload constants and verdict details come from the corresponding scripts and fixtures.

Paint uses the normal artifact, inventory and exec rules. The dispatcher supplies argv
`[observed_display, budget_ms, ROUNDS_OUT_DIR/result.frames]` to the approved probe, with the
watchdog bounded by the remaining test deadline. The other entries omit `program`,
`expected_exit` and `legacy_exit_line` and use empty `judged`, `compare` and `reference_args`.
They have no make target, do not satisfy executable inventory coverage and cannot be a
`run:<name>` target. Duplicate invocation validation uses `qualification` in place of
`program`. Stage browser workload content from the job's source tree and use the §9.4.9 browser
pins. Refuse unknown variants, arguments or collector sets before guest work. The dispatcher
and manifest gate use this same registry and publish through §§6.1/8.4.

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
  it in the same patch, with a test for `(?-u:\xFF)` (valid) and an over-size pattern (invalid) (done in
  PT-23-3/-4, `cfdf400e1`; since then no member uses `regex_syntax` directly, 1.4; v7.3 revision 7, review PT-01-17
  N1). Patterns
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
(the 4.3 spelling, v7) resolves for every manifest that names a `program` (see the
program-less qualification exception above). PT-04 and PT-24 provide the targets.

**Verdict.** A test passes if and only if all of these hold:

1. `exit_code == expected_exit`;
2. the last non-empty stdout line is exactly `EXIT <expected_exit>` (`exit_line_ok`). The PT-23 harness prints it.
   `exit_line_ok` is decided by that line **alone**, never by the process exit code, which rule 1 and the
   `exit_code` field cover (v7.3 revision 6, review PT-23-4 finding 3: `verdict.rs:60-64` also folds in rule 1;
   the pass/fail status is the same either way, but the field must not blame a correct line). PT-23's follow-up
   drops `expected_exit_ok &&` from `verdict.rs:62` and inverts `tests/verdict.rs:50` (stdout ending `EXIT 2`,
   expected 2, process exit 0: `exit_line_ok` true, status `fail` by rule 1). With `legacy_exit_line = true` the
   field is `true`, as now.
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

The reason14 trace profile is the last step of an executable test. It starts
after preconditions and reference capture, and stops after the executable
returns, including on an exec refusal with the runner still connected. It
records DxgKrnl at level 4 with all keywords and Kernel-Process at level 4
with process-lifetime keyword 0x10. The executable's verdict remains separate
from the trace contents.

`trace:d3d-probe` delegates image capture and interactive launch to the runner in one
operation. It requires the staged `osvgpu-api-probe.exe`, exactly one Direct3D mode and
`reference = "none"`. The scheduler judges the probe's stdout and exit and retains
the trace and receipt alongside the test logs.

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
  build/compare-<profile>-base.log  build/compare-<profile>-candidate.log   (v7.3 revision 10, review PT-01-20 N5:
                                    the build log of each compare side built in the job, 3.3, 4.3)
  gate/<suite>/log.txt
  host/domain.xml  host/qemu.log  host/journal.txt  host/commands.jsonl
  guest/runner.jsonl  guest/setupapi.dev.log  guest/eventlog/<channel>.evtx  guest/dumps/<name>.dmp
  guest/ringlog.bin  guest/ringlog.txt  guest/traces/<name>.etl
  tests/<test-name>/stdout.txt  stderr.txt  judged.txt  files/<name>
  references/<capture-key>.json      (pointer to tmp/artifacts/references/<key>/)
  collectors/<name>/<outputs>
```

- Every file under `evidence/` has an entry in the `evidence` array of `result.json`.
- The job directory (`tmp/jobs/<job>/` and `tmp/runs/<job>/` together) must stay at or under 10 GiB of allocated
  space (8.7, v7.3 revision 6). 8.7 enforces this
  during the job. Evidence beyond the cap is not pulled.

### 7.2 Atomic finish

`result.json` is written last, atomically (8.1). A `runs/<job>/` without `result.json` is an unfinished job.
`result show` reports it as pending (exit 7) while its job lock is held, and recovery (8.3) finishes it otherwise.
A job kept after a failed Wine stop (8.3 b) whose `result.json` is not written (case 2) is not pending:
`result show` of it is refused (2), `refused: <job-id> is kept after a failed Wine stop (rounds recover --retry)`
(v7.3 revision 6, review PT-01-16 F3; so are `verify`, `diff` and `post`, 16.10 D5 row "kept", v7.4 r4). A case-1 kept job has its `result.json`, and `result show` returns it
(v7.3 revision 7, review PT-01-17 N2).

### 7.3 Card comment template (`result post`)

```
rounds <kind> <job-id>: <STATUS>
tree <short> profile <p> artifact <short key> base <base-id> slot <slot> windows <build> host <nvidia ver>
<per test: "  <name>: <status> (exit <code>, expected <e>)[, reference <kind> <short capture>]">
infra: <n> events (<kinds>)
evidence: tmp/runs/<job-id>/ (result.json sha256 <short>); removed by gc when the card is Done
```

The comment attaches `result.json`, which is the permanent record (4.14). It is generated, and nobody edits it.

**Formatting (v7.3 revision 3, PT-34-1).** `<STATUS>` is the result status in upper case. `<short>` is the first 8
characters of a digest, tree ID or key. A null exit is written `null`. The second line and the per-test lines are
written only for `run` results; other kinds have the first line, the `infra` line and the `evidence` line only.
For a `run` result whose `binding` is null (6.1 check 2) the second line is omitted, and the per-test lines are
written (v7.4 r10, PT-34-5 review N4).
The `, reference …` part is omitted when the reference kind is `none`. The `infra` line lists the distinct event
kinds in code-point order, comma-separated; with no events it is `infra: 0 events`. Judged-line text is not in
the comment; it is in the attachment and in `result diff`. Every line ends with `\n`, including the last. The
golden test `tools/rounds/tests/fixtures/results/run-comment.txt` pins the bytes.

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
| `scheduler` | queue, admission and slot state transitions; job creation (3.3 steps 1–5); the `work start` choice of `n` and its `intent` (4.2, v7.1); never held across a clone or other git command | 30 s, then 4; a job's end steps 1 and 5 (3.3): no limit, the wait is retried (v7.4 r6, review PT-01-27 S1; 16.11 D5) |
| `work-<card>-<n>` | one `work start` reservation from `intent` to `created` (4.2, v7.1) | not waited (`LOCK_NB`) |
| `src-main` | fast-forward of `W/src` | 300 s, then 4 |
| `serve` | one `serve` instance | not waited; a second `serve` is refused (2) |
| `toolchain` | one `toolchain import` or `nvos inputs import` (v7.3, 4.17) at a time, its partial directories against recovery, and its publish against `gc --apply` (4.4, v7.2) | not waited (`LOCK_NB`): an import is refused (2) when it is held; recovery skips `toolchain-partial` and `nvos-inputs-partial` entries (v7.3 revision 3); `gc` removes no toolchain in that run |
| `post-<job-id>` | (v7.4 r4, review PT-34-2 should-fix 3) one post of a job's result at a time: `posts/<job-id>.json` and its board calls, for `result post`, `serve`'s retry and the job's own post step (4.9 step 14) | 240 s, then 4 (`result post`: error document `detail {step: "post-lock", timeout_s: 240}`; `serve`'s retry: taken `LOCK_NB` instead, on a `serve` worker thread, never the dispatch thread (16.11 D11); held → the record is left to the next 10-minute retry (v7.4 r5, review PT-01-26 nit 4); the job's post step: the post is left to `serve`'s retry, 4.13, and the job's status is unchanged). Never removed: one empty file per posted job, like the post records (3.2) |

**Lock order (v7.1, review PT-01-7 F2; completed in v7.2).** A process that holds more than one of these locks takes
them in the order

`serve`, `scheduler`, `slot-<slot>`, `work-<card>-<n>`, `mirror`, `src-main`, `artifact-<key>`, `versions`,
`toolchain`, `post-<job-id>`, `ledger`

and never waits for an earlier one while holding a later one. `post-<job-id>` (v7.4 r4) is waited for holding at
most `serve` or the job's own `slot-<slot>`, and its holder takes no other lock (a post appends nothing to the
ledger). A lock taken only with `LOCK_NB` (`serve`,
`work-<card>-<n>`, `toolchain`, `slot-<slot>`, and `artifact-<key>` in recovery) never waits, so it cannot close a
wait cycle; its place in the order says which locks its holder may still wait for.

- `serve` is held for the daemon's lifetime; everything `serve` does follows the rest of the order.
- `slot-<slot>` is taken `LOCK_NB` by the job that admission (under `scheduler`) marked as the slot's lease, and held
  for that job: the process that runs the job (a `serve` worker thread or the CLI) opens the file itself, with its own
  open file description, after `scheduler` is released and before the job's next step; `EWOULDBLOCK` there is
  `internal` (70) (v7.4 r3, 16.11 D2). A run job holding it may later wait for `scheduler` for a slot state transition: this is allowed
  because `slot-<slot>` is never waited for (v7.2). A live job releases `slot-<slot>` only inside a `scheduler`
  hold, after writing that slot's record and before releasing `scheduler`: its end-step-5 hold, or the one hold of a
  failed finish (3.3 "Finish error with leased slots"; review PT-01-33 B1). So a slot the scheduler can lease again
  is never still locked by its previous job, whose lock would make the next lessee's `LOCK_NB` fail with `internal`
  (70). Only a job process that dies (is killed) before end step 5, or whose slot-record write fails (3.3; the
  record then stays `leased`, which is never leased again, so closing the lock is harmless), leaves the record
  `leased`, and recovery releases it once the job is no longer live, to the D9 state for the job's status (16.11
  D8: the `slot-lease` hook, or, for a job that had already released its `slot-lease` resource, such as a failed
  finish, the released-slot pass after `result.json` is published; v7.4 r11, review PT-01-35 S1, N2) (v7.4 r10,
  PT-01-32 Q2; review PT-01-34 nit 3).
- `artifact-<key>` and `versions` (v7.2 revision 2, F1; PT-06-2 review finding 4). A build job takes
  `artifact-<key>` after admission has released `scheduler`, and does whatever it needs under `mirror` (for example
  reading the tree into `<scratch>/src`) before it takes `artifact-<key>`. A holder of `artifact-<key>` may take
  `versions` and `ledger`, and nothing else; `versions` nests only `ledger`. Neither is taken or waited for while
  holding `scheduler`, `mirror`, `src-main` or `toolchain`, except recovery's `LOCK_NB` test of `artifact-<key>`
  under `scheduler` (8.3 a). The build releases `artifact-<key>` after the publish rename (or after removing its own
  partial on failure) and before the job's end steps (3.3). A requester that waits for `artifact-<key>` holds no
  other lock while it waits. A build passes its admission, including 8.6's heavy-step check before the compile,
  under `scheduler` before it takes `artifact-<key>`, and never waits for `scheduler` while holding it; a cache hit
  takes neither (4.3 "Admission only when a build runs", v7.3 revision 6; `--verify-repro` and `--compare` are never
  cache hits, revision 7). A compile that takes no `artifact-<key>` (the second `--verify-repro` build, a compare
  build) passes its heavy-step admission after any `artifact-<key>` of the job is released, so no holder of
  `artifact-<key>` waits for `scheduler` (v7.3 revision 8, review PT-01-18 N5). Once it holds
  `artifact-<key>`, it checks again whether the key is published and, if so, reuses it (4.3); `--verify-repro` side A instead
  releases it and compiles anyway (4.3 "Side A and `artifact-<key>`", v7.3 revision 9, review PT-01-19 F4). **Run
  jobs (v7.4 r3, PT-22-1 review D2; replaces the v7.2 revision 3 sentence, which contradicted 8.6's `no-slot`
  admission reason).** A run job is leased its slot at admission (4.9 step 1) and holds `slot-<slot>` while it does
  its artifact step (step 3), so it may wait for `artifact-<key>` (and for `scheduler`, for that build's heavy-step
  admission) while holding `slot-<slot>`. This follows the order (`slot-<slot>` comes before both `artifact-<key>`
  and every lock but `serve` and `scheduler`) and `slot-<slot>` is only ever taken `LOCK_NB`, so it closes no wait
  cycle. The cost is a slot held idle during a cache-miss build; usually a run's artifact is already published by
  its gate (a cache hit). The base side of `--compare` (4.3) holds no slot.
- **v7.4 r1 (16.3).** `gc --apply` holds `scheduler` with `mirror` (taken `LOCK_NB`) for its WIP ref re-read and one
  `git update-ref --stdin` deletion (30 s), the only git command allowed under `scheduler`; with `toolchain`
  (`LOCK_NB`) for its toolchain re-read and renames; and with `artifact-<key>` (`LOCK_NB`) around an artifact removal.
- `toolchain import` and `nvos inputs import` (v7.3; revision 3, review PT-01-13 R4) take `toolchain` while they still hold `scheduler`, and afterwards hold only `toolchain` and
  `ledger`. Recovery and `gc --apply` hold `toolchain` only around their `toolchain-partial` or toolchain removals,
  and take no lock but `ledger` while holding it.
- `ledger` is innermost and held only around an append, or an append with its 3.3 `removed` check (8.1); no command
  holds it across a git command or a removal.

`work start` (4.2), recovery (8.3), merge (4.8 step 4, 8.3 e), builds (4.3, PT-09), `gc` (4.14) and `recover --retry`
(4.16, v7.3 revision 5: `scheduler`, then the job's `job.lock` with `LOCK_NB`, then `ledger` around appends) follow it.
`queue refs` (4.10) takes no lock. The `serve stop` client takes no lock; `serve`, holding only `serve`, stops
admitting (taking `scheduler` only for that state change, as for any admission decision) and waits for its running
jobs **without** holding `scheduler`, then releases `serve` (v7.3 revision 6, review PT-01-16 F6: waiting under
`scheduler` would deadlock with a job's heavy-step admission, 8.6).

On Edi, the tool uses the existing `/mnt/vgpu/ledger.lock` and a per-slot lock on `slots/<slot>/slot.json` (10.1).

### 8.3 Job state machine and recovery

`job.json.state` moves through `admitted → running:<step> → finishing → done:<status>`. Each transition is an atomic
rewrite, and each step start and end is a line in `steps.jsonl`. A waiting job (`queued`) exists only in
`state/queue/`, so recovery never touches it.

Recovery runs at the start of every `rounds` process that takes the `scheduler` lock, and at `serve` start. It holds
the `scheduler` lock for the whole recovery and takes the `ledger` lock **only around each append** (8.1), never
across a kill wait, `wineserver -k` or a recovery hook (v5, review PT-01-4 S7). Commands that only append to the
ledger therefore keep working during a long recovery; commands that need `scheduler` wait for it under its 30 s
limit (8.2; a job's end steps 1 and 5 wait without a limit, v7.4 r6, 16.11 D5). Recovery takes the `mirror` lock only inside rule (e), around each mirror read or ref update, never for
the whole pass (v6, review PT-15-2 A5).

**The `mirror` rule PT-15 must meet** (v7.3 revision 3; the routing item "PT-15 `recover()` holds `mirror`" of reviews
PT-01-9 and PT-01-10). Recovery holds `mirror` only around one ref entry at a time:

- a rule (a) entry that names a `ref` (kinds `wip-ref`, `queue-ref`; `intent` or `removing`): the ref read or update
  in the mirror and that entry's ledger append (`ledger` nests inside `mirror`, 8.2);
- a rule (e) mirror read or ref update.

It takes `mirror` with the 300 s wait of 8.2 (allowed: it holds only `scheduler`, which is earlier in the order) and
releases it before the next entry. It never holds `mirror` across rule (b) (a dead job, its kill waits, `wineserver
-k` or a recovery hook), across a path removal, across a `toolchain` or `artifact-<key>` test, or for the whole
pass. Taking `mirror` once at the top of `recover()` (as base `0baec4d00` did, `job.rs:338`) violates the rule.
Main `9670c2e4b` conforms: `job.rs:448` takes it only in the ref branch, and `job/tests.rs:637` checks that a
recovery hook runs without `mirror`. No further PT-15 change is owed for this item.

Every rule (a)–(f) is idempotent and driven from the ledger:

- **(a) Unfinished ledger records.**
  - Kind `work` without `created` (path present or not): first the reservation lock test of 4.2; held means skip (v7.1).
  - Kind `mirror` `intent` without `created` (path present or not; v7.3, review PT-15-4 note 3, as PT-15-4
    implements and tests it): only `work start` initialises the mirror, and only while it holds its reservation
    (4.2). Recovery skips the entry in this pass while **any** `work` `intent` without `created` whose path is directly
    below `tmp/work/` (its parent is `tmp/work`; v7.3 revision 3, N8) has its reservation lock `work-<card>-<n>` held (the same `LOCK_NB` test without `O_CREAT`; a
    missing lock file is not held), or when the ledger's latest record for the entry, read again after that test, is
    no longer this `intent`. Otherwise the entry falls to the rules below (no path: `failed`; path present: "any
    other kind", `failed` with `keep = true`). Recovery takes no `mirror` lock for this test (rule (e) stays the only
    place it takes `mirror`). Test: a live reservation keeps a `mirror` `intent` unfinished across a recovery pass;
    mutant: ignoring live starts during the mirror check.
  - An `intent` without `created`, for a path that does not exist: append `failed`.
  - An `intent` without `created`, for a path that exists:
    - kind `job` is handled by (b);
    - kind `artifact-partial`, `toolchain-partial` or `nvos-inputs-partial` (v7.3, 4.17; handled exactly as
      `toolchain-partial`, under the same `toolchain` test): remove the path, then append `failed`. For kind
      `toolchain-partial`, recovery takes `toolchain` with `LOCK_NB` before the first such entry of the pass. It
      holds it until it has handled every `toolchain-partial` entry, and releases it before any other rule. Recovery
      handles all `toolchain-partial` entries (and, v7.3, `nvos-inputs-partial`) of the pass together, after the
      other rule (a) entries, so no `artifact-partial` test or other rule (a) entry falls inside the hold (v7.2
      revision 3, F7). If it is held (a live import, or `gc --apply` removing toolchains), every `toolchain-partial`
      and `nvos-inputs-partial` entry is skipped in this pass (v7.2; v7.1 had no liveness test; v7.3 revision 3,
      review PT-01-13 R4). For kind `artifact-partial` (`tmp/artifacts/<key>.partial.<job>/`),
      recovery likewise tries `artifact-<key>` with `LOCK_NB` for that entry and releases it right after the entry;
      held means a live build of that key, and the entry is skipped in this pass (v7.2 revision 2, F1: v7.1 had the
      same gap for a live build's partial);
    - any other kind: append `failed` with `keep = true`, and report it in `status`. The coordinator decides; nothing
      is guessed.
  - A `removing` without `removed`: remove the path again (exact path), then append `removed` under the 3.3 "One
    `removed` per entry" check, so a recovery racing a live end step 5 never doubles it (v7.1, review PT-01-7 N3).
    Since v7.4 r10 a live end step 5 removes `tmp/jobs/<job>/` under `scheduler`, which recovery holds for its whole
    pass, so that race cannot happen for a job entry. The check stays as a guard and keeps its existing tests;
    builders add no test for a live end step 5 overlapping recovery (review PT-01-33 nit 3).
- **(b) Dead jobs.** A `tmp/jobs/<job>` whose `job.lock` is free (no live owner). A job whose ledger entry ends in
  `failed` with `keep = true` (a failed Wine stop, below) is not a dead job to recover: it is listed in `status` and
  skipped (v7.3 revision 4). Recovery opens an existing
  `job.lock` **without `O_CREAT`** and tries `flock(LOCK_EX | LOCK_NB)`: held means a live owner (skip); `ENOENT`
  is read with the ledger (v7, review PT-01-6 R2). If the ledger has a `created` line for the job, the owner is in
  end step 5 (its removal unlinked `job.lock`) or died there: skip it in this pass; rule (a)'s `removing` rule
  finishes a dead removal. Since v7.4 r10 an owner cannot be inside a live end step 5 while recovery runs (that step
  runs under `scheduler`, 3.3), so only the "died there" case occurs; the rule is unchanged and builders add no test
  for the live case (review PT-01-33 nit 3). With no `created` line, the creator died between `mkdir` and `job.lock` (3.3 steps 2–3),
  or a recovery died while removing the directory in case 1 or 5. No live process can own it, because 3.3 creation
  runs under the `scheduler` lock, which recovery holds. Classify it by cases 1–6 as for a free lock: case 1 when
  `result.json` exists, otherwise case 5. Recovery never creates `job.lock`. Recovery classifies a dead job by evidence, in this order (v5, review PT-01-4 R1; the end steps are
  those of 3.3), and applies the first that matches. A `job.json` that exists but cannot be read or parsed matches
  no case: writes are atomic (8.1), so no kill produces one; leave the directory untouched and report `internal`
  (70) in `status` (v6, review PT-15-2 conformance item 6).
  1. **`tmp/runs/<job>/result.json` exists** (killed after end step 4): the result is final and is never rewritten.
     Do exactly this and nothing else (no other case, no events, `logs/` untouched; v6, review PT-15-2 conformance
     item 4): if `scratch/` still exists, stop an unfinished `wineserver -k` or `wine-stop-retry` step recorded in
     the current journal (3.3; v7.3 revision 6, review PT-01-16 F1; in case 1 only `tmp/jobs/<job>/steps.jsonl`
     can end so, revision 7, review PT-01-17 N5) (group rules of case 4 step 1; v7.1, review PT-15-3 finding 7), run the Wine stop below (if `scratch/wine` exists; v7.3 revision 4)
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
       is not an end line (note lines skipped, 3.3; v7.4 r7), the tool decides which process group is the step's, kills it, and waits for it to empty.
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
         `scratch/wine` copy, recovery (and every normal job end) then runs the **Wine stop** (after step 5 of this list) before removing
         `scratch/`.

    2. **Orphaned host steps.** A host step's local process is the `ssh` client, which step 1 kills. On Edi,
       `rounds host` treats EOF on its stdin as cancellation (10.1) and releases its locks. The next host step for
       that slot waits on the Edi per-slot lock (10.1) within its own timeout (8.4), so it never overlaps the dying
       one; if the lock is not free in time, it ends `infra`.
    3. Append the infra event `tool-recovered` with the last step (note lines skipped, 3.3; v7.4 r8, review
       PT-01-29 nit 4).
    4. **Native resources** (rule f): run the registered recovery hook of each resource in `job.json.resources`, in
       the order of (f). A hook may add infra events and evidence and may set the status to `quarantined`.
       When `slot-lease` returns `keep: true` (§16.8), record `failed` with `keep = true` and
       `detail.reason = "paint-retained"` and end this pass before step 5.
    5. Finish through the end steps 1–5 of 3.3: rewrite `job.json` as `done:infra` (or `done:quarantined` if a hook
       set it) with every end field, filled from the pending result envelope in the job's ledger `intent` (3.2) and
       the events above; move the logs; stop Wine and remove `scratch/`; write `result.json`; remove the directory.
       The order is the same for normal and recovered jobs, so a kill during recovery is itself recovered by cases
       1–3.

  **Wine stop (3.3 step 3; recovery cases 1, 2 and 4; v7.3 revision 4, PT-15-5 review findings 1 and 3; placed after case 4 step 5 in revision 6, review PT-01-16 F5).** The stop
  is judged by an observable post-condition, never by the `wineserver -k` exit status alone.

  *Measured on aiswarm, Wine `wine-11.0 (debian 11.0~repack-1)`, 2026-12-03* (`env -i`, private empty prefix and
  `TMPDIR` in the run dir; `tmp/runs/PT-01/r15-20261204T0225Z/logs/wineserver-k-measure3.log`; the review's
  `logs/host-wineserver-k-exit.log` agrees):
  - `wineserver -k` with no server exits **1** in about 4 ms: prefix never started, server already gone (it exits on
    its own about 3 s after its last client, per the review), prefix directory missing, and also **while a server is
    alive** when `-k` runs with another `TMPDIR`. Wine 11 puts the server socket in
    `$TMPDIR/wine-XXXXXX/server-<dev>-<ino>/` (there is no `/run/user/<uid>` on aiswarm) and records `wine-XXXXXX`
    in `<prefix>/wineserver`; a client with another `TMPDIR` does not find it. Exit 1 therefore does not prove that no
    server runs.
  - With a server alive and the same `TMPDIR`, `-k` exits **0** after about 2.26 s, once the server is gone.
  - The server process has `comm` `wineserver64`, `exe` `/usr/lib/x86_64-linux-gnu/wine/wineserver`, is its own
    session and group leader with parent 1, and carries its starting client's environment, including
    `WINEPREFIX=<prefix>`. Its working directory is the socket directory.

  *Prefix scan `S(P)`*, with `P` the absolute `scratch/wine` path the tool set in `WINEPREFIX` (8.5; the build view
  binds the job's `<scratch>` at the same path, for every build side too (4.4), so `P` is the same string inside and outside the view): for every numeric
  `/proc/<pid>` except the tool's own PID, read `/proc/<pid>/environ` and split it on NUL. The process matches when
  one entry is byte-equal to `WINEPREFIX=<P>` and field 3 of `/proc/<pid>/stat` is not `Z` (zombies hold no files;
  field 3 is the first field after the **last** `)`, because a `comm` may contain spaces or parentheses; the same
  parsing applies to fields 5 and 22 in case 4 step 1; v7.3 revision 6, review PT-01-16 N3).
  Any matching process counts, not only `wineserver64`: a Wine client that escaped its group keeps the server and
  the prefix in use too. A read that fails with `ENOENT` or `ESRCH` means the process has exited and is skipped;
  `EACCES` is skipped when the `Uid` line of `/proc/<pid>/status` (real uid) differs from the tool's real uid, read
  from `/proc/self/status` (1.4 allows no `getuid`), since Wine
  runs as the job's user; any other read error is the cause `scan-error`. No signal is used for the test (no
  `kill(pid, 0)`, 1.4). `S(P)` returns `{pid, comm}` of each match.
  **Empty environments (v7.4 r2, 16.7; review PT-01-23 B5, PT-15-8 review N4).** A process that is not a zombie and
  not a kernel thread (flag `PF_KTHREAD`, `0x00200000`, in field 9 of `/proc/<pid>/stat`, parsed after the last
  `)`) and whose environ reads empty is *unknown*: it may be inside `execve` (for example a `setsid wine foo &`
  client of a step that has just exited). `S(P)` re-reads each unknown process every 100 ms for up to 1 s and
  judges it by its first non-empty read; all unknown processes of one scan share one 1 s window (v7.4 r3, nit 4), so n
  of them cost at most 1 s per scan; one that still reads empty after 1 s has an empty environment and does not
  match (an `env -i` process cannot carry `WINEPREFIX=<P>`, and treating it as `scan-error` would let any such
  process on aiswarm fail every job's Wine stop). A read error during a re-read follows the rules above. This
  applies to every use of `S(P)`: procedure steps 2, 3 and 5, the stops after builds and gate Wine suites, the
  job-end stop, recovery's stop and `recover --retry`. It does not change recovery's single `ROUNDS_STEP` marker
  scan of "Only a `spawning` line" below, nor the recorder reaper (9.8). Test (PT-15): a stubbed scan source in which
  the carrier reads empty for 300 ms and then shows `WINEPREFIX=<P>` gives a non-empty `S(P)`; a process that reads
  empty for 2 s gives an empty `S(P)` after 1 s. Mutant: an empty read taken as "no match" without the re-read
  (caught by the first test).

  *Procedure* (all of it under the job's existing locks; at most one `wineserver -k` per attempt):
  1. If `scratch/wine` does not exist, the stop is done.
  2. `S(P)` empty: the post-condition already holds. No `wineserver -k` runs, the toolchain is not opened and no step
     line is written. This is the normal case at job end, when the server has exited on its own or never started.
  3. `S(P)` not empty: open the job's toolchain `inputs.toolchain` with `Verified::open_inventory` and name the
     program with `program("wineserver")` (4.4). If either fails (`NotFound`: removed; `InvalidData`/`refused …
     modified`: changed by a host upgrade; `TimedOut`), no program is executed: poll `S(P)` every 100 ms for up to
     30 s, because the server may still be exiting on its own. Empty within that time: the stop is done. Otherwise
     the cause is `toolchain-unverified`.
  4. Run `<toolchain>/bin/wineserver -k` as built (the `spawning` and start lines, the `ROUNDS_STEP` marker,
     `env_clear`, `WINEPREFIX=<P>`, `HOME=<scratch>/home`, and `TMPDIR=<scratch>/tmp`, which must be the `TMPDIR`
     every Wine step of the job had (8.5), so that `-k` finds the socket). Wait up to 30 s for it to exit; on timeout
     stop its group as in step 1 of case 4 and the cause is `kill-timeout`.
  5. The exit status is recorded, not judged: 0 (a server was stopped) and 1 (none reachable) are the documented
     outcomes, and any other status (another code, or a signal) is recorded the same way. Then poll `S(P)` every
     100 ms for up to 30 s from the exit. Empty: the stop is done; append the step's end line with `exit_code` (the
     integer, or null for a signal; a new optional field of `steps.jsonl` end lines, written only by the steps `wineserver -k` and
     `wine-stop-retry`, in the job's current journal, 3.3).
     Not empty: the cause is `server-alive` (for example a server reached through another `TMPDIR`).

  *Outcomes.*
  - **Done:** remove `scratch/` and continue with the next end step. `scratch/tmp/wine-XXXXXX/` (the lock file
    Wine leaves) goes with it.
  - **Failed** (a cause from `toolchain-unverified`, `kill-timeout`, `server-alive`, `scan-error`): nothing under
    `scratch/` or `tmp/jobs/<job>/` is touched.
    - At a normal job end (3.3 step 3) the owner exits `internal` (70), reports the cause in `status` and leaves the
      directory; recovery finds it at the next pass (case 2, or case 1 if `result.json` was already written).
    - In recovery, after one attempt, recovery appends to the job's ledger entry `failed` with `keep = true` and
      `detail {reason: "wine-stop", cause, digest: inputs.toolchain, processes: [{pid, comm}], message, retries: 0}` (3.2) under
      the `ledger` lock, and reports the entry in `status` with that detail. A job whose ledger entry ends in such a
      `failed` line is skipped by every later pass of rules (a) and (b) and listed in `status` only, so recovery
      neither loops nor re-verifies a toolchain under `scheduler` on every pass (the 3.3 third ledger sequence).
      This is the same principle as rule (a)'s "any other kind": the coordinator decides, nothing is guessed, and no
      process is killed without the group proof of case 4 step 1 (a Wine server is never killed by signal; it is
      stopped only by `wineserver -k` from a verified toolchain). The coordinator releases the job with
      `rounds recover --retry <job-id>` (4.16, v7.3 revision 5); that command is the only way such an entry is
      acted on again.
  - A toolchain that cannot verify does not block the stop when no process of the prefix lives (step 2), which is
    the usual state of a dead job, so a host upgrade or a removed toolchain blocks only a job whose Wine is really
    still running. `gc` keeps the toolchain of every uncleaned job anyway (4.14 item 8).

  *Tests PT-15 adds* (offline, in `rounds-core`; `env_clear`, `HOME`, `TMPDIR` and `WINEPREFIX` inside the test's
  temporary directory; `/root/.wine` is never used; they run only where `/usr/bin/wineserver` exists and are
  reported `ignored` with the reason elsewhere):
  - **real `-k` on an empty private prefix** (about 0.1 s): a PT-07-shaped toolchain whose `bin/wineserver` chain
    ends at the host's real `wineserver` (`system` and `link` lines from the host) and an empty `scratch/wine`. To
    reach step 4 without a server, the test spawns `/usr/bin/sleep 1` with `WINEPREFIX=<P>` in its environment (a
    matching non-Wine process that exits by itself). Expects one real `-k` with `exit_code` 1 on the end line, the
    post-condition met within the poll, `scratch/` removed and the job `done:<status>` with its result;
  - **real `-k` with a running server**: start `wineserver -p 30` with the job's `WINEPREFIX` and `TMPDIR`, then
    finish the job; expects one `-k` with exit 0, `S(P)` empty after it, and `scratch/` removed (about 2.3 s);
  - **no process, no toolchain**: `scratch/wine` exists, `S(P)` is empty and the toolchain directory is removed;
    expects the stop done without opening the toolchain;
  - **server alive, `-k` through another `TMPDIR`**: start a real server with `TMPDIR=A` and finish with the job's
    `TMPDIR=B`; expects exit 1, cause `server-alive` after 30 s (the test shortens the wait through a
    `#[cfg(test)]` constant), `scratch/` kept, exit 70 at job end, one recovery attempt that appends the `failed`
    `keep = true` line, and a second pass that does nothing; the test then stops the server with the right
    `TMPDIR`;
  - **toolchain modified with a live server**: expects cause `toolchain-unverified` and the same kept outcome.
  - **server started inside the build view** (v7.3 revision 6, review PT-01-16 N4; delivered by PT-12 with its Wine
    suites, or PT-07 with the view): start `wineserver -p` inside the `bwrap` view of a gate suite (no PID namespace
    for this test, a new `/dev`, IPC unshared) and stop it with the job's `-k` outside the view; expects `S(P)` empty
    after the `-k`. The post-condition is fail-safe either way: a server the `-k` cannot reach keeps the job.
  Mutants: trusting exit status 1 as success without the scan (caught by the `server-alive` test); treating any
  non-zero exit as failure, as main does (caught by the empty-prefix test); opening the toolchain before the scan (caught by
  the no-toolchain test); a recovery that retries a kept job (caught by the second pass).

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
    `HookOutcome = {infra_events, evidence, quarantine: Option<QuarantineReason>, keep: bool}`.
    `keep` defaults to false and is set only by `slot-lease` for unresolved paint (§16.8). `rounds-cli` builds the list once
    at start (`recovery::Registry::new(vec![...])`); there is no dynamic loading.
  - **Order and owners.** `runner-session` (PT-19 with PT-21: open a new session and collect what the runner still
    gives, within 120 s; then `cleanup` unless prohibited by §16.8) → `host-step` (PT-18: nothing local beyond step 2; it checks the slot's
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

The limits in this table are **constants in the tool's code** (v7.4 r5, PT-07-10 review N3: there is no
`config/timeouts.toml`; nothing needs runtime tuning). A limit changes only by a reviewed change to this table and to
the code in the same patch, so the installed tool ID (and the gate cache key, 4.5) covers it. The only configured
limits are the per-suite `timeout_s` of `gate.toml` (6.4) and the test manifest `timeout_s` (6.9; reference
captures use theirs), as their rows say; the host `child start` limit is derived from the deployed Edi
`agent_timeout_s` (16.2), which is Edi's setting, not an aiswarm file. The intervals in `rounds.toml` `[budget]`
(`admitted_grace_s`, `disk_poll_s`, 5.1) are not 8.4 limits and stay configured (v7.4 r6, nit 7). Tests may pass shorter limits through the code's test seams, never through
configuration or the environment. A step that exceeds
its timeout is killed (process group with `SIGKILL` after `SIGTERM` and 10 s, or the runner's job object) and gets the
listed status. For a host call, the timeout covers the whole SSH command, including connecting.

| Step | Timeout | On timeout or failure |
|---|---:|---|
| admission wait | none (the job stays queued; reason shown in `queue`) | n/a |
| mirror fetch, clone, WIP push | 300 s | infra |
| artifact build (one key) | 3600 s | infra on timeout; fail on a compile error |
| repro second build (`--verify-repro` side B) | 3600 s | infra on timeout and on a compile error (v7.4 r5, 4.3) |
| toolchain verify | 600 s | before the job exists: refused (2) on a mismatch, infra (4) on timeout; after the job exists (a build job's check before a compile or a side): infra (4) with infra event `toolchain-unverified` and `summary` `refused: toolchain <digest> modified: <path>`, or `refused: toolchain <digest> unverified: <message>` for a check that cannot finish (v7.4 r5, PT-09-4 review F1, 4.3; v7.4 r6, nit 3); the gate as its own row |
| Wine stop (3.3 step 3, 8.3 b, `recover --retry`; v7.3 revision 6, review PT-01-16 F6): `wineserver -k` exit wait; `S(P)` poll after it, or without a verified toolchain; `open_inventory` | 30 s; 30 s; 600 s | cause `kill-timeout`; cause `server-alive` or `toolchain-unverified`; cause `toolchain-unverified` (`TimedOut`). At a job end: `internal` (70) and the job is kept for recovery; after a build or a gate Wine suite: `infra` (4) (the result's status; the process exit follows 3.3 step 3, 4.3; v7.3 revision 11, review PT-01-21 N3), and no later build or Wine suite of the job starts (4.3 "Wine stop after a build", 6.4; v7.3 revision 9); in recovery: `failed` `keep = true`; in `recover --retry`: exit 4 `outcome: "kept"` |
| `recover --retry` (whole command, v7.3 revision 6) | `scheduler` 30 s + the recovery pass of step 2 (8.3) + the Wine-stop row (v7.3 revision 7, review PT-01-17 N7) | 4 (error document) for the `scheduler` wait; otherwise as the Wine-stop row |
| `gen` (whole command, 4.18; also each generator inside `generated` and `gen-parity`) | 120 s | infra (4) for `rounds gen`; the suite fails |
| `toolchain mesa-prepare` (whole command) | 600 s | refused (2) for invalid inputs; infra (4) on timeout or tool failure |
| `toolchain import` (copy and hash, whole command) | 3600 s | infra; the partial `tmp/toolchain/<digest>.partial.<job>/` (kind `toolchain-partial`) is removed by recovery (8.3 a) |
| `toolchain import` Wine base (`wineboot --init` + `wineserver --wait`) | 600 s | infra |
| `nvos inputs import` (whole command, v7.3) | 600 s | infra (4); the partial (kind `nvos-inputs-partial`) is removed by recovery (8.3 a) |
| `nvos catalog generate` (whole command, v7.3) | 300 s | infra (4), error document |
| gate `toolchain-verify` step (v7.3, 4.5) | 600 s | infra (4): toolchain `failed`, no suite runs |
| gate `offline-goals`, each goal (v7.3, 6.4) | 1800 s | goal `timeout`; the suite fails |
| gate `inventory-live` `make -pq` probe (v7.3, 6.4; enforced by the test) | 30 s | the test fails; the suite fails |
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
| host `child start` | 1,080 s per attempt (`agent_timeout_s`, deployed 900 and refused above it, + 180 s; v7.4 r2, 16.2), 2 retries | infra after retries; a step timeout as 16.2's timeout row |
| host `child stop` (clean) | 300 s | infra; the slot becomes `needs-reset` |
| host `child stop --hard`, `child release` | 120 s | infra; the slot becomes `quarantined` (`uncertain-guest`) |
| host `put` for the managed install ISO (1 byte through 256 MiB inclusive, checked by both client and host) | 120 s | infra |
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
| collector | 600 s, capped by the remaining §6.9 qualification deadline | infra |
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
| `HOME` | `scratch/home`; a build side of 3.3 gets `<side>/home` (v7.3 revision 8) |
| `TMPDIR`, `TMP`, `TEMP` | `scratch/tmp`, for every step of the job, every build side of 3.3 included (v7.3 revision 8, review PT-01-18 F1) |
| `WINEPREFIX` | `scratch/wine`. Before the first step that may run Wine (driver build, gate suites with `needs` `wine`), the tool copies `<driver toolchain>/wine-base/` to `scratch/wine/` in full, once per job: regular files with their mode and mtime, symlinks as symlinks, no hard links. Every Wine step of the job, each gate Wine suite and `offline-goals` goal included, uses this one prefix and `TMPDIR=<scratch>/tmp`; it is never re-copied while the job runs (6.4, v7.3 revision 7). This includes every build side of 3.3 (`scratch/verify/`, `scratch/compare/base/`, `scratch/compare/candidate/`, and `default-unchanged`'s builds in a gate job): each make of a side gets `WINEPREFIX=<scratch>/wine` and `TMPDIR=TMP=TEMP=<scratch>/tmp` of the job, never `<side>/wine` or `<side>/tmp` (every other `<scratch>` path in this table, `HOME`, `PATH`'s `<scratch>/bin`, `OSVGPU_GEN`, `CARGO_HOME`, `CARGO_TARGET_DIR`, `CCACHE_BASEDIR`, `ROUNDS_BUILD_SCRATCH` and `BUILD` included, is the side's; `CCACHE_TEMPDIR` is the job's `scratch/tmp`, 3.3; v7.3 revision 9, review PT-01-19 F2). The builds of one job run one after another, and the 8.3 b Wine stop runs after each build. PT-07 changes `toolchain::recipe` (main `recipe.rs:108-112` copies `<side>/wine`; `:200-205` sets `TMPDIR=<side>/tmp`) to take both paths from the job; PT-09 and PT-10 drop their extra prefixes (`scratch/repro/wine`, `scratch/compare/{base,candidate}/wine`) and their extra stops (v7.3 revision 8, review PT-01-18 F1). The copy counts against the job's 10 GiB limit (8.7) and is removed with `scratch/`. Jobs that never run Wine get no copy. A job never uses `/root/.wine`. Also `WINEDEBUG=-all` and `WINEDLLOVERRIDES=mscoree,mshtml=d`. |
| `WINDOWS_TEST_RUNNER` | the toolchain's `wine` symlink, passed explicitly to make |
| `CCACHE_DIR` | `tmp/cache/cc/<driver toolchain digest>` (decision D8). The cache key therefore includes the toolchain. ccache's own file locking makes concurrent jobs safe. Also `CCACHE_BASEDIR=<scratch>` and `CCACHE_NOHASHDIR=1`, so clones in different scratch paths share hits, and `CCACHE_COMPILERCHECK=content`. `ccache` is in the system part (4.4). Used by `rounds build` only: its make invocations get the compiler variables as command-line arguments `CC=ccache gcc`, `CLANG=ccache clang`, `CLANGXX=ccache clang++ --sysroot=/usr` (v6, PT-07 #449 13:52Z: with `PATH=<scratch>/bin:<toolchain>/bin`, Clang's MinGW driver finds `x86_64-w64-mingw32-gcc` in `<toolchain>/bin` and takes `<toolchain>` as the MinGW sysroot, so `windows.h` is not found; `--sysroot=/usr` names the sysroot the unrestricted build infers from `/usr/bin/x86_64-w64-mingw32-gcc`. All 18 `$(CLANGXX)` calls on the base pass `--target=x86_64-w64-windows-gnu`; `CLANG` is used only with `-target x86_64-pc-windows-msvc` and gets no `--sysroot`. PT-07 shows once, in its handoff, that the unrestricted test programs built with and without `--sysroot=/usr` are byte-identical; if they are not, it reports to the coordinator before continuing), `WINCC=ccache x86_64-w64-mingw32-gcc`, `WINCXX=ccache x86_64-w64-mingw32-g++`, `WIN32CC=ccache i686-w64-mingw32-gcc`, `WIN32CXX=ccache i686-w64-mingw32-g++` (all resolved through the restricted `PATH`; none of these variables is quoted in the Makefile). Gate suites pass none of them and set `CCACHE_DISABLE=1`, so `check-host-test` sees the Makefile's own values. The argument list is part of the `BUILD_RECIPE` golden test. |
| `WINRC` | `<toolchain>/bin/x86_64-w64-mingw32-windres --preprocessor=<toolchain>/bin/x86_64-w64-mingw32-gcc-posix --preprocessor-arg=-E --preprocessor-arg=-xc-header --preprocessor-arg=-DRC_INVOKED`, one make argument (it replaces the old `windres` wrapper script). `Makefile:347` expands it word by word. `Makefile:518` passes `"$(WINRC)"` to `check_wddm_version.py` as a single argv word, so PT-07 changes that line to `--windres "$(firstword $(WINRC))"`. The `-J coff -O rc` read there needs no preprocessor, and the default (one-word) `WINRC` gives identical default output. |
| `OSVGPU_CATGEN` | `<scratch>/bin/osvgpu-catgen` always, passed explicitly as a make argument: the Makefile default `vendor/generate-cat-file/gencat.sh` does not exist (v6; the multicall runs the copied `gencat.sh` with `-G`/`-T` before the `catgen` port, 4.4) |
| `OSVGPU_SIGN` | `<scratch>/bin/osvgpu-sign` (v6, 4.4 "Deterministic signing time"): adds `-time <SOURCE_DATE_EPOCH>` to every `sign` call |
| `OSVGPU_COMPILER_STAGE_ARGS` | `--standalone <toolchain>/shader-compiler/build <toolchain>/shader-compiler/vkd3d <toolchain>/shader-compiler/libvkd3d-shader-1.dll <toolchain>/shader-compiler/libgcc_s_seh-1.dll`, one make argument. `libwinpthread-1.dll` comes from the `pthread-query` multicall (4.4). Part of PT-09's golden argv. |
| `OSVGPU_GEN` | `<scratch>/bin/osvgpu-gen` (v7.2, 4.18), passed as a make argument to every make invocation of `rounds build` and of every `make` gate suite, so that no generator recipe runs `python3` in the round loop |
| `ROUNDS_DRIVER_TOOLCHAIN` | `tmp/toolchain/<digest>` (absolute), for driver builds and driver gate suites: the multicalls `osvgpu-catgen`, `osvgpu-sign` and `x86_64-w64-mingw32-gcc-posix` find the toolchain through it and exit 127 without it. `osvgpu-gen` does not read it (4.18) (v7.2, review PT-07-1r N1; r2, review PT-01-9 R3) |
| `ROUNDS_BUILD_SCRATCH` | `<scratch>`, or for a build side of 3.3 that side's directory (`scratch/verify/`, `scratch/compare/base/`, `scratch/compare/candidate/`; v7.3 revision 8) (absolute; v7.3 revision 6, review PT-07-5 nit 5, replacing PT-07-4's use of `CCACHE_BASEDIR`). Set by the tool (`rounds-core::toolchain::recipe` `Build::make`, PT-07) for every make invocation of a driver build, in both views, and part of the `BUILD_RECIPE` golden environment (2.1); never by a recipe, a gate suite or the 6.2 replay. Meaning: the multicalls `osvgpu-catgen` and `osvgpu-sign` append their argv and working directory to `$ROUNDS_BUILD_SCRATCH/logs/multicall.jsonl` (6.2 step 2). The tool always sets an absolute path; the multicall does not check that itself. Set, but `<value>/logs/multicall.jsonl` cannot be opened for append (relative to the working directory when the value is relative): the multicall exits 127 before doing its work, so the build fails (v7.3 revision 7, review PT-01-17 N4, as main's multicall behaves). Unset: the multicall writes no log (the 6.2 replay and unit tests run it so). Inside a build, logging therefore fails when it is unset: the build has no `logs/multicall.jsonl`, and the CodeView proof of that side fails (`different`, `repro.reason` `multicall-log`, 6.2). |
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
before `artifact-<key>`, 8.2, v7.2 revision 3, N6; a build cache hit (4.3: a plain build without `--verify-repro` whose key is
published) is not a heavy step and takes no sample, neither at job start nor before the step; `--verify-repro` and
`--compare` are never cache hits and measure before each compile, 4.3, v7.3 revisions 6 and 7; a compile that takes
no `artifact-<key>` measures after the job has released any `artifact-<key>`, v7.3 revision 8), the tool measures
(v7.4 r3, PT-22-1 review D7: the 1 s CPU sample is taken **before** `scheduler` is taken, once per scheduler pass or
heavy-step check, never once per candidate; memory and disk are read under `scheduler`; 16.11):

- CPU busy % over 1 s, from `/proc/stat`;
- memory use, as `1 - MemAvailable/MemTotal`;
- free space on the filesystem holding `W/tmp` (`statvfs`).

It then computes the projected load. `recent` is every project job that was admitted, or started a heavy step, within
the last `admitted_grace_s` (60 s) and is still live. A job admitted this recently may not show in the measurement yet.
`recent` is one shared durable list, `state/recent-admissions.json` (3.2, 16.11 D7), read and written by
`rounds-core::admission` for every admission and heavy-step check, in the CLI and in `serve` alike.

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

**Durable admission waits (v7.3 revision 3, PT-22-1).** A waiting envelope has no `infra_events` (3.2), so the wait
is kept in the queue file's `wait` field: on each refused attempt the scheduler rewrites `queue/<job>.json`
atomically with `wait.first_utc` (set once), `last_utc`, `count` and `last_reason` (`cpu`, `memory`, `disk`,
`host-stopped`, `no-slot`; `edi` is never a queue reason since v7.4 r3: an Edi refusal happens after admission and
is waited in place, 16.11 D3). At admission the job gets exactly one infra event `admission-wait`
(`step: "admission"`, `detail: {first_utc, last_utc, count, last_reason}`), and `admission.waited_ms` is admission
time minus `queued_utc`. Both survive a `serve` restart. A job admitted at its first attempt has `wait: null` and
no event.

**Heavy-step admission (v7.3 revision 3, PT-22-1).** Before each heavy step (above), the job calls the same check
under `scheduler` with that step's workload as `planned`, holding no lock later than `scheduler` in the 8.2 order
except its own `slot-<slot>` (allowed, 8.2) — for a build, before `artifact-<key>` (8.2). Admitted: the step is
recorded in `recent` (with its job ID and `at_utc`) for `admitted_grace_s`, `scheduler` is released and the step
starts. Refused: the job releases `scheduler`, keeps its slot lease, and retries when a job ends or after 30 s; the
step's waits are summarised in one `admission-wait` infra event with `step` = the step name and the same `detail`
shape. A heavy-step wait counts against the job's own timeout; when the job's deadline passes while waiting, the
step ends with infra event `timeout` and the job is `infra`. The job's `admission` block keeps its start
admission; step admissions are `admission` note lines (3.3; v7.4 r7) in the job's `steps.jsonl` (archived to `logs/`). The job's cancellation (4.10) is checked at every retry.

**Edi.** Before every `child start` on any slot, `rounds host child start` runs the capacity check ported from the c04
broker (`vgpu_c04_broker.py` `effective_limits` and `capacity`) for that slot:

- the `machine-vgpuwork.slice` caps, with their half-machine limits;
- every running `vgpu-round-*` domain's allocation in the `/machine/vgpuwork` partition, plus the starting slot;
- `MemAvailable` ≥ 8 GiB;
- `nvidia-smi` free memory ≥ `min_gpu_mib`;
- disk ≥ `min_disk_gib` under the slot directory.

The check runs under the Edi `ledger.lock`, the only lock the installed `vgpu-rounds` copies use, so two starts
cannot both pass it. The new tool neither creates nor needs `/mnt/vgpu/.admission/`. A shortfall refuses the start
(host exit 2 with `data.admission` non-null, 10.1). The job is already admitted and holds its slot lease: it does not
go back to `state/queue/`, it waits in place with `admission-wait` (it is not `infra`) as 16.2's capacity row and
16.11 D3 say (v7.4 r3; revision 2's "stays queued" is withdrawn). The numbers of the check that let the start
proceed are returned in `data.admission` and written to `admission.edi` (the job's `admission` block is otherwise
fixed at admission). The scheduler takes no Edi snapshot before admission and makes no SSH call under `scheduler`. The deployment values
(`cpu_quota`, `cpu_period`, `memory_high`, `memory_max`, `min_disk_gib`, `min_gpu_mib`) are read on Edi from
`/mnt/vgpu/config.json` key `admission`. PT-18 records their present values from the deployed broker and writes them
there with `rounds host init`/`adopt`.

### 8.7 Disk limits during a job (PT-15 runtime)

While a job runs, a monitor thread checks every `disk_poll_s` (10 s):

- the size of `tmp/jobs/<job>/` plus `tmp/runs/<job>/`. It uses an incremental walk of only those two directories.
  The size is **allocated** space, `st_blocks` × 512 summed over every file, directory and symlink met (the `du`
  semantics; a hard-linked inode counts once per walk), not the apparent size (`st_size`): a sparse file counts only
  its allocated blocks (v7.3 revision 6, coordinator decision on review PT-12-2 F4). The limit is
  `[budget] job_dir_gib_max` (5.1); the runtime takes it as a byte count, so tests that need to trip it pass a small
  limit (for example 1 MiB) to the monitor instead of writing a sparse or real 10 GiB file. Test: a 1 GiB sparse
  file with 4 KiB written does not trip a 1 MiB limit; 2 MiB written does; mutant: `st_size` instead of
  `st_blocks`;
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
- **Host Stop boundary (card #506).** The scheduler sends the current job journal boundary (`--since-us`,
  UTC microseconds) with clean Stops and hard Stops during a boot attempt. Without a supplied boundary, Edi uses
  the managed child's latest ledger time. While holding the slot lock, after checking domain state and before sending shutdown or
  destroy, Edi samples its boot journal and applies the same attribution and historical-row rules. On a new
  matching or unattributed Xid it records a durable stop hold and replies with the fault and journal, leaving
  the guest running. The scheduler records the incident, reconnects using the existing evidence sequence and
  finishes the job in quarantine after best-effort guest capture. The slot lock must be released before the
  scheduler opens its runner relay. A failed journal sample prevents the destructive Stop.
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
| `exec` | `{path, args: [str], env: {str: str}, cwd, session: "system"\|"interactive", stdin: {sha256, bytes} \| null}`; managed and paint variants in §§9.4.9/16.8 | in: 3 when `stdin` is set; out: 1, 2 except managed start | `{exit_code: u32, stdout_sha256, stderr_sha256, stdout_bytes, stderr_bytes, stdout_truncated: bool, stderr_truncated: bool, duration_ms}` |
| `put` | `{guest_path, sha256, bytes}` (`bytes` ≤ 2 GiB) | in: 0 | `{sha256, bytes}` |
| `get` | `{guest_path, max_bytes}` | out: 0 | `{sha256, bytes}` |
| `hash` | `{guest_paths: [..]}` | none | `{files: [{path, sha256, bytes} \| {path, error: "not-found"\|"access-denied"}]}` |
| `adapters` | `{}` | none | `{adapters: [{description, vendor_id, device_id, subsys_id, instance_id, luid, luid_error, problem_code, driver_store_path, inf_name, driver_version}], unmatched_luids: [str]}` **(in-box)** 9.4.7 |
| `driver_files` | `{instance_id}` | none | `{sys_path, umd_paths: [..]}` **(in-box)** 9.4.7 |
| `registry_get` | `{key, values: [str]}` | none | `{values: [{name, type, value}]}` |
| `install` | `{package_guest_dir, driver_ver}` | none | `{installer_exit: u32, reboot_required: bool, published_name: str\|null}` 9.4.7; status mapping in 8.4 |
| `device` | `{instance_id, action: "disable"\|"enable"\|"restart"}` | none | `{problem_code: u32}` **(in-box)** `pnputil.exe /disable-device`, `/enable-device`, `/restart-device` |
| `power` | `{action: "shutdown"}` | none | `{accepted: true}` |
| `eventlog` | `{channel, since_utc}`; CI variants §16.8 | out: 0 on export only | `{sha256, bytes, format: "evtx"}` **(in-box)** `wevtutil.exe epl <channel> <scratch file> /q:"*[System[TimeCreated[@SystemTime>='<since>']]]"` |
| `dumps` | `{}` | none | `{dumps: [{guest_path, kind: "full"\|"mini", bytes, mtime_utc}]}` |
| `verifier` | `{action: "query"}` \| `{action: "set", flags: "0x…", drivers: [str]}` \| `{action: "reset"}` | none | 9.4.3 |
| `trace` | `{action: "start", name, providers: [{guid, level, keywords}]}` \| `{action: "stop", name}` | out: 0 on stop | start `{}`; stop `{sha256, bytes, format: "etl"}` **(in-box)** `logman.exe start <name> -ets -o <scratch file> -p ...`, `logman.exe stop <name> -ets` (the ETL stays in the scratch of the session that started it; a session end loses it) |
| `ringlog` | `{package_guest_dir}` | out: 0 | `{sha256, bytes, events: u32}` (9.4.4) |
| `desktop` | `{umd_name}`; observation variants §9.4.9 | none | 9.4.5 |
| `screenshot` | `{}` or `{display}` (§9.4.9) | out: 0 | `{sha256, bytes, format: "png", width, height}` 9.4.8 |
| `cleanup` | `{keep_job_id: str\|null}`; paint inventory/removal §16.8 | none | `{removed: [dir names], removed_bytes}` (9.5) |

Acquisition actions extend the existing operations without changing their original request shapes.

| Op and action | Other request fields | Receipt |
|---|---|---|
| `device` / `wddm-pnp` | `instance_id`, optional `since_utc`, `adapter_registration`, `package` | Stream 0 JSON with PnP properties and matching package inventory, service queries, boot/capture timestamps and ordered event XML |
| `registry_get` / `binary-capture` | HKLM `key`, `values` | Stream 0 raw `.reg`. Result `binary` maps independently read REG_BINARY value names to hex |
| `trace` / `d3d-probe` | staged `probe` path and one `mode` from `d3d9`, `d3d11`, `d3d12` | Stream 0 ETL. Result includes probe PID, exit, stdout/stderr, ordered image events, adapter inventory and capability values |
| `trace` / `upload-arm` | none | Arms the fixed upload AutoLogger for the next cold boot |
| `trace` / `upload-disarm` | optional `stop` to stop the live upload session after disarming | Arm and stop state |
| `trace` / `upload-export` | none | Stream 0 tracerpt CSV from the stopped upload ETL |

PnP package verification takes `{published_inf, media_dir, kind, require_bound_base?,
require_registered_wgl?, include_store_nt_paths?}`. The verification checks the INF, catalog
and flat payload against staged media. The optional WGL check follows the exact PnP instance's
display class key and compares its REG_SZ ICD path with the verified WGL package.
The optional WDDM NT paths and hashes come from the same open handles. Adapter-registration
channels always use the current boot as the lower bound. DxgKrnl 457/549 remain unattributed.

The upload arm action refuses to overwrite a previous ETL. It sets `Start=1` after the
provider and session configuration is complete and Fast Startup is disabled.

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
  `winsta0\default`; before starting an interactive or managed worker, it waits within the request deadline for a logged-on console user and a console-session probe reporting the `Default` input desktop, or returns a refusal naming the last observed state (`no-interactive-session` when no console is active, otherwise `timeout`) (owner 2026-12-07 / #570). `system` uses `CreateProcessW` under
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

**Provider exits and runner responses (v7.3 revision 3, PT-31-2).** The provider has two exit classes and no finer
codes: 0 (success) and non-zero (failure; PT-31's provider uses the C runtime's `EXIT_FAILURE` for every error,
including a missing adapter, a refused escape or missing `SeTcbPrivilege`, a bad snapshot header and a file-create
error). The host takes the same action for every failure, so per-code granularity would add no behaviour; a later
provider may print a reason on stderr, which reaches `message`. The runner maps:

| Provider outcome | Runner response |
|---|---|
| `<package_guest_dir>\osvgpu-ringlog.exe` does not exist (`GetFileAttributesW` → `ERROR_FILE_NOT_FOUND` or `ERROR_PATH_NOT_FOUND`) | error `no-provider` |
| any other lookup error (access denied, I/O) | error `io` |
| exit 0, stdout exactly one line `EVENTS <n>` (`n` decimal, no sign, no leading zero except `0`, ≤ `u32::MAX`, optional CRLF), the file exists, its size is at most the format's maximum (`rounds_core::ringlog::MAX_BYTES`, header plus ring capacity, PT-31) and it validates as PT-31's snapshot with exactly `n` records | success, stream 0, `{sha256, bytes, events: n}` |
| exit 0 with any other stdout, a missing or oversized file, or a snapshot that fails validation or whose record count is not `n` | error `tool-failed`, `detail.exit_code: 0`, `message` naming the check |
| non-zero exit | error `tool-failed`, `detail.exit_code` = the exit, `message` = the first 4 KiB of stderr, then stdout |
| the op's runner-side deadline | error `timeout` |

**Host collection and its infra classification.** The hook is `rounds_core::ringlog::collect` (PT-31-2). It sends
the request with the 300,000 ms limit of 8.4 ("ring log and event log collection"), verifies stream 0 through the
9.2 client, writes `evidence/guest/ringlog.bin` (the raw snapshot) and `evidence/guest/ringlog.txt` (the decoded
text) atomically, adds both to `evidence` with kind `ringlog`, and sets `run.ring_log = {path:
"evidence/guest/ringlog.bin", sha256, events}`. Collection never changes the run status (8.4). Outcomes:

| Outcome | `ring_log` | Infra event (`step: "ringlog"`) |
|---|---|---|
| success | the object | none |
| `no-provider` | `null` | none (expected for a package built before PT-31) |
| host deadline (300 s) or runner error `timeout` | `null` | `timeout` |
| session lost (9.1: port closed, no frame within the deadline of a live session) | `null` | `runner-lost` |
| runner error `tool-failed`, `io`, `access-denied`, `too-large`, `digest-mismatch`; a 9.2 protocol error; host-side decode failure; an evidence write error | `null` | `ringlog-failed`, `detail: {code, exit_code: int|null, message}` (`code` is the runner error code, or `protocol`, `decode` or `write` for host-side failures) |

`ringlog-failed` (6.1) is the narrower kind PT-31-2 asked for; it replaces PT-31-2's use of `host-command-failed`,
which stays reserved for commands run on Edi (10.1). A raw file already written when decoding fails is kept as
evidence, with `ring_log` still `null`.

**Who calls the hook.** Every dispatcher that collects guest evidence after a driver image ran:

- PT-21's native run dispatcher (4.9 step 10, "Ring log and event log collection"), after the tests and before
  child stop, and in the evidence collection that precedes quarantine (8.8). Infra events as in the table above;
- the install check, `child runner-check --package` case `install` (9.7, PT-19's dispatcher): after
  `device restart`. There, `no-provider` is
  accepted only when the artifact's package has no `osvgpu-ringlog.exe` (packages built before PT-31). When the
  package has it, anything but success makes the case `fail`, with the runner error in its `detail`.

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

#### 9.4.9 Managed interactive qualification (#478, #481)

Extend `exec` with managed `{action:"start", browser:"firefox"|"edge", expected_sha256, lifetime_ms, ...exec args}`
and `{action:"wait"|"stop", start_id}` variants. Start returns `{session_id,image,pid,birth_filetime}`
for the launcher; `start_id` is the start request ID. Its request timeout bounds the response
only. The job starts the browser lifetime clock at launch; `lifetime_ms` is bounded by the
remaining manifest deadline and cannot be extended by later requests. Keep the §9.4.1 job object
and interactive worker. Drain stdout and stderr into runner-owned session scratch with §9.4.1
limits. Start sends no streams. The single terminal wait or stop sends streams 1 and 2 and
the exec result under **its own** request ID, with whether termination was forced. Stop first
requests window close. Deadline, cancel or session loss kills the tree. Never retry an
uncertain start.

Terminal replies may include `browser_evidence_dir` and `browser_evidence: [{name,bytes,sha256}]` for up to eight profile diagnostics totaling at most 64 MiB, copied after exit and fetched with `get` before session cleanup.

PT-29 publishes verified `firefox` and `edge` `{path,sha256}` entries in
`base.json.components.browsers` (§16.1). Refuse the qualification if its verified base
inventory lacks that browser. PT-21 takes the entry from the leased base, supplies it as the managed
exec path and expected digest, and the runner checks the canonical installed file and digest
before launch while holding it open against replacement. No generic hash-path exception.
Firefox also requires the legacy valid Mozilla Authenticode identity. Launch it with a fresh
empty writable job profile and explicit new-instance/no-remote arguments, under stock policy.
Only the runner supplies profile and policy arguments. Identify the actual profile root
independently by image, profile, parent and console session.

For the typed `desktop` request, retain plain §9.4.5 and add these selector variants:

| Request | Result |
|---|---|
| `{observe:"processes",start_id}` | console session, launcher, verified profile root and related processes with canonical image, PID, birth FILETIME, parent and observed role |
| `{observe:"modules",start_id,pid,birth_filetime}` | timestamped worker identity and mapped modules with path, base, on-disk digest and signature observation |
| `{observe:"activity",start_id}` | timestamped desktop/display/DXGI topology, process snapshot and GPU Engine counters |
| `{observe:"window",start_id}` | timestamped HWND and foreground HWND, owner identity, title, physical window/canvas rectangles, display bounds, DPI awareness and visible/minimized/cloaked state; include the UIA page record when present |
| `{observe:"invoke",start_id,hwnd}` | confirmed invocation and UTC timestamp for the legacy workload button |

Stamp observations with the boot and console session. Verify process birth and window ownership
before use. The console worker uses UI Automation InvokePattern and reads the page record
independently of pixels, loading system COM/UIA DLLs dynamically within §1.2. The service
supplies system-only samples. `screenshot {display}` selects an observed display by device
name. Use its physical desktop origin and size in §9.4.8 and return the PNG on stream 0 of
that request, with existing digest/size checks; the empty request still selects primary.

For each Firefox checkpoint, take window observations immediately before and after the
screenshot. Share one projection with the plan and `visible_canvas::collect`: `Launch`
(root owner, console window, run marker, WebGL mode, DPI, display and launch/invoke times)
and two `Capture`s, each with the verified PNG, digest, capture times, both observations and
the UIA page JSON for that checkpoint. That JSON supplies run/mode/status, readback and
renderer data, phase/times, canvas, scale, quad, marker and samples. Check the same
readback and renderer in the plan. Take activity snapshots before/after workload and
ordered GPU Engine samples over the bracket.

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
  collection. Apply the §16.8 outstanding paint protection before either call. A failed ordinary cleanup is an infra event only. `C:\ProgramData\rounds\` holds only the runner's own files;
  the binary is `C:\ProgramData\rounds\bin\rounds-runner.exe` (v7.4 r2, 16.1).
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
| `install` (with `--package`) | **owner 2026-12-07** — `put` the artifact's package, `install`, and require a non-empty `published_name`. Cold restart using §4.9 step 6 (clean stop, then start), require a fresh runner `boot_id`, and record it in `evidence/guest/install-boot.json`. On that boot, verify the `driver_files` hashes against the artifact and require adapter problem code 0, then run `verifier query`, `trace start`/`stop`, and `ringlog` (`no-provider` accepted only when the package has no `osvgpu-ringlog.exe`; otherwise success is required, 9.4.4). |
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
     the full 10 s and signals newly found groups the same way. **The first phase always lasts the full 10 s**
     (v7.3 revision 8, PT-18-4 review F4): it never ends early, not when a scan finds no carrier, and not when a
     process's `/proc/<pid>/environ` reads empty or cannot be read. An empty or unreadable environ (a process
     still starting under `execve`, a zombie, a kernel thread, a process that exited mid-read) is never taken to
     mean "no token" for the window: that process is scanned again on every later pass of the 10 s, and only a
     read that shows its environment counts. Tests (PT-18): a scan sequence (stubbed scan source) in which the carrier's
     environ reads empty for the first scans and shows the token after 2 s signals that group; a first scan with no
     carrier still scans until 10 s.
     Mutants: ending the phase at the first empty scan (caught by the second test); a process whose environ read
     empty is not scanned again (caught by the first test; v7.3 revision 9, review PT-01-19 N4).
     Then it sends `SIGKILL` to the group of every process that a
     fresh scan still finds carrying the token, and rescans for 10 s more (v7.4 r1, 16.7: the full window, no early
     end on an empty scan). A failure of the scan at the deadline (retried every 100 ms for at most 1 s, v7.4 r2,
     16.7) is not an error return: `R` appends the line with `survivors` listing the last known carriers and
     `scan_failed: true`, and the session stops even when that list is empty. A group is signalled only while a
     scan shows a member carrying the token (the proof rule of 8.3 b). The `pgid` from `P` is recorded, never
     signalled on its own. This also covers a kill between the spawn and `P`, and nested wrappers' groups below it.
     Group kills go through `kill_group` (`pgid <= 1` refused) (v7.2 revision 3, N4). Before appending, `R` reads
     `ROUNDS_RECORD_LOG`; if a line with `call` equal to `<t>` already exists (`W` appended and died before `D`), it
     appends nothing (v7.2 revision 3, N5). Then it appends the line with `call` = `<t>`, `exit`, `signal`,
     `stdin_sha256`, `stdout`, `stderr` null and `cancelled: {cause: "wrapper-ended", pgid (int or null), term_sent:
     bool, kill_sent: bool, survivors: [pid..], units: [..], scan_failed: bool}` (`scan_failed` v7.4 r1, 16.7; a
     recorder refusal exits 125 or 127, 16.7). `term_sent`/`kill_sent` mean that at least one group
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
rounds host slot define <N> | --slot <slot> --job <job-id> | undefine <slot> | display <slot> vga|ramfb     (--slot: v7.4 r1, 16.1; --job: v7.4 r2, 16.1)
rounds host base import <dir> --src <commit> [--note <t>] | publish <id> | list | build [--package <iso>] [--pins <f>] [--support <iso>] [--skip-tidy] [--publish] [--recipe-json <json> --runner-sha256 <hex>]   (list, --recipe-json: 16.1)
rounds host round open | close
rounds host child start <slot> [--job <job-id> --attempt <1..3>] | stop <slot> [--require-clean|--hard] | reset <slot> [--start] | release <slot> [--evidence <f>...] [--failed]   (--job/--attempt: v7.4 r2, 16.2)
rounds host media insert <slot> <iso-path> | eject <slot>
rounds host runner <slot>                                          (frame relay, 9.1)
rounds host journal follow --since <cursor>                        (Xid watcher feed, 8.8)
rounds host custody check | take --reason <text> --agent <agent>            (10.2)
rounds host snapshot create|restore|remove <slot> <snapshot-key>    (PT-25, 3.4)
rounds host put <path> | get <path>                                (file transfer over stdio, digest-checked)
```

- **Exit codes.** The host group keeps the old exit codes: 0 done, 1 error, 2 refused, 3 domain ended before the agent
  answered, plus 64 usage (v7.4 r3, review PT-01-24 S5: a malformed argv, for example `--slot` without `--job`,
  `--job` without `--attempt`, or `--attempt` outside `1..3`; the old tool's argparse exited 2 for these). aiswarm never
  sends a malformed argv, so it maps any host 64 to `internal` (70). **Capacity refusal (v7.4 r3, A3):** the 8.6 Edi
  capacity shortfall of `child start` is exit 2 with `data.admission` = the 8.6 numbers (the object that becomes
  `admission.edi`, 6.1); every other refusal has `data.admission` null. A successful `child start --job` also returns
  `data.admission` (the check that passed). With `--json`, it prints one object `{schema:"rounds.host/1", ok, exit, refused_reason, error, tail: [..], data}`.
- **Calling it.** The aiswarm side calls the group as
  `ssh -o BatchMode=yes -o ConnectTimeout=30 <edi> /usr/local/libexec/rounds/current/rounds host <argv>`. With the
  forced command from PT-32, the argv travels as one JSON array on stdin (`--stdin-argv`).
- **Path rules.**
  - The host side writes only below `/mnt/vgpu`.
  - It reads input files only below `/mnt/vgpu` and the read-only input roots in `/mnt/vgpu/config.json` key
    `input_roots` (default `["/mnt/support"]`). This keeps today's
    `base build --support /mnt/support/virtio-win-0.1.302.iso`.
  - `put` writes only under `/mnt/vgpu/slots/<slot>/media/` and to the exact path
    `/mnt/vgpu/inputs/runner/<tool-id>/rounds-runner.exe` (`<tool-id>` 40 lowercase hex; v7.4 r2, 16.1), and `get`
    reads only under `/mnt/vgpu/evidence/` and `/mnt/vgpu/dumps/`.
  - Anything else is refused (2).
  - **Job IDs (v7.4 r2, 16.1, 16.2).** `--job <job-id>` must match the job ID regex of section 2, else refused (2).
    The first write a host command makes for a job below `/mnt/vgpu/evidence/jobs/<job-id>/` is preceded by the Edi
    ledger `intent` line of kind `evidence`, id `evidence/jobs/<job-id>`, `paths` `[/mnt/vgpu/evidence/jobs/<job-id>]`,
    and followed by its `created` line, both under `ledger.lock` (3.4); later commands of the same job find the entry
    live and append nothing.
- **Admission.** The admission rules (`machine-vgpuwork.slice`, `/machine/vgpuwork`) and the c04 broker's capacity
  check are ported (8.6). Retiring the broker's c04-only constants (round `r0009`, base `b0004`, ISO digest) is part
  of PT-18; they become ordinary slot state.
- **Locks.** Every `rounds host` command that changes state holds `flock` on `/mnt/vgpu/ledger.lock` for each ledger
  read-modify-append, as the deployed tool does. Every command that names a slot also holds `flock(LOCK_EX)` on that
  slot's `/mnt/vgpu/slots/<slot>/slot.json` (opened read-only; the file exists and is ledgered by `slot define`) for
  its whole duration, waiting at most the step's timeout. `base build` holds the c01 lock (the borrowed mdev) and,
  as deployed, `ledger.lock` for the whole build; this is safe only because all four slots are leased to the base job
  and shut off (4.12, 16.1 "Parent", v7.4 r3).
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
aiswarm slot record: the Edi ledger `seq` of the last event for `child/rounds/<slot>`, the SHA-256 of
`virsh dumpxml --inactive`, and each child overlay's path, device, inode and qcow2 backing path. Each overlay
must back onto the corresponding disk of the child's published base. Before each host step the tool compares
the record with the current values. Disk size and modification time may change during guest writes. Domain
state is checked by the steps that need it. An unexpected identity change or incorrect backing quarantines the slot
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
   all four slots c01–c04 are idle and under custody (domains shut off, c04 included, not leased to any other job;
   the base job leases all four, 4.12; v6, review PT-01-5 N5; v7.4 r3, review PT-01-24 A1), and the coordinator or the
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
callers = ["import:windrivers2/tests/test_vgpu_rounds.py", "make:test"]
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
- `rounds recover --retry` for a job kept after a failed Wine stop (4.16; v7.3 revision 5);
- aiswarm admission (8.6, aiswarm part) and the disk monitor (8.7);
- the caller identity and role check (4.0, 5.2) and `audit.jsonl`.

PT-15's own work clones (4.2) are its first user. PT-22 extends the runtime with the queue, the scheduler, `serve`
and Edi admission; PT-33 with `gc` and `--report`; PT-16/PT-17 with recovery rule (e).

## 14. How each card's "Done when" maps to this contract

v7.4 revision 1: the items each card gains are listed in 16.9 and belong to that card's row below.

| Card | Contract sections |
|---|---|
| PT-01 | This note; the latest `card-consistency-<n>.md` in `tmp/qualification-queue/PT-01/` |
| PT-02 | 1 (all), D1 |
| PT-03 | 12 |
| PT-04 | 6.4 suites `make-test`, `wddm-check` and `test-umd` unchanged; 6.9 make targets; the fragment layout `windrivers2/mk/**` is PT-04's own |
| PT-05 | 6.6, 4.3 `--profile` |
| PT-06 | 2.3 (v6: `n` ≤ 65534, clock-regression rule with infra event `clock-behind-registry`), 2.1 build identity fields, 8.5 `SOURCE_DATE_EPOCH`; v7.3 r8 (PT-06-3 review F1): a key already registered with a different tree or profile is `internal` (70), only registry corruption rejected by the reader is `infra` (4) (2.3 "Allocation failures", 4.1); PT-06-4 adds the distinct error, its tests and mutant |
| PT-07 | 1.3 verify, 3.1 `toolchain/` and `cache/cc/`, 4.4 (manifest kinds `file`/`system`/`link`/`host`, `shader-compiler/` layout, `pthread-query` multicall, required content, all-ELF library closure, Wine wrapper chain, build view with the bound `rounds` binary, root masks and the argument limit, completeness proof with Wine in the view, exact identity with the unrestricted build and its six mutants made through `view_args` (v6 adds (f)), `verify` of root extras, host packages, Wine base, the `osvgpu-catgen` multicall with the derived `-G`/`-T` before and after the `gencat.sh` port, the `osvgpu-sign` multicall with `-time`, the rule-6 comparison set with the same relative `BUILD` on both sides; v7: `-G` from `rounds-cat-guid v2` with the `-o` basename), 8.5 (`PATH`, kit values with `BUILD=../../build` (v7), `OSVGPU_COMPILER_STAGE_ARGS`, `WINEPREFIX` copy, `WINRC`, `CCACHE_*` with `CLANGXX --sysroot=/usr`, `OSVGPU_CATGEN`, `OSVGPU_SIGN`), 8.3 a `toolchain-partial`, D8; v7.2: import takes the `toolchain` lock (`LOCK_NB`) while still holding `scheduler`, refused (2) with `refused: toolchain lock held (another import or gc)` if held, never `mirror` (4.4 "Import lock", 8.2; PT-07-3), the 8.5 rows `ROUNDS_DRIVER_TOOLCHAIN` (not read by `osvgpu-gen`), `CCACHE_CONFIGPATH`, `CCACHE_TEMPDIR`, `PYTHONDONTWRITEBYTECODE`; the `osvgpu-catgen`/`osvgpu-sign` multicalls record argv and cwd in `logs/multicall.jsonl` (6.2); the `osvgpu-gen` link in `<scratch>/bin` (4.4, 4.18); v7.3: `d3dcompiler/d3dcompiler_47.dll` in the copied part and its required content; toolchain executables through `Verified::program` (4.4); v7.3 r3: the `d3dcompiler/` required-content patch lands before the coordinator's first driver `toolchain import` (4.4 sequencing rule, R3); a verifier entry point that returns every mismatch, for PT-12's `toolchain_check.failures` (6.1, N10); `nvos inputs import` copies the import lock and ledger sequence (4.17 step 3, R4); v7.3 r4: the rule-2 resolver with physical-prefix `..` normalization, byte-equal recorded targets and allowed roots, shared by `program()` and `check_manifest_requirements`, which refuses (2) an import whose `PROGRAMS` chain does not resolve, in one patch with its tests and mutants (4.4, PT-15-5 review F5 as corrected by PT-07-4 review finding 4); `x86_64-w64-mingw32-ar` in the 4.4 program list (PT-07-4 review finding 5, already in `inputs.rs`); v7.3 r6: `grep`, `tail`, `realpath`, `spirv-as` and host `as` in the 4.4 program list after the recipe scan (PT-12-2 F5; a new toolchain digest); v7.3 r7 (review PT-01-17 R4): also `timeout`, `spirv-val` and `x86_64-w64-mingw32-dlltool`, added by the PT-07 patch after PT-07-6 (PT-07-7; PT-07-6 `a32272b5b` pinned the first five), before the one driver toolchain import (wording corrected in v7.3 r8, review PT-01-18 F2); `ROUNDS_BUILD_SCRATCH` set by `Build::make` (8.5 row, PT-07-5 nit 5); v7.3 r8 (review PT-01-18 F1): `Build::make` takes the job's `WINEPREFIX` (`<scratch>/wine`) and Wine `TMPDIR` (`<scratch>/tmp`) instead of copying a per-build `<side>/wine` and setting `<side>/tmp` (main `recipe.rs:108-112`, `:200-205`); `HOME`, `CCACHE_BASEDIR`, `ROUNDS_BUILD_SCRATCH` and `BUILD` stay per side (3.3, 8.5); test: two builds in one job see the same `WINEPREFIX` and `TMPDIR` and no `<side>/wine` exists; mutant: the per-side copy restored; v7.3 r9 (review PT-01-19 F1): the build view binds the job's scratch for every side and only `--chdir` names the side (4.4), its test and mutant |
| PT-08 | 4.3 `--verify-repro` (same identity, exact bytes for every role, the same relative `BUILD=../../build` in two scratch paths, v7), 6.2 repro rule (v6: no normalisation, `unsigned_sha256` diagnostic only) and its two mutants, 6.1 `repro` block, 4.16 `[[schedule]]`; v7.2: the CodeView mask for symbol-enabled profiles (6.2: masked unsigned images, per-side re-make of signed SYS, catalogue, `SHA256SUMS` and ISO from `logs/multicall.jsonl`, PDB recorded only, `repro.outcome`, the three mask mutants); v7.3 r6: replay and ISO run toolchain programs only through `Verified::program` (4.3, 6.2 step 2; PT-08-2 F3); a failed proof gives `different` with `repro.reason`/`reason_detail` and a stale `repro/` is removed and recreated (6.1, 6.2 item 5; PT-08-2 F2); `-o <scratch>/out.iso` spelled absolute (PT-08-2 nit 4); v7.3 r7 (review PT-01-17 R3): the proof runs only when every differing file is in the masked set, otherwise `reason` null; an unsigned-SYS byte outside the GUID is `rsds`; the `reason` value set is unchanged (6.1, 6.2 item 5); v7.3 r8 (review PT-01-18 N2, F1): the proof runs only when every differing file is in the masked set and present on both sides (6.1, 6.2 item 5), its one-sided `cat` fixture; `<scratch-x>` is the side directory of 3.3, never `scratch/repro/`; v7.3 r9 (review PT-08-3 nit 4, wording only): `replay-mismatch` also covers keys, recipes or build identities that differ between the sides; the replay calls the multicalls' library entry points in-process with the `Verified` handle (6.2 items 2 and 5); the `reason` values are unchanged; v7.3 r10 (review PT-01-20 F2, N3, wording only): keys or build identities that differ (checked before the replay) or recipes that differ (compared after it), and a replay step that fails before the recipe comparison is `replay-failed`; a replayed argv equals the recorded one with paths below the side's `stage/` moved to `repro/stage/` (6.2 items 2 and 5) |
| PT-09 | 2.1 (key and build identity), 3.1 `artifacts/`, 4.3 (two make invocations, distinct programs, the ISO step with its fixed times and `genisoimage` argv; the golden argv asserts the explicit `OSVGPU_CATGEN` and `OSVGPU_SIGN`; v7: it asserts `BUILD=../../build` and goals `../../build/<program>`, ISO inputs are copies never hard links, `program` subdirectory paths), 6.1 `build` block, 6.2; uses the job runtime (13.1); v7.2: the golden argv asserts `OSVGPU_GEN` (4.18; whichever of PT-09 and PT-39 lands second adds it); 8.2 lock order: `mirror` work before `artifact-<key>`, which nests only `versions` and `ledger`, released before the end steps; v7.2 r3 (N6): admission, including the heavy-step check before the compile, under `scheduler` before `artifact-<key>`, never waiting for `scheduler` while holding it; re-check published after taking it; v7.3 r6: a cache hit takes no admission sample and no `artifact-<key>`; `admission` with null measurements (4.3 "Admission only when a build runs", 6.1, 8.6; PT-09-1); its test and mutant; v7.3 r7 (review PT-01-17 R2): only a plain build without `--verify-repro` is a cache hit; a published key with `--verify-repro` still measures, and every compile (including the `--compare` build) passes the heavy-step admission; its two further tests and mutant; v7.3 r8 (review PT-01-18 F1, N5): `--verify-repro` side B in `scratch/verify/` (3.3) on the job's one prefix and `TMPDIR`, built after side A, with the 8.3 b Wine stop of that one prefix after each build and no second prefix or stop path (drop `scratch/repro/wine` and its stop); a compile that takes no `artifact-<key>` passes its heavy-step admission after the job released `artifact-<key>`; test: a symbol-profile `--verify-repro` job whose sides differ only in the GUID gives `masked-codeview`, and `scratch/verify/wine` and `scratch/verify/tmp` never exist; mutant: side B in `scratch/repro/` (the proof removes it, so `rsds`); v7.3 r9 (review PT-01-19 F3, F4): side A publishes and releases `artifact-<key>` before side B's admission; a published key still compiles side A, and the comparison never uses the published files; a failed Wine stop after a build ends the job `infra` (4) with no further build (4.3); their tests and mutants; v7.3 r10 (review PT-01-20 N1, N2): side A's publish and `artifact-<key>` release precede its Wine stop, whose step name is `wineserver -k`; `infra` (4) is the result's status and the process exit follows 3.3 step 3 (3.3, 4.3) |
| PT-10 | 4.3 `--compare` (v6: compare build with the base key's identity, never an artifact; v7: the gated set, `differs[].gated`, and the three tests named there), 6.1 `compare` block, 6.8 `gated` and `default-unchanged` (v7: only `gated: true` entries fail), gate block `default_unchanged` (v7 entry shape); v7.2: `differs[].masked` under 6.2's mask, never failing `default-unchanged`; v7.2 r3 (N7): a reused base side keeps `masked: false` entries (no unsigned SYS, no `multicall.jsonl`); the mask applies only to a base side built in the same job; v7.3: the body of the gate hook `default_unchanged` (4.5 "What PT-10 provides"); v7.3 r7 (PT-10-1): only profiles on both sides are compared, `compare_unmatched` and `default_unchanged.candidate_only_profiles` (4.3, 6.1, 6.8), a missing `default` fails the suite, the compare build passes the heavy-step admission (4.3; review PT-01-17 R2), its tests and mutant; v7.3 r8 (review PT-01-18 F1): sides in `scratch/compare/base/` and `scratch/compare/candidate/` (3.3) on the job's one prefix and `TMPDIR`, run one after another and, in a gate job, sequentially with the Wine suites, with the 8.3 b Wine stop after each build (drop `stop_compare_wine` and the per-side prefixes); test: a gate job with `default-unchanged` and a Wine suite sees one `WINEPREFIX` and `TMPDIR` in every step and no `scratch/compare/*/wine`; mutant: a per-side prefix (caught by that test); v7.3 r9 (review PT-01-19 F2, F3): a compare side is `scratch/compare/*` even as the job's first or only build; the side directories are removed between profiles; test: a two-profile `--compare` whose second profile's `build/` holds none of the first profile's files; mutant: no removal between profiles; a failed Wine stop after a compare build ends `default-unchanged` `infra` and the gate (4.3, 6.4); v7.3 r10 (review PT-01-20 N1, N2, N5): a publishing base side publishes before its Wine stop; after a failed stop the `compare` block keeps the profiles already recorded; each side built in the job keeps its build log as `evidence/build/compare-<profile>-{base,candidate}.log` (4.3, 7.1) |
| PT-11 | 6.3 (block, comparison, writer rule), 9.4 `hash`/`driver_files`; live: 9.7 `install` case |
| PT-12 | 4.5 (`needs` detection), 4.15 and 12.3 `rounds migration check` as the `migration-ledger` suite (v6: key order, special targets; PT-03 is Done), 6.8 `default-unchanged` run as a gate check, 6.4 (`make-test` isolation, the `c-tests` suite entry, its `SUITES`/`SUITE` summing and three-part case IDs, rule in 13), 6.1 gate and `self` blocks, 4.16 `self install`, 8.5 tool-suite `PATH`; uses the job runtime (13.1) and the toolchain (PT-07); v7.2: suites `generated` and `gen-parity` (6.4) and `OSVGPU_GEN` for every make suite (8.5); v7.3: toolchains verified as units in step `toolchain-verify` (`verified|absent|failed|not-needed`, a `failed` toolchain = infra (4) with no suites, `skip_reason` values, 4.5, 6.1); `default-unchanged` reported `skipped-missing`/`compare-unavailable` until PT-10; builtins `inventory-live` and `offline-goals`, including the umd-sweep inputs from the toolchain (6.4); v7.3 r3: `rust` suites also need the driver toolchain (4.5 table, R2), cache hit only when every needed toolchain is `verified` (N2), `toolchain_check.failures` lists every mismatch (N10), `offline-goals` goal and suite deadline, direct-goal statuses, stale-verdict removal (6.4, R7); v7.3 r6: the 8.3 b Wine stop after each Wine suite, never an unconditional `wineserver -k` (6.4; PT-12-2 F1): v7.3 r7 (review PT-01-17 R1): one job prefix `<scratch>/wine` and `TMPDIR=<scratch>/tmp` for every Wine suite and goal, run sequentially, no re-copy before a successful stop, its tests and mutants; 8.7 allocated-space limit with a small test limit (PT-12-2 F4); `toolchain verify` without a name and the minimum `[toolchain]` keys (4.4, 5.1; PT-08-2 F5); the in-view `wineserver -p` test (8.3 b, review PT-01-16 N4, with PT-07) |
| PT-13 | 6.8, gate block `fails_on_base`/`mutants`; v7.3 r5 (PT-13-1): declared cases are `c-tests` case IDs validated before any trial, one full `test-c` trial on the base and one per mutant (no single-case selector), case status read from its `SUITE` block, `fail-build` only without a `SUITES` line (accepted on base, never a catch), `no-result` with `detail` (`suite-missing`, `case-missing`, `case-duplicate`, `protocol-invalid`, `timeout`) never accepted or caught, `mutants[].test_status`, trial logs `evidence/gate/<suite>/<trial>.log` (6.1, 6.8); v7.3 r6 (review PT-01-16 N7, N8): `timeout` decided before `fail-build`; `test_paths` includes a new C binary's `mk/host-tests` file; reviewers read `base.log` on `fail-build` (6.8) |
| PT-14 | 6.7, 4.7 `override`, `check_run_allowed` (13); PT-21 wires it into 4.9 |
| PT-15 | 3.1 `mirror/`, `work/`; 4.0 error document (exits 4, 6); 4.2 (`work drop` document); the job runtime 13.1 (2 `test` kind, 3.2 ledger and pending envelope, 3.3 five-step finish order with the full `done:<status>` `job.json` and `spawning` marker (v6: groups stopped first, idempotent step 2, Wine stop at step 3, result read back from `logs/job.json`, the two ledger sequences), 6.1 envelope, 8.1–8.3 a–d with evidence-ordered dead-job classification (v6: case 5 result first, case 1 literal, unparseable `job.json` is 70, `job.lock` never created by recovery, `mirror` only in rule e; v7: `ENOENT` read with the ledger, creation under `scheduler`, `work start` reservation under `scheduler` (4.2); v7.1: `admitted` without `created` is case 5, one `removed` per entry (3.3), case 1 stops a Wine retry step, reservation lock `work-<card>-<n>` with `scheduler` released before the clone, `work drop` holds `ledger` only per append), marker-proven leader-absent kill, `ledger` lock per append, group identity, zombies and `wineserver -k`, 8.3 f hook registry, 8.5 guard, 8.6 aiswarm one-shot, 8.7); v7.2: 8.3 a holds `toolchain` (`LOCK_NB`) across its `toolchain-partial` entries and skips them while it is held, and skips an `artifact-partial` while its `artifact-<key>` is held; v7.2 r3 (F7): all `toolchain-partial` entries of a pass handled together after the other rule (a) entries; 8.6 heavy-step admission for a build before `artifact-<key>` (N6); v7.3: `stop_wine` names `wineserver` through `Verified::program`, never `State::path` (4.4 "Toolchain executables"); v7.3 r2: 8.3 a skips a `mirror` `intent` while any `work start` reservation is live (review PT-15-4 note 3); v7.3 r3: `nvos-inputs-partial` in the 8.3 a `toolchain` batch (removed like `toolchain-partial`, R6); `Verified::program(&self, &str) -> io::Result<PathBuf>` with finish and recovery on `open_inventory` (4.4, R5; PT-15-5 as built); the 8.3 `mirror` rule is met by main `9670c2e4b` (no change owed); v7.3 r4: the 8.3 b "Wine stop" (prefix scan `S(P)` on `/proc` environ, no `-k` and no toolchain when it is empty, exit status recorded as `exit_code` and never judged, 30 s polls, causes `toolchain-unverified`/`kill-timeout`/`server-alive`/`scan-error`, exit 70 at job end, one recovery attempt then `failed` `keep = true` with `detail`, kept jobs skipped by rules (a)/(b)), its five tests and four mutants (PT-15-5 review F1, F3); the review's ready resolver tests (PT-15-5 finding 2) land with the PT-07 resolver patch (4.4); v7.3 r5 (coordinator decision on O3): `rounds recover --retry <job-id>` (4.16: coordinator role, `scheduler` plus `job.lock` `LOCK_NB`, cases 1 and 2 only, the unchanged 8.3 b Wine stop with step name `wine-stop-retry`, released → `removing, removed` and exit 0, kept → another `failed` with `retries` and exit 4, `rounds.recover/1`), the extended 3.3 ledger sequence and 3.2 `detail.retries`, its five test groups and four mutants (4.16), 13.1; v7.3 r6 (review PT-01-16): the Wine-stop step lines go to the job's current journal and a retry looks for `wineserver -k` or `wine-stop-retry` there (3.3, 4.16 steps 5–6, 8.3 b case 1; F1) with the case 2 kill-point test and mutant; `rounds.status/1` `attention` (4.16; F3); the 4.0 exit-70 exception and `result show` refusal of a kept job (4.0, 7.2; F3); Wine-stop and `recover --retry` rows in 8.4 (F6); 8.7 counts allocated space (`st_blocks` × 512) with a configurable byte limit for tests (PT-12-2 F4); `/proc/self/status` uid and last-`)` stat parsing (8.3 b; N3) |
| PT-16 | 4.6, 4.7, 6.5, 3.2 `queue-refs/` (lifecycle state plus `reviews`/`native_jobs`), 8.3 e (submit); v7.3 r5 (PT-16-1): the submit commit message and identity (4.6 step 2), empty diff refused (2) and `patch_id` always 40 hex (6.5), `rounds queue refs` with `rounds.queue-refs/1` instead of `queue list` (4.10, 5.2), the legacy queue close-out rule with no importer (4.6; "imported or closed out" maps to the freeze point, resubmission and the card record) |
| PT-17 | 4.8 (precondition `gated` + accepted review; `merging` at step 4; gate failure keeps `gated`), 8.3 e (merge), D3; v7.3 r5: an empty rebased diff is `changed diff` (4.8, 6.5); the first live `rounds merge` is the legacy queue freeze point (4.6) |
| PT-18 | 10.1 (locks, cancellation), 10.2 (custody check/take with idempotence, c00 leftovers, trigger check; foreign-change check; v7: owner approval of evidence preservation before closing a round with retained children), 9.6 guest recordings, 9.8 (v7: wrappers `systemd-run`, `chown`, `sha256sum`, `nice`, `ionice`, `depth`, the `systemd-run` swtpm argv, the owner-approved recorder install path; v7.2: `signal`/`cancelled` line fields, the reaper `rounds record-reaper` and its cancellation guarantee, tests and mutants, `raise_self`; guest header `helpers` and `transport_adapter`; digest-backed payloads; 9.6 transport adapter), 3.4 (evidence path), 4.11, 4.12, 8.6 Edi; 8.3 f hook `host-step`; v7.2 r3: reaper started without `ROUNDS_RECORD_TOKEN` (N3), group kills only with a token-carrying member found via `/proc/<pid>/stat` field 5, no signal 0 (N4), line field `call` and the duplicate check, test (e) (N5), `SIGPIPE` exception and `EPIPE` forwarding (F5), the recorder rewrites payloads at record time into `payloads/` beside the log (F8), recorder mode defined (nit 3), daemon effects outside the guarantee (nit 5), fourth mutant; v7.3 r8 (PT-18-4 review F4): the reaper's first phase scans every 100 ms for the full 10 s, and an empty or unreadable environ is never taken as "absent" within it (9.8 step 4), its tests and mutant; v7.3 r9 (review PT-01-19 N4): second mutant (an empty environ not rescanned); a scan failure persisting to the end of the `SIGKILL` phase appends the line and stops the session (9.8 step 4) |
| PT-19 | 9 (all of 9.1–9.7: framing with the stream byte and direction rule, messages, `hello` with the fixed `schema`, `boot_id`, `upload_streams` and the drain in every outcome, ops including the LUID join (9.4.7; v7: `STATUS_BUFFER_TOO_SMALL` retry) and the console screenshot helper (9.4.8), the interactive worker and session-local job objects (9.4.1, v7; v7.1: the worker exits when `PeekNamedPipe` or a frame write reports its pipe closed, never opens the service process; 9.7 `exec-service-kill`; v7.2: registered from task XML, no `/tr`, offline length test), paths, `child runner-check`), 1.2 allowlist; live: 9.7 in wave 3; 8.3 f hook `runner-session` (with PT-21); v7.3 r3: the 9.7 `install` case calls `rounds_core::ringlog::collect` and accepts `no-provider` only for a package without `osvgpu-ringlog.exe` (9.4.4) |
| PT-20 | 6.9 (v6: several manifests per program, duplicate-invocation refusal, coverage by any manifest; v7: `steps` in the duplicate tuple, `run:<name>` checks, `risk` ≥ profile, `program` subpaths, regex dialect validated with `regex-syntax` (v7.2: by `verdict::compile`), the inventory groups 1–3 and dispositions), 1.4 `regex-syntax`; v7.2: the validator switches to `verdict::compile` when PT-23-3 vendors `regex`; v7.3: the inventory and its live test are gate inputs (6.4 `inventory-live`, `offline-goals`); no PT-20 change is required; v7.3 r3: the `recipe_runs` matcher for the C umd-sweep line is changed in PT-39's recipe-switch patch (6.4 step 5); PT-20 reviews it |
| PT-21 | 4.9, 6.1 `run`, 8.4, 6.9 `run:<name>` prerequisite (v7); calls PT-11's binding check and PT-14's `check_run_allowed`; v7.2: calls PT-23-3's `rounds-core::verdict::judge` (6.9), never reimplements the verdict; v7.3 r3: run step 10 and the pre-quarantine collection call the ringlog hook `rounds_core::ringlog::collect` with the 9.4.4 infra classification (`timeout`, `runner-lost`, `ringlog-failed`) |
| PT-22 | 4.10, 4.16 `serve`, 8.6 (scheduler, Edi), 3.2 `queue/`, `slots/`; extends 13.1; 8.3 f hook `slot-lease`; v7.3 r3 (PT-22-1): socket framing `rounds.serve-request/1`/`rounds.serve-response/1`, `rounds serve stop`, SIGTERM = default action with recovery at next start (4.16), slot record keys `rounds.slot/1` and queue `wait` (3.2), durable `admission-wait` and heavy-step admission (8.6), cancel commit point (4.10); v7.3 r6: `serve stop` waits for its jobs without holding `scheduler`; `queue refs` takes no lock (8.2; review PT-01-16 F6); `rounds.status/1` other members on top of PT-15's `attention` (4.16); v7.3 r7: `--no-wait` without `serve` refused (2) before any lookup, a cache hit included, its tests and mutant (4.0; review PT-09-1 finding 4); scheduled jobs pass the same queue and admission (4.16, R2); `status` classifies `internal` jobs itself (4.16; review PT-01-17 N6) |
| PT-23 | PT-23-2 (merged): the probe side of 6.9 (`EXIT <code>` last, `--reference <kind>`, `ROUNDS_OUT_DIR`, `ROUNDS_REFERENCE_DIR`). PT-23-3 (v7.2): the tool-side verdict `rounds-core::verdict::judge` (6.9 rules 1–4, line splitting, `regex::bytes`, 1.4 `regex`; 6.1 `exit_line_ok`, `judged`, `unmatched_patterns`) with offline tests on recorded stdout; `verdict::compile` shared with the `manifests` validator (6.9, v7.2); v7.3 r6 (review PT-23-4 findings 2, 3): `regex-syntax` only as `regex`'s transitive dependency, follow-up removes its `[workspace.dependencies]` line (1.4); `exit_line_ok` is the EXIT line alone, follow-up drops `expected_exit_ok &&` and inverts `tests/verdict.rs:50` (6.9 rule 2) |
| PT-24 | 6.9 |
| PT-25 | 2 snapshot key, 3.4 snapshots, 6.1 `snapshot`, 4.9 `--cold` |
| PT-26 | 2.2, 6.9 reference pass, 3.1 `artifacts/references/` |
| PT-27 | 4.11 boot retries, infra events `boot-retry`, `first-boot-failed` |
| PT-28 | 4.9 `--batch`, 6.1 `batch` |
| PT-29 | 4.12, 3.4 channel (D5) and `slot define` (4.11), 6.3 `base_recorded`; wave 3 (13), including the named c00-on-c01 exception of 10.2 step 4 |
| PT-30 | 8.8, 4.11 quarantine, 6.1 `quarantine`, 10.1 `journal follow`; 8.3 f hook `xid` |
| PT-31 | 9.4.4 `osvgpu-ringlog.exe` provider, 6.1 `ring_log`; v7.2: may make the PDB and its GUID deterministic, then removes 6.2's CodeView mask by contract change; v7.3 r3: provider exit classes and runner mapping (9.4.4); PT-31-2's hook uses `ringlog-failed` instead of `host-command-failed` |
| PT-32 | 5.2, 5.3, 4.16 `serve` credentials/`mcp`; D2, D4 |
| PT-33 | 4.14 (D7, D7-E1, `gc-daily`), `gc --report`; extends 13.1; v7.2: toolchain removal only under the `toolchain` lock (4.14 "Toolchain removal": `LOCK_NB` around the batch, released before the mirror maintenance); v7.2 r3: a toolchain imported by a job whose `caller.card` is not Done is kept (4.14 item 8, F6); v7.3: never removes `nvos-inputs` (4.14) (r3, N9); v7.3 r4: every existing `tmp/jobs/<job>/` references the toolchain in its `inputs.toolchain` (job.json, else `logs/job.json`, else the ledger envelope; unreadable means every toolchain), read after taking `toolchain` (4.14 item 8, PT-15-5 review F3); test: a dead job's toolchain survives `gc --apply`, mutant: the job-directory reference ignored; v7.3 r6: a job directory that still exists holds its `tmp/runs/<job>/` (4.14 item 2, review PT-01-16 F2); test: a kept job of a Done card keeps `logs/job.json` across `gc --apply`; mutant: item 2 limited to queued/admitted/running; v7.3 r9 (PT-33-1 questions 1–3): "recent" caller jobs are those whose `tmp/runs/<job>/` exists; the `card-done` line shape (3.2: `kind` `card`, `id`, `ts` = `read_utc`, `card`); the per-card boundary and later Done cycles; the dry run and `--report` take no lock but `ledger` for the audit line, run no recovery and write nothing but the audit line (4.14); their tests and mutants; v7.3 r10 (review PT-01-20 F1, F3, N4): `card-done` carries `boundary`, the highest ledger `seq` noted before the board read that saw the card Done; `gc --apply` reads the board without a lock, then holds `scheduler` for recovery, the plan, its `card-done` lines and the `removing` lines and removals of the local paths under `tmp/`; ref and toolchain `removing` lines only under `mirror` (after a re-read of jobs, queue and gate pointers) and `toolchain`, and releases it before ref, snapshot and toolchain removals and the mirror maintenance; only `gc --apply` writes `state/cards/`; `--report` with `--apply` is refused (64); test: an entry created between the board read and the `card-done` append is kept; mutant: the boundary taken as the `card-done` line's own `seq` (3.2, 4.14); v7.3 r11 (review PT-01-21 F1, N1): tests: with `toolchain` held no toolchain `removing` line is written and the next recovery removes no toolchain; a job admitted after `scheduler` is released that names a planned WIP ref's tree keeps that ref; an entry created during the board read is kept; mutants: toolchain `removing` lines under `scheduler`; no re-read under `mirror`; the `seq` noted after the board read (4.14) |
| PT-34 | 6.1, 7, 4.13, 5.1 `[board]`; v7.3: gate `toolchain_check`, `skip_reason`, infra event `toolchain-unverified` (6.1) (r3, N9); v7.3 r3 (PT-34-1): `result diff` shape, `result post` output, post record `posts/<job-id>.json` with retry without duplicates, attachment name `result-<job-id>.json`, comment formatting (4.13, 7.3) |
| PT-35 | 6.9 `collectors`, 6.1 `collectors`, 12 |
| PT-36 | 6.9, 9.4 `exec` interactive, `screenshot`, `trace` |
| PT-37 | 6.4 `rounds-ctest`, the `test-c` target with `C_HOST_TEST_CASES` and `SUITES <n>`, one `SUITE` line per binary, case IDs `c-tests::<suite>::<case>`; the `c-tests` entry rule (13). PT-37 designs the fake WDK header set itself and submits the design with its first patch for architect review; there is no separate note |
| PT-38 | 6.4 `case-compare`, case IDs and `windrivers2/tests/host/case-map.toml` for script-style Python suites; the v6 direction rule (`agree`/`c-stricter`/`c-weaker`, owner decision D13; v7: `survived-both` and the gate block's `case_compare.mutants`); v7.2: `[[c_only]]` infrastructure suites in `case-map.toml` (6.4) |
| PT-39 | 12 destinations, 6.4; v7.2: 4.18 (`rounds-core::gen`, `rounds gen`, multicall `osvgpu-gen`, the generator table with `gl-fragment` and `vulkan-icd-argv`, canonical bytes, the comparable legacy message, the five Makefile recipe lines, the `BUILD_RECIPE` rule, fixtures, determinism, mutants, ledger moves), 1.4 `roxmltree` 0.20.0 vendored, 6.4 builtins `generated`/`gen-parity`, 12.2 (`gen_wsi_profile_table.py` obsolete); v7.2 r3: `gl-fragment` escapes every code point outside `0x20..0x7E` (N1); the generator lead-in names the other recipe scripts and their owners (N2); v7.3: before PT-43, the `umd-sweep` recipe and the live check's sweep-list rule move to the C runner (6.4 `offline-goals` step 5); #481 addendum: keep `replay_compiler_build.py` open through the documented operator switch and path proof (6.4 step 5, 15.2 item 4); v7.3 r3: suite naming rule (SUITE = the ported Python module; `c_test_umd_sweep_list` keeps SUITE `run_umd_sweep`, 6.4); the recipe switch carries the PT-20 matcher change; the build view already has `cc` (6.4 step 4) |
| PT-40 | 1.1 `nvos` crate, 4.17; v7.3: 4.17 `nvos catalog generate` stages, input snapshot (`nvos inputs import/verify/list`, `windrivers2/nvos/inputs.manifest`), `catalog-overrides.json` with its validation, `--adopt`, canonical rewrite of `catalog.json`, output `nvos.catalog/1` and its exit table; 3.1, 8.3 a, 8.4, 4.14; v7.3 r2: the builder picks the first snapshot (fewest `--adopt` entries, recorded in the handoff), the canonical rewrite is accepted with a semantic JSON equality check, no gate suite until PT-40 is Done (15.2 items 1–3); `nvos inputs import` is used only after PT-15's recovery handles `nvos-inputs-partial` (R6); v7.3 r3: overrides `move` and `scope`-creates-API, adopt entry order, file write order, adopt-reason exemption, import under `scheduler` with the PT-07 ledger sequence, `inputs verify --path`, pinned locale for the recording, sequencing after the first driver toolchain import (4.17; R1, R3, R4, N3–N7) |
| PT-41 | 4.17, 5.2 publisher rows; the NVOS interface contract is PT-41's own addendum to this note |
| PT-42 | 13 (rehearsal root, recorded old-route times), 8.3 drills, 10.2 foreign-change drill |
| PT-43 | 12.3 `--cutover`, 6.4 `script-ban`; v7.2: 4.18 deletes the `python3` branches, the `$(if …)`, the two `tools/*.py` prerequisites of `$(VULKAN_CATALOG_TABLE)` and the `tools/extract_gl_fragment.py` prerequisite of `$(BUILD)/production_gl_fragment.h`; v7.3: deleting `tools/umd_sweep.sh`, `tests/run_umd_sweep.py` and `tools/replay_compiler_build.py` needs `offline-goals` passing on main with the C sweep runner and toolchain-supplied inputs (6.4); `windrivers2/nvos/catalog.py` is deleted only after PT-40's parity on the imported snapshot |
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

**Open after v7.4 revision 8** (the Q1 and 16.10 D2 items unchanged from revision 3; the X01 order item added in
revision 5 and extended in revision 8 for `build.artifact`; nothing added in revisions 6 and 7).

- **Q1 (owner decision 2026-12-04).** Windows Update is disabled and never updates unless done manually (16.1).
- **Coordinator action (16.10 D1, 16.12 F14).** X01 merge order: PT-34's reader patch accepting suite status
  `not-run` merges no later than PT-12's writer. v7.4 r8 (review PT-01-29 nit 2): PT-34's reader patch making
  `build.artifact` nullable (`Option<Artifact>`, 6.1 r7) merges no later than PT-09's first writer of
  `artifact: null`.
- **Coordinator action (16.10 D2).** Create the scratch card `PT-34 board recordings (scratch)` on the thread board
  and name it on PT-34; PT-34's write recordings wait for it.
- **Deferred to PT-21 (interim decision written, 16.8).** Collector input bindings, output names and status
  mapping (PT-35-1).
- **Possible later change (not open for v7.4).** A fixed toolchain mount point inside the build view, which would
  make artifact keys relocatable across site roots (16.8, PT-09-2).

**Closed in v7.4** (section 16): PT-29-1 questions 1–4 (16.1); PT-27-1 (16.2); PT-33-2, review PT-01-21 N2, N5 (a)
and (b), and the review PT-01-22 mirror/toolchain admission gap (16.3); PT-12-3 review items a–f and PT-12-4 (16.4);
PT-10-2 and the PT-12 dispatcher mapping (16.5); PT-11-1 (16.6); PT-18-6 Q1, Q2 (N5 (c)), the 9.8 N4 ruling and
the PT-15-8 review N4 `S(P)` gap (16.7, 8.3 b); PT-09-2, PT-07-8, the §1 lint table (16.8); review PT-01-24
A1–A3, S1–S7 (4.12, 10.1, 10.2, 16.1, 16.2); PT-34-1 review D1–D9 (16.10); PT-22-1 review D1–D11 (16.11);
review PT-01-25 B1–B4, S1–S5, nits 1–7 (6, 7.2, 4.12, 5.1, 16.1, 16.10, 16.11); PT-38-10 F1, F5 (6.4); PT-34-2
lock and ancestry (8.2, 16.10 D3); PT-12 F12, F14 (4.5, 16.12); review PT-01-26 B1, B2, S1–S3, nits 1–6 (6, 3.3, 4.12, 4.13, 6.1, 8.2, 16.2,
16.10 D1, 16.11 D2, D5, D6, D9, D12, 16.12); PT-09-4 review F1 (4.3, 8.4); PT-07-10 review N3 (1.1, 1.6, 4.5, 8.4).

**Coordinator decisions written in v7.4 revision 5** (2026-12-04, review PT-01-26, PT-09-4 F1, PT-07-10 N3):

- **B1, baseline.** "Required" is measured against this contract at v7.4 revision 5; every later field within a
  major is optional with a stated default; an absent optional object is absent, never `{}`. Ledger `retries` and
  `boundary` absent → 0 (16.10 D1).
- **B2, cancel race.** The job's end step 1 (status decision) runs under `scheduler` and checks the cancel
  marker there (3.3, 16.11 D5).
- **S1, waiting `base`.** In-process `child stop` is exempt from queue ordering; a host exit 2 of `base build`
  returns each slot to its admission state (16.11 D2, D12).
- **S2, leasable.** Defined once: `free` or `needs-reset`, with "lease with reset" (guest users) and "lease
  without reset" (`child stop`, `slot define`, `base`) (16.11 D2).
- **PT-09-4 F1.** A toolchain mismatch after a build job exists ends `infra` (4) with `toolchain-unverified` and a
  `refused:` summary; a compile error in the `--verify-repro` second build is `infra` (4.3, 8.4). Confirms the
  coordinator's provisional decision.
- **PT-07-10 N3.** Step timeouts are constants in the code, listed in 8.4; there is no `config/timeouts.toml`
  (1.1, 1.6, 4.5, 8.4).

**Coordinator decisions written in v7.4 revision 2** (review PT-01-23 S4 and the coordinator's answers, 2026-12-04):

- **PT-09-2.** An artifact key identifies bytes within one site root `W` (2.1, 16.8). A fixed toolchain mount point
  is not adopted now and is recorded as a possible later change.
- **PT-10-2 / PT-12.** A rejected verdict or a missing `default` → suite `fail`; a build failure on either side →
  suite `fail` with that side's build log as the suite log; a Wine-stop failure and operational I/O errors →
  `infra` (16.5).
- **PT-12-4.** The gate worker and `Job::stop_wine` share PT-15's `stop_job_wine(state, job_id, digest)` (16.4 f);
  the four capture validators are native-only, outside the offline `python-tests` (16.4 g).
- **Windows Update pins (owner decision 2026-12-04).** Disabled, never updates unless done manually (16.1).

**Coordinator decisions written in v7.4 revision 3** (2026-12-04):

- **Board (PT-34-1 D2).** The board is always the configured thread board; the project board is unaddressable by
  construction: no `board=` argument, `board` must be `"thread"`, every reply's `/board/kind` and `/board/id`
  checked, every post preceded by a proving read (16.10).
- **No coexistence (D9) applied to Edi evidence (review PT-01-24 A1, nit 8).** New-tool `evidence/jobs/*` entries
  break the old tool's `round open`; accepted only because the old tool never runs after custody (3.4).

**Coordinator decisions written in v7.4 revision 4** (2026-12-04, review PT-01-25):

- **B1, readers.** Within a major, readers accept unknown fields and use stated defaults for absent optional fields
  (including `queue_seq` on old queue files); they refuse type errors, missing required fields, out-of-enum values
  and unknown majors. The tool's own documents survive `self install` (6, 16.10 D1).
- **B2, `base build` waiting.** Queueing (`--no-wait`), which holds all four leases at admission (A1); without
  `--no-wait` it is refused (2) unless admitted at once. In-process waiting was not chosen because an in-process
  waiter has no queue position and freed slots would reach queued run jobs first (4.12, 16.11 D2, D6).
- **B3, leasable.** `free` or `needs-reset` (r5 wording, review PT-01-26 S2: a lease holder that uses the guest
  resets a `needs-reset` slot first; `child stop`, `slot define` and `base` lease without reset); used everywhere, `child reset`
  included (16.11 D2, D9).
- **B4, kept job.** PT-01-16 F3 stands: a case-2 kept job is refused (2) by `result show|verify|diff|post`; the
  pending document's `state` set is unchanged (7.2, 16.10 D5).
- **S1, head of line per resource class.** Slotless jobs pass a `no-slot` refusal; in-process jobs are ordered
  after the queue while `serve` runs (16.11 D2, D6).
- **PT-38-10 F1.** A `test_ctest_*` suite may have one `[[c_only]]` entry (6.4); PT-38 keeps it.
- **PT-12 F12, F14.** No gate cache lock; a bad pointer is a miss; never-run suites are `not-run` (4.5, 16.12).

**Coordinator decisions written in revision 11** (review PT-01-21):

- **F1.** Under `scheduler`, `gc --apply` writes `removing` lines only for the local paths under `tmp/` it removes
  there (no toolchains); a WIP ref's `removing` line is written under `mirror` after `tmp/jobs/`, `state/queue/` and
  `state/gate/` are read again, a toolchain's under `toolchain` after the item 8 read, and none while `toolchain` is
  held; rule (a) of 8.3 completes only removals decided under their own lock; two tests and two mutants (4.14).
- **F2.** The revision 9 PT-33-1 decision below names the `boundary` field as the boundary (15.2).
- **N1, N3, N4.** A test and mutant for an entry created during the board read (4.14); the 8.4 Wine-stop row names
  `infra` (4) as the result's status (8.4); a `--verify-repro` job whose stop after side A fails has `repro` null
  (4.3).

**Coordinator decisions written in revision 10** (review PT-01-20):

- **F1.** `card-done` carries `boundary`, the highest ledger `seq` noted before the board read that saw the card
  Done; `gc --apply` reads the board holding no lock, then holds `scheduler` for recovery, the plan, its `card-done`
  lines and the `removing` lines and removals of the local paths under `tmp/`; ref and toolchain `removing` lines
  only under `mirror` (after a re-read of jobs, queue and gate pointers) and `toolchain` (revision 11, review
  PT-01-21 F1); it releases `scheduler` before ref, snapshot and toolchain removals and the mirror maintenance; an
  entry appended after the boundary is never removed in that pass (3.2, 4.14).
- **F2, F3, N1–N5.** Wording that follows the code and the reviewer's proposals: keys and identities are checked
  before the replay, recipes after it (6.2 item 5); the dry run and `--report` take only `ledger`, for the audit
  line, and only `gc --apply` writes `state/cards/` (3.2, 4.14); publish before the Wine stop (4.3); `infra` (4)
  status versus exit 70 (4.3); the replayed argv (6.2 item 2); `--report` with `--apply` refused (64) (4.14); the
  side build logs (4.3, 7.1).

**Coordinator decisions written in revision 9** (review PT-01-19, review PT-08-3 nit 4, PT-33-1):

- **F1.** The build view binds the job's `scratch/` for every build side; only `--chdir` names the side (4.4, 8.3 b).
- **F2.** A plain build and the first `--verify-repro` build use `scratch/`; every `--compare` and `default-unchanged`
  build is a compare side, also as the job's first or only build; the side directories are removed between
  compared profiles; only `wine/` and `tmp/` are always the job's (3.3, 4.3, 6.2 item 5, 8.5).
- **F3.** A failed Wine stop after a build ends the job `infra` (4); no further build starts; the prefix is kept for
  the job-end stop and `rounds recover --retry`; in a gate it acts like a failed Wine suite stop (4.3, 8.4).
- **F4.** `--verify-repro` side A publishes (or abandons its partial) and releases `artifact-<key>` before side B is
  admitted; publication does not depend on the repro outcome; the 8.2 "found published, reuse it" re-check does not
  apply, and both sides always compile (4.3, 8.2).
- **PT-33-1.** "Recent" caller jobs are those whose run directory exists (no time window); the `card-done` line is
  `kind` `card`, `id` the card number, `ts` the board read time, `card`; the card's latest `card-done` line sets its
  boundary for later Done cycles (its `seq` in revision 9; its `boundary` field since revision 10, review PT-01-20
  F1); `gc` without `--apply` and `gc --report` take no lock but `ledger` for the audit
  line and run no recovery (3.2,
  4.14).

**Coordinator decisions written in revision 8** (review PT-01-18 and the PT-06-3 and PT-18-4 questions):

- **F1.** Fixed build sides `scratch/verify/` and `scratch/compare/{base,candidate}/` on the job's one Wine prefix
  and `TMPDIR`, built sequentially with the 8.3 b stop after each (3.3, 4.3, 8.5).
- **F2.** The import wording: PT-07-6 pinned five programs, PT-07-7 adds the other three (4.4, 15.2 R4 below).
- **PT-06-3.** A key registered with another tree or profile is `internal` (70); registry corruption is `infra` (4)
  (2.3).
- **PT-18-4.** The reaper's first phase lasts the full 10 s (9.8 step 4).

**Coordinator decisions written in revision 7** (review PT-01-17 and the pending contract questions):

- **R1.** A job has one Wine prefix `<scratch>/wine` and one Wine `TMPDIR` `<scratch>/tmp`. Gate Wine suites and
  `offline-goals` goals share them, run sequentially, and each runs the 8.3 b stop at its end; the job-end stop,
  recovery and `recover --retry` use the same paths (3.3, 4.5, 6.4). This closes the revision-6 handoff's open
  question 3 (per-suite prefix layout).
- **R2.** Only a plain `rounds build` whose key is already published, and which compiles nothing, is exempt from
  admission. `--verify-repro`, `--compare` and every path that compiles take admission before `artifact-<key>`; the
  scheduled `repro-main-default` job is admitted (4.3, 4.16, 6.1, 8.2, 8.6).
- **R3.** 6.1 and 6.2 item 5 agree: an unsigned-SYS byte that differs outside the GUID is `repro.reason` `rsds`;
  when a file outside the masked set differs, no proof runs and `reason` is null. The value set is unchanged.
- **R4.** `x86_64-w64-mingw32-dlltool`, `spirv-val` and `timeout` are pinned now with the scan method in 4.4, PT-07-6 (`a32272b5b`)
  pinned five; the next PT-07 patch (PT-07-7) adds these three before the one driver toolchain import, which
  covers all eight additions (wording corrected in v7.3 revision 8, review PT-01-18 F2).
- **PT-10-1 (architect, on the coordinator's suggestion).** `--compare` and `default-unchanged` compare only
  profiles that both sides define; added and removed profiles are reported and never gated, because only `default`
  ships (4.3, 6.1, 6.8).
- **PT-09-1 review finding 4.** `--no-wait` with no `serve` is refused (2) before any lookup, a cache hit included;
  nothing is queued or run in-process (4.0, 4.16).

**Answered by the coordinator (2026-12-04 01:40Z; written in revision 6, review PT-01-16 F4).**

- **O1. How `serve` is supervised on aiswarm (PT-22).** No service-manager unit for now: a unit file is outside the
  project paths and needs owner authorization (AGENTS.md). The coordinator starts `serve` by hand and stops it with
  `rounds serve stop` (4.16); SIGTERM remains the designed fallback with recovery at the next start. The coordinator
  asks the owner when `serve` first runs for real; the contract works either way, and a unit, if approved, runs
  `rounds serve stop` before SIGTERM.
- **O2. Post retry window (PT-34).** Accepted: `serve` retries an unfinished post every 10 minutes for 24 hours
  (4.13).

**Coordinator decisions written in revision 6** (from PT-12-2, PT-09-1, PT-08-2 and PT-23-4): the 8.7 job directory
limit counts allocated space (`st_blocks` × 512) and tests use a configurable small limit; the driver toolchain's
program list gains `grep`, `tail`, `as`, `spirv-as` and `realpath` (4.4); gate make suites use the 8.3 b Wine-stop
post-condition, never an unconditional `wineserver -k` (6.4); a `rounds build` cache hit takes no admission sample
(4.3, 8.2, 8.6); replay and ISO steps run toolchain programs only through `Verified::program` (4.3, 6.2); the minimum
`[toolchain]` keys of `rounds.toml` and the refusal of `toolchain verify` without them (4.4, 5.1); a failed CodeView
proof records `repro.reason` and a stale `repro/` scratch is recreated (6.1, 6.2); `regex-syntax` only as a
transitive dependency of `regex` (1.4); `exit_line_ok` is the EXIT line alone (6.9); `ROUNDS_BUILD_SCRATCH` (8.5,
PT-07-5).

**Closed in revision 5.** O3 (resolving a job kept after a failed Wine stop, opened in revision 4): the coordinator
decided that PT-15 adds `rounds recover --retry <job-id>` (coordinator role). It is defined in 4.16: one more Wine
stop of 8.3 b with the job's `WINEPREFIX` and `TMPDIR`; on success the remaining end steps (3.3) and the ledger
lines `removing, removed`; on failure the job stays kept with an updated `detail` (3.2 `retries`). The interim
procedure of revision 4 (removing `tmp/jobs/<job>/` by hand) is withdrawn.

**Decided by the architect in revision 5** (no owner decision needed): the exits, output document `rounds.recover/1`,
locks and tests of `recover --retry` (4.16, 3.3, 8.2); for PT-13-1, the full-target trial without a single-case
selector and the `no-result` status with its `detail` values (6.1, 6.8); for PT-16-1, the legacy queue close-out
rule instead of an importer (4.6), the submit commit message (4.6 step 2), the refusal of an empty diff and the
always-defined `patch_id` (4.6, 4.8, 6.5), and `rounds queue refs` with `rounds.queue-refs/1` (4.10, 5.2).

**Decided by the architect in revision 4** (no owner decision needed): the Wine stop post-condition and its
outcomes (8.3 b), the uncleaned-job toolchain reference (4.14 item 8), the ledger field `detail` (3.2), the
`steps.jsonl` end-line field `exit_code` for `wineserver -k`, and the `..` resolution rule shared by `program()` and
import (4.4).

**Decided by the architect in revision 3** (no owner decision needed): the c-tests suite naming rule (6.4,
PT-39-1 item 7), the ring-log provider exit classes and the infra kind `ringlog-failed` (9.4.4, 6.1, PT-31-2), the
`result diff`/`result post` shapes and the post record (4.13, 7.3, PT-34-1), the `serve` framing, slot record keys,
durable admission waits, heavy-step admission and SIGTERM behaviour (3.2, 4.10, 4.16, 8.6, PT-22-1), and the
recovery `mirror` rule PT-15 must meet (8.3).

**Closed in revision 2.** The five questions raised by v7.3 (PT-01-11) were answered by the coordinator on 2026-12-03 at 23:05Z. The
answers are written into the sections named (v7.3 revision 2):

1. **First NVOS input snapshot (PT-40-1).** The PT-40 builder picks the upstream versions that give the fewest
   `--adopt` entries, and records the choice and the entry count in its handoff. The coordinator imports the
   snapshot (4.17 "First snapshot and recording").
2. **One canonical rewrite of `catalog.json` (PT-40-1).** Accepted: the one-time `--adopt` rewrite in the
   generator's own format, with the same data and 12 fewer whitespace bytes. `catalog.json` is a source file in Git,
   so this is not a publish. PT-40 shows a semantic JSON equality check of the old and new files (4.17 "Canonical
   form of the checked-in file").
3. **A gate suite for the catalogue.** None in v7.3. Once PT-40 is Done and the snapshot is imported, an amendment
   adds `nvos catalog generate --check` as a gate suite. The snapshot is then a declared gate prerequisite, and the
   suite is `skipped-missing` while the snapshot is absent (4.17 (c)).
4. **`tools/replay_compiler_build.py` (PT-39 row).** The documented `umd_sweep.sh` still relinks
   candidate sources and calls this helper. Keep the row open. Migrate the live sweep entry to the
   inventory-driven C sweep and verified toolchain compiler of §6.4 step 5, including the live
   sweep-list rule. The round path has no candidate compiler relink. Prove the replacement on
   main with `offline-goals`, the README switch and executable-path proof in §6.4 step 5 before
   PT-43 removes the wrapper and helper. A green gate alone,
   while the legacy sweep caller remains in use, is insufficient for an obsolete disposition.
5. **"Infra refusal" (PT-12-1).** Confirmed: a `failed` toolchain makes the gate job end `infra`, with exit 4, a
   result document and no suites run (4.5).

The umd-sweep row count (16 in the review, 18 `offline` rows on `c3eda5e6e`) is informational only. No rule depends
on it, because `offline-goals` derives its goals from the inventory.

## 16. v7.4 amendments (revisions 1 to 3)

This section is the v7.4 contract text for the items listed in 15.2 "Closed in v7.4". Where an earlier section and
this section differ, this section governs; each earlier section carries a one-line pointer here. The subsections are
in the coordinator's priority order. Revision 2 (review PT-01-23) changes 16.1, 16.2, 16.3, 16.4 (a)–(c), (f), 16.5,
16.6, 16.7, 16.8 and 16.9; the review's line references are to revision 1. Revision 3 (review PT-01-24, PT-34-1 and
PT-22-1 review questions) changes 16.1, 16.2, 16.3, 16.4 (g), 16.9 and adds 16.10 and 16.11.

### 16.1 Base recipes, `rounds.base-list/1` and single-slot define (PT-29; PT-29-1 questions 1–4)

**Recipe file.** `tools/rounds/bases/<name>.toml`, installed as `config/bases/<name>.toml` (1.6). `<name>` matches
`^[a-z0-9][a-z0-9-]{0,39}$` and equals the file stem. Every key below is required unless marked optional; an unknown
key, a missing key or a wrong type is refused (2) by `base build` before any host call
(`refused: recipe <name>: <key>: <problem>`).

```toml
schema = "rounds.base-recipe/1"
parent = "b0003"                     # ^b[0-9]{4}$; a live, published base in the Edi ledger (see "Parent")

[windows]
build = 26300                        # int: HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion CurrentBuild
ubr = 0                              # optional int: the same key's UBR; absent = recorded, not checked

[virtio_win]
iso = "/mnt/support/virtio-win-0.1.302.iso"   # below an input root of 10.1
sha256 = "303f7ae40dad495d6ae474fdc571df58958a4dbc5c37a522d80f9a203867949d"
balloon_driver_version = "100.103.104.30200"   # DriverVersion of the balloon device's bound driver

[runner]
tool_id = "<40 hex>"                 # a rounds tool ID installed under tmp/tool/<tool-id>/ on aiswarm

[signing]
testsigning = true                   # bcdedit {current} testsigning Yes

[autologon]
user = "micky"                       # Winlogon AutoAdminLogon "1" and DefaultUserName = user

[power]
fast_startup = false                 # Session Manager\Power HiberbootEnabled REG_DWORD 0

[[registry]]                         # zero or more additional check-only pins
hive = "HKLM"                        # only HKLM
key = 'SOFTWARE\Policies\Microsoft\Windows NT\Terminal Services'
name = "fDenyTSConnections"
type = "REG_DWORD"                   # REG_DWORD | REG_SZ
# value = 1                          # optional: check this literal
# absent = true                      # optional: check that the value does not exist
                                     # neither: inherited (see "Registry pins")
```

- **What the build sets and what it only checks.** A recipe build starts from `parent`: Windows, test signing,
  autologon and every `[[registry]]` value are inherited from it and only **checked**. The build **sets**,
  through the QEMU guest agent (below), the runner (always), the balloon driver and `BalloonService` (when
  the version differs), `HiberbootEnabled = 0` and the fixed Windows Update values below. The deployed support
  build (`vgpu_rounds.py` `_base_build_locked`, `:814`, with `BALLOON_PS`, `:476`) sets only the balloon; it never writes
  `HiberbootEnabled`, which the deployed tool writes only in the package install script (`INSTALL_PS`, `:523`).
  Writing it in a recipe build is therefore new, not a port.
- **Parent.** `parent` must name a base whose Edi ledger entry `base/<id>` is live and has a `published` line;
  otherwise the host refuses (2) with `parent <id> is not a live published base`. It need not be the deployed
  tool's current base: `_base_build_locked` always builds from `current_base()` (`:821`, the newest published base),
  while a recipe names its parent so that the build follows from the recipe alone. The host holds `ledger.lock` for
  the whole build, as deployed (`base_build`), so the parent cannot be retired meanwhile. **Slot exclusion (v7.4 r3,
  review PT-01-24 A1).** Holding `ledger.lock` for hours is safe only because no slot is active: the deployed
  `base_build` refused whenever a round was open (`:816–817`), so no slot ever ran during a build, and the new tool
  opens no rounds after custody (10.2). So `base build` needs **all of c01–c04** idle, not leased to any job and their
  domains shut off; the aiswarm scheduler leases all four to the base job for its duration (4.12, 16.11), and
  `rounds host base build --recipe-json` refuses (2) `refused: slot <slot> is not shut off` for any slot domain that
  is not `shut off` (checked under `ledger.lock` at step 1). This is a named exception to 10.1 "Locks" (lock held per
  read-modify-append). The per-append alternative was rejected: it would need its own exclusion for the parent
  (`_retire_bases` skips only a base backing a live qcow2, `:776–779`) and for the host `gc --apply`, which discards a
  pending `build` entry whenever c00 is shut off (`:1503–1509`), as it is during step 11's copy. Test (PT-22/PT-29): a
  run job queued during a base build is not admitted until the base job ends. Mutant: only c01 leased (caught: the
  queued job is admitted).
- **Recipe parent retention.** The coordinator configures Edi publish retention to preserve all deployed recipe parents through `pinned_bases` in `config.json` (base IDs, additional to `keep_bases`; owner 2026-12-07 / #574). A pin protects only bases whose removal has not started; a base already recorded `removing` is always removed, so pin every recipe parent before any publish.
- **Windows build granularity.** `windows.build` pins `CurrentBuild` (26300 from archived #121 evidence; the
  `10.0.26100.9818` value in `d3d9-hal-caps.md` is a DLL file version and is not used). `CurrentBuild` is `REG_SZ`;
  the gate parses it as a decimal integer (anything else is a mismatch with `actual` the raw string) and compares it
  with `windows.build`. `ubr` (`REG_DWORD`) is optional because no UBR has been recorded; when absent, the observed
  UBR is recorded in `components.windows_build` only. `components.windows_build` is the string
  `10.0.<CurrentBuild>.<UBR>`, the form 6.3 binds against.
- **Registry pins.** Every build sets these fixed `REG_DWORD` values via QGA, creating missing keys, and checks
  both type and value after the cold restart (or immediately after setting when there is no restart):
  - `HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU`: `NoAutoUpdate = 1` and `AUOptions = 1`.
  - `HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate`: `DisableWindowsUpdateAccess = 1`.
  - `HKLM\SYSTEM\CurrentControlSet\Services\{wuauserv,UsoSvc,WaaSMedicSvc}`: `Start = 4` in each service key.
  A mismatch fails the build. An additional `[[registry]]` entry with `value` checks that literal
  (`REG_DWORD`: integer; `REG_SZ`: string); with `absent = true` it checks that the value does not exist;
  `value` and `absent` together are refused (2). An entry with neither is **inherited**: when the parent's
  `base.json` `components.registry` has an entry with the same `hive`, `key` and `name`, the gate checks
  that the observed `{type, value}` equals the parent's recorded one (absence included, with `expected` the parent's
  record); otherwise the build only records it. Additional pins are never written. Recording uses
  `registry_get` (9.4.2): a missing value is recorded as `{hive, key, name, type: null, value: null}`, and a missing
  key (`not-found`) records each of its listed values that way. An observed type other than the recipe's `type` is
  recorded as observed and, for a checked pin, is a mismatch.
- **Runner tool ID.** Not an owner decision: the coordinator writes the tool ID installed on aiswarm when the first
  recipe is written (`tmp/tool/current`). `base build` refuses (2) when `tmp/tool/<tool-id>/rounds-runner.exe` does not
  exist.
- **Canonical recipe and digest.** `base build` converts the TOML to canonical JSON (`rounds.base-recipe/1` object,
  keys in code-point order at every level, `registry` in file order, an omitted optional key omitted, no whitespace,
  UTF-8, no trailing newline). `recipe_sha256` is the SHA-256 of those bytes, so Edi can recompute it. The host
  refuses (2) when the canonical form of what it parsed differs byte for byte from what it received. `--recipe
  <file>` in 10.1's grammar is replaced by `--recipe-json`.

**Calls from aiswarm** (`rounds base build --recipe <name> [--publish]`, 4.12):

1. Refuse (2) when `tmp/tool/<tool-id>/rounds-runner.exe` is missing; compute its SHA-256 `<rs>`.
2. `rounds host put /mnt/vgpu/inputs/runner/<tool-id>/rounds-runner.exe` (10.1, 3.4). On its first write of that
   path the host appends `intent` and `created` of kind `input`, id `input/runner/<tool-id>`; when the file exists
   with SHA-256 `<rs>`, the host keeps it, appends nothing and reports success; a file with another digest is refused
   (2). This is not `slots/c00/media/`: the deployed `_base_build_locked` refuses a build while
   `slots/c00/media` exists (`:839–841`, "leftover builder state"), and `media/` is attached as the CD-ROM ISO, so a
   loose file there would never reach the guest.
3. `rounds host base build --recipe-json <canonical JSON> --runner-sha256 <rs> [--publish]` (the argv travels as
   one JSON array, 10.1), with the 8.4 `base build` limit. The host refuses (2) when
   `/mnt/vgpu/inputs/runner/<tool-id>/rounds-runner.exe` is missing or its SHA-256 differs from `<rs>`.

`rounds host gc --apply` removes an `input/runner/<tool-id>` entry (`removing`/`removed`) when no **pending** `build`
entry names it in `runner_input` (v7.4 r3, review PT-01-24 S2: `pending_build`, `vgpu_rounds.py:251–255`, op
`intent`, `created`, `removing`, or `failed` with `keep`; a discarded build ends `failed` without `keep`, `:1528`, and
no longer holds it). It removes the file, then `inputs/runner/<tool-id>/`, `inputs/runner/` and `inputs/`, each only
when empty, under `ledger.lock` (as `_expire_evidence` removes an empty round directory, `:1389–1390`), so the ported
`audit` reports no orphan `inputs` (S1). `put` creates these directories under `ledger.lock` after its `intent`
line. Test: `host audit` is clean after `gc --apply` removes the last `input` entry; a runner named by a `failed`
build without `keep` is removed. Mutant: the r2 rule "not `removed`" (caught by the second test). The runner's bytes
stay inside every base disk, and its digest in `base.json`.

**Host build sequence.** PT-29 ports `_base_build_locked` and changes only what this list says.

1. **Preconditions as deployed** (`:814–846`): no open round, no pending `build` entry, `c00` shut off, the borrowed
   mdev not in use, the disk budget; plus the parent rule above; plus `sha256sum <virtio_win.iso>` equals
   `virtio_win.sha256` (refused (2) otherwise; the deployed support build checked no digest).
2. **Balloon decision.** The balloon steps (6) run when the parent's `base.json` has no
   `components.balloon_driver` (every legacy base, including today's) or it differs from
   `virtio_win.balloon_driver_version`; otherwise they are skipped and no media is attached.
3. **Build entry and files as deployed.** `intent` of `build/<bid>` with the deployed `paths` (`disk.qcow2`,
   `nvram.fd`, `tpm-state`, `work.qcow2`, `domain.xml.tmp`, and `media` when step 6 runs), plus the fields
   `tool: "rounds"`, `recipe`, `recipe_sha256` and `runner_input: "input/runner/<tool-id>"`. When step 6 runs, the ISO
   is copied to `slots/c00/media/support.iso`, as the deployed `--support` build does (`:857–860`); nothing else is
   ever written to `media/`. The deployed leftover check is unchanged: success removes every build path, failure
   keeps them with `failed` `keep` until `rounds host gc --apply` (as deployed).
4. **Domain and first boot.** The deployed builder XML plus the runner channel (3.4), with the media when step 6
   runs; `_cold_start` and the agent wait (`agent_timeout_s`) as deployed.
5. **Runner bootstrap (QGA).** See the step table.
6. **Balloon (QGA)**, when step 2 says so, followed by `_clean_install_shutdown` and `_cold_start` (as deployed after
   `BALLOON_PS`, `:891–897`).
7. **Fast startup off (QGA).**
   **Notifications (owner 2026-12-07).** When the recipe sets `disable_notifications = true`, QGA writes machine policies for application toasts, consumer experiences, tips and Notification Center, plus toast and Notification Center policies in the loaded autologon user hive. After the final cold boot the build reads each DWORD back from its target hive, fails on missing or mismatched values, and records the verified values in `base.json.components.registry`. The widgets and feeds policies `Dsh\AllowNewsAndInterests` and `Windows Feeds\EnableFeeds` are not written: Windows 26300 denies SYSTEM write access to both keys (b0017 and b0018 builds, 2026-12-07).
8. **Tidy subset (QGA).** From `TIDY_PS` (`:548`) only what needs no script: `wevtutil.exe cl <log>` for `System`,
   `Application`, `Setup`, `Security` and `Microsoft-Windows-Kernel-PnP/Configuration`, then `defrag.exe C: /L`
   (retrim, the `Optimize-Volume -ReTrim` step). Their failures are recorded in `data.build.tidy` and do not fail
   the build (the deployed script runs with `$ErrorActionPreference='Continue'`). Not ported: deleting old
   `osvgpu-wddm.inf` packages (a base carries no driver package, 2.3) and deleting dumps, WER reports and
   `C:\Windows\Temp` (only the build's own boots wrote there). `WORK_PS` is not ported: the work disk is converted
   from the parent's formatted template (`:848`), and the gate checks `hello.work_volume` is `"W"`.
9. **Restart.** `_clean_install_shutdown` (`virsh shutdown`, `shutdown_timeout_s`), then `_cold_start`. The runner
   service starts with Windows.
10. **Base gate (runner).** See "Base gate".
11. **Finish.** `_clean_install_shutdown` replaces the deployed `_flush_and_kill` (which needs `FLUSH_PS`); then the
    deployed copy into `bases/<bid>/` (`:920–934`), `base.json` (below), `--publish` as deployed.

**QGA transport (steps 5–8).** Every call is `virsh qemu-agent-command <dom> --timeout <t> <json>` with a process
timeout of `t` + 30 s, `t` = 30 s, as the deployed `Host.agent` (`vgpu_rounds.py:172–180`); a non-zero `virsh` exit
or a reply without `return` is a failed call. A program runs as `guest-exec {path, arg, capture-output: true}` where
`path` is the program itself (no PowerShell, no `cmd.exe`), polled with `guest-exec-status` every 1 s up to the
step's limit, as `_guest_ps` polls (`:1194–1211`). A file moves with `guest-file-open`, `guest-file-write` or
`guest-file-read` in 32,768-byte chunks (each write's `count` checked) and `guest-file-close`, as `w11_guest.py`
`push_file`/`pull_file` do. `sc.exe`'s `name= value` arguments are two argv elements (`binPath=`, then the path).
All programs are under `C:\Windows\System32\` unless the row says otherwise. In the table, double quotes mark one
argv element that contains spaces; they are not part of the element (`guest-exec` takes an array; nit 1).
**Misses in `balloon-locate` (v7.4 r3, review PT-01-24 A2).** On Windows, `guest-file-open` of a missing path is an
agent error, so `virsh` exits non-zero (the deployed `Host.agent` returns `None`, `:177–179`; `w11_guest.py` `qga`
raises, `:51–61`). In `balloon-locate` only, a `guest-file-open` that fails is a **miss** when a following
`guest-ping` (`--timeout 5`, process timeout 35 s) succeeds; if `guest-ping` fails, the open is a failed call. No
error text is parsed. Within a letter, probing stops at its first hit (`BALLOON_PS` `break`s after the first
`$sub` that has `balloon.inf`, `:479–480`); every letter `D`..`Z` is probed, so that "exactly one letter" can be
checked (v7.4 r4, review PT-01-25 nit 3). Test: a fake QGA in which only `E:\Balloon\w11\amd64\balloon.inf` opens
gives `<src>` = `E:\Balloon\w11\amd64` after exactly 67 opens (3 for `D:`, 1 for `E:`, 3 each for the 21 letters
`F:`..`Z:`), 66 pings (one after each failed open) and 1 close. Mutants: an open failure taken as a failed call;
stopping at the first hit letter (caught: 4 opens).

| Step | Call (argv after the program) | Limit | Accepted | Notes |
|---|---|---|---|---|
| `runner-write` | `guest-file-open` `C:\Windows\Temp\rounds-runner.exe` mode `wb`, writes, close | 30 s per call | every write's `count` | the staged file from `/mnt/vgpu/inputs/runner/<tool-id>/` |
| `runner-query` | `sc.exe query RoundsRunner` | 60 s | 0 (exists), 1060 (`ERROR_SERVICE_DOES_NOT_EXIST`, new) | |
| `runner-stop` (exists only) | `sc.exe stop RoundsRunner` | 60 s | 0, 1062 (`ERROR_SERVICE_NOT_ACTIVE`) | then wait 10 s (9.1: `SERVICE_STOPPED` within 10 s) |
| `runner-move` | `robocopy.exe C:\Windows\Temp C:\ProgramData\rounds\bin rounds-runner.exe /MOV /IS /R:3 /W:2 /NP /NJH /NJS` | 120 s | bit 0 set and below 8 | `robocopy` creates the directory; exit 8 and above is failure |
| `runner-verify` | `guest-file-open` `C:\ProgramData\rounds\bin\rounds-runner.exe` mode `rb`, reads to `eof`, close | 30 s per call | SHA-256 of the bytes = `<rs>` | |
| `runner-service` | new: `sc.exe create RoundsRunner binPath= C:\ProgramData\rounds\bin\rounds-runner.exe start= auto`; exists: `sc.exe config RoundsRunner binPath= C:\ProgramData\rounds\bin\rounds-runner.exe start= auto` | 60 s | 0 | LocalSystem is `sc.exe`'s default account (9.1) |
| `balloon-locate` | for drive letters `D`..`Z` in order: `guest-file-open` mode `rb` of `<L>:\Balloon\w11\amd64\balloon.inf`, then `<L>:\Balloon\w10\amd64\balloon.inf`, then `<L>:\balloon.inf` (the `BALLOON_PS` order), closing each opened handle | 30 s per call | exactly one letter with a hit | `<src>` = the first hit's directory; zero or several letters: failure `balloon media not found (<n>)` |
| `balloon-pnputil` | `pnputil.exe /add-driver <src>\balloon.inf /install` | 300 s | 0, 3010 | as `BALLOON_PS` |
| `balloon-unregister` (when `sc.exe query BalloonService` exits 0; that query has the `runner-query` limit, 60 s, and accepts 0 and 1060, nit 2) | `C:\Program Files\VirtioBalloon\blnsvr.exe -u` | 60 s | 0 | as `BALLOON_PS` |
| `balloon-copy` | `robocopy.exe <src> "C:\Program Files\VirtioBalloon" blnsvr.exe /IS /R:3 /W:2 /NP /NJH /NJS` | 120 s | bit 0 set and below 8 | |
| `balloon-register` | `C:\Program Files\VirtioBalloon\blnsvr.exe -i` | 60 s | 0 | |
| `balloon-service` | `sc.exe config BalloonService start= auto` | 60 s | 0 | 1060: failure `BalloonService not registered` |
| `fast-startup` | `reg.exe add "HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power" /v HiberbootEnabled /t REG_DWORD /d 0 /f` | 60 s | 0 | the `reg add` argv of `logon_ddi_trace.py:103` |
| `tidy-log-<n>`, `tidy-retrim` | `wevtutil.exe cl <log>`; `defrag.exe C: /L` | 60 s; 600 s | 0 | failures recorded only |

`BALLOON_PS`'s Authenticode checks (`Get-AuthenticodeSignature` status `Valid` on `balloon.cat`, `balloon.sys`,
`blnsvr.exe`) are dropped: no in-box program reports Authenticode status without a script, and step 1's ISO digest
pins the exact bytes of all three files, which is a stronger check; `pnputil` still verifies the package catalog when
it installs. **Failure statuses.** A failed QGA call, an exit outside "Accepted", or a step over its limit fails the
build as deployed (`_stop_builder`, `failed` with `keep`), host exit 1 with
`data.build: {step, exit_code: int|null, stderr_tail: [str], detail: str}`. On aiswarm such a reply ends the base
job `infra` (4) with infra event `host-command-failed` and `detail` = `data.build`.

**Base gate (step 10).** The builder `c00` is not a slot, so there is no `rounds host runner c00`; the host opens the
c00 runner channel socket named in the live domain XML (3.4) itself and runs one session with `rounds-core`'s runner
client (the same code that aiswarm runs through `rounds host runner`, 9.1, 9.3) with the 8.4 runner rows:

- `hello`: `runner_sha256` = `<rs>`, `work_volume` = `"W"`;
- `registry_get HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion [CurrentBuild, UBR]` (Windows build);
- `exec C:\Windows\System32\bcdedit.exe /enum {current}`: a line `testsigning` … `Yes` when `signing.testsigning`
  (no such line, or `No`, when false);
- `registry_get HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon [AutoAdminLogon, DefaultUserName]`;
- `registry_get HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power [HiberbootEnabled]`;
- `registry_get HKLM\SYSTEM\CurrentControlSet\Services\RoundsRunner [Start, ImagePath]` and
  `…\Services\BalloonService [Start]` (`Start` 2, automatic);
- the balloon version: `exec C:\Windows\System32\pnputil.exe /enum-devices` with the `/enum-devices` parser of 9.4.7,
  exactly one `Instance ID` matching `^PCI\\VEN_1AF4&DEV_10(02|45)` (the `BALLOON_PS` pattern), then
  `registry_get HKLM\SYSTEM\CurrentControlSet\Enum\<instance> [Driver]` and
  `registry_get HKLM\SYSTEM\CurrentControlSet\Control\Class\<Driver> [DriverVersion]`, compared with
  `virtio_win.balloon_driver_version`;
- every `[[registry]]` pin.

Any mismatch fails the build: no base is written, the host exits 1 with `data.build.mismatches: [{pin, expected,
actual}]` and `data.build.pins: [{pin, expected, actual}]` (every compared pin; v7.4 r3), and the aiswarm job ends `fail` (1) with `base.gate.mismatches` (not a refusal). A runner session failure
is `infra` (`runner-lost`).

- **`base.json` on Edi** (written to `base.json.tmp` in the base directory, `fsync`, rename, `fsync` of the
  directory; 8.1 rules on Edi): the deployed fields `id`, `parent`, `driver_version` (null: a base carries no driver
  package, 2.3), `package_iso_sha256` (null), `gate`, plus `tool: "rounds"`, `recipe` (name), `recipe_sha256`,
  `components: {windows_build: str, virtio_win: {iso, sha256}, balloon_driver: str, runner_tool_id: str,
  runner_sha256: str, testsigning: bool, autologon_user: str, fast_startup: bool,
  registry: [{hive, key, name, type: str|null, value: int|str|null}]}` (each pin as **observed**). `gate` is
  `{result: "pass", ts, detail: {pins: [{pin, expected, actual}]}}` with `ts` the UTC time the gate ended, because
  the deployed `base publish` requires `gate.result == "pass"` (`:761–762`); a failed gate writes no `base.json`.
  PT-29 accepts optional recipe `browsers` entries (`firefox` and/or `edge`, each `{path,sha256}`).
  The base gate measures the installed paths and digests, requires a match, and publishes the measured
  entries as optional `components.browsers` in both base records. Omit the field for recipes without pins.
  FU-580: `browsers.firefox` (not `edge`) also accepts the optional pair `installer` (absolute host path of a
  Firefox `.msi` below an input root of 10.1) and `installer_sha256` (64 hex); one without the other is refused (2).
  The host checks the file's digest before any host or guest step (`refused: Firefox installer digest differs`),
  writes it through the guest agent to `C:\Windows\Temp\rounds-firefox.msi` on the first build boot, runs
  `C:\Windows\System32\msiexec.exe /i C:\Windows\Temp\rounds-firefox.msi /qn /norestart` (exit 0 or 3010),
  removes the MSI, writes `{"policies":{"DisableAppUpdate":true}}` to `<directory of path>\distribution\policies.json`
  and records `[{browser, installer, sha256, bytes, exit_code}]` as evidence `browser-installers.json`. The gate then
  measures `path` after the final cold boot as above; the installer keys stay in `recipe.json` and never enter
  `components.browsers`.
- **aiswarm `base` result block (v7.4 r3, review PT-01-24 S3; replaces 6.1's line).**
  `{base_id: str|null, recipe: str, recipe_sha256: str, components: object|null, gate: {result: "pass"|"fail", ts:
  str, detail: {pins: [{pin, expected, actual}]}, mismatches: [{pin, expected, actual}]} | null}`. `components` is
  the whole `base.json` `components` object above; `base_id` and `components` are null when no base was
  written. `gate` is null when the build failed before step 10. Like every kind block, it is serialised with keys in
  code-point order at every level (16.10 D4). Host exit 1 is mapped on aiswarm as: `data.build.mismatches` present and
  non-empty → status `fail` (1) with `gate.result` `"fail"` and `gate.mismatches` = that list (`gate.ts` the reply
  time, `detail.pins` the reply's `data.build.pins` or `[]`); otherwise → `infra` (4) with `host-command-failed`
  (`detail` = `data.build`). On success `gate.mismatches` is `[]`.
- **Recorded base (6.3 `base_recorded`).** A base is recorded when the Edi ledger has a live `base/<id>` entry, its
  `base.json` parses and its `id` equals `<id>`. A legacy base built by the old tool (no `recipe`) counts as recorded
  with `recipe` null; this keeps today's published base usable. The binding still compares the runner and
  `windows_build` from `hello` (9.3), and a legacy base has no runner, so no run reaches binding on it.
- **`rounds base list`** calls the new host command `rounds host base list` (read-only, no lock but a ledger read,
  120 s, 8.4 host `status` row) and prints
  `{schema:"rounds.base-list/1", bases:[{base_id, parent: str|null, published: bool, current: bool, recorded: bool,
  recipe: str|null, recipe_sha256: str|null, components: object|null, created_utc: str|null}], exit_code: 0}`,
  ordered by `base_id` ascending (code-point order). `current` is the deployed tool's current base; `components`
  is null for legacy bases; `created_utc` is the ledger `created` line's `ts`. Host failure: exit 4 with the error
  document of 4.0 (`detail: {step: "host base list", timeout_s}`).
- **Single-slot define.** The host grammar becomes `rounds host slot define <N> | --slot <slot> --job <job-id>`
  (exactly one form; both or neither is 64; `--slot` without `--job` is 64). `<N>` keeps the deployed meaning (the
  first `N` slots of `config.json`, sorted) and is never called from aiswarm. `--slot c0N` defines or redefines
  exactly that slot, holding its `slot.json` lock (10.1; for a slot not yet defined, the ledger lock only). It is
  refused (2) when the slot is not in `config.json`, its mdev is not listed by `mdevctl list -d` (the deployed
  refusal, `:642–643`), its domain is not `shut off`, the Edi ledger has a live `child` entry for the slot, or the
  domain exists in libvirt without a ledger entry. It writes `slots/<slot>/domain.xml.tmp`, runs `virsh define`,
  removes the file, and keeps the UUID (`virsh domuuid`) of a known domain; a new slot gets the deployed tool's
  `intent`/`created` lines. A redefine appends no Edi ledger line for the slot (as deployed). The reply's `data` is
  `{slot, domain, uuid, defined: "new"|"redefined", xml_sha256_before: str|null, xml_sha256_after}`; the domain XML
  before (`virsh dumpxml --inactive`) and after is kept as `evidence/jobs/<job-id>/<slot>/define/{before,after}.xml`
  (with the `evidence` ledger lines of 10.1 "Job IDs") and pulled to
  `tmp/runs/<job>/evidence/host/define/{before,after}.xml`. aiswarm's `rounds slot define <slot>` (4.11) calls only
  the `--slot` form, holds `slot-<slot>` (lease marked under `scheduler` at admission, 16.11), and writes a
  `child` result with `action: "define"`.
- **Tests (PT-29).** Recipe parse: every required key missing once (refused, mutant: a default for `windows.build`);
  `value` with `absent` refused; canonical JSON golden bytes and `recipe_sha256` built twice in two directories; a
  fake-QGA replay of the host build sequence (steps 5–8, built from the deployed reply shapes of `Host.agent` and
  `w11_guest.py`; PT-18's recorded QGA exchanges replace them when they exist) that checks every argv of the step
  table byte for byte and that nothing is written under `slots/c00/media/` but `support.iso`; one test per failure
  status of the step table; the inherited-pin rule (parent recorded → checked, parent without the pin → recorded,
  absent recorded → absent checked); a fake-host replay of `slot define --slot c02 --job <id>` that keeps the
  recorded UUID and the 3.4 XML (balloon, runner channel) byte for byte; `base list` ordering and the legacy
  `recorded` rule. Mutants: `--slot` defining every slot (the `<N>` path); `recorded` false for a legacy base; the
  runner staged under `slots/c00/media/` (caught by the leftover-check replay); an inherited pin recorded but not
  checked when the parent has it (caught by the inherited-pin test).

### 16.2 Boot attempts: evidence, classification and state (PT-27; PT-27-1 NOTE)

- **Attempts.** `child start` (and every start inside `run`, 4.9 step 6) makes attempts `a = 1, 2, 3` (`boot_retries =
  2`, 4.11). Each attempt is one host call `rounds host child start <slot> --job <job-id> --attempt <a>` (10.1) and
  one step in `steps.jsonl` named `child-start#<a>`, with the 8.4 limit `agent_timeout_s` + 180 s (1,080 s with
  the deployed 900 s). In the normal case the limit exceeds everything the host does in one call (an overrun, for
  example a hung `virsh start` under the deployed `Host.run` default of 600 s, `:103`, is the timeout row; v7.4 r3,
  nit 3), so that a running-domain timeout
  arrives as the host's exit 1 reply and not as a step timeout: TPM start (`_start_tpm`, at most 40 × 0.25 s),
  `virsh start`, the agent wait (`_await_agent`, `agent_timeout_s`), the failed-start cleanup (`_end_failed_start`:
  up to 3 state reads of 10 s with 2 s pauses, the 30 s shutdown grace, a 10 s reason read, `virsh destroy`, 3 more
  reads, the TPM stop), the QEMU log tail and the evidence below (screenshot limit 30 s). The aiswarm limit is the
  fixed 1,080 s; so that it stays valid, `rounds host child start --job` refuses (2) when Edi's `config.json` has
  `agent_timeout_s` above 900 (`refused: agent_timeout_s <n> exceeds 900`). The bare `rounds host child start <slot>` (no `--job`,
  deployed form) writes no job evidence and is never called from aiswarm; `--job` and `--attempt` come together
  (one without the other is 64).
- **Host reply.** On a failed start the port's `--json` reply has `exit` 3 or 1 and
  `data.start: {settled_state: str|null, reason: str|null, cleanup: str, done: str, waited_s: int}`, taken from the
  deployed `_end_failed_start` and `_raise_failed_start` (`vgpu_rounds.py:1021–1131`): `settled_state` is the state
  after cleanup (`"shut off"`, `"running"`, `"idle"`, `"paused"` or null when unreadable), `reason` the
  `virsh domstate --reason` text, `done` the cleanup sentence (for people; never parsed). `cleanup` is a
  structured value the port sets from the branch it took:

| `_end_failed_start` branch (`vgpu_rounds.py`) | `cleanup` |
|---|---|
| state still running or idle (`:1032`, "TPM unit kept for it") | `kept-running` |
| shut off, TPM unit stopped (`:1056`, `done` "TPM unit stopped") | `tpm-stopped` |
| paused with an expected reason or another `<state> (…)`, destroyed, confirmed shut off, TPM unit stopped (`:1055–1056`) | `destroyed` |
| state unreadable (`:1030`); paused with an unreadable or unexpected reason (`:1039–1043`); state changed between reads (`:1044–1046`); not shut off after destroy (`:1052–1054`) — every "left as they are" / "left as it is" return | `left` |
| exception during cleanup (`:1058–1059`) | `failed` |

  A failure before `virsh start` returned and before any cleanup (for example `_start_tpm`'s "did not create its
  socket") replies exit 1 with `data.start` null. A failure of `virsh start` or of the TPM check inside `_cold_start`
  (`:1074–1083`) runs `_end_failed_start` (`except BaseException`, `:1080–1083`), so it replies exit 1 with
  `data.start` filled from that call and is classified by its `cleanup` like any other row (v7.4 r3, review PT-01-24
  S4). Only `_start_tpm`'s own failure, before the `try`, has `data.start` null.
- **Classification (aiswarm side, per attempt),** keyed on `(exit, cleanup, reason)`; `settled_state` is recorded
  but never decides a row:

| Host outcome | Attempt class | Action |
|---|---|---|
| exit 0 (agent answered) | `ready` | done |
| exit 3 (`cleanup` `tpm-stopped`, `reason` `shut off (shutdown)`) | `boot-retry` | capture, retry |
| exit 1, `cleanup` `tpm-stopped`, `reason` `shut off (crashed)` | `boot-retry` | capture, retry |
| exit 1, `cleanup` `kept-running` (agent timeout; domain and TPM unit left running) | `first-boot-failed` | capture with screenshot, `rounds host child stop <slot> --hard`, retry |
| exit 1, `cleanup` `tpm-stopped`, `reason` `shut off (destroyed)` | foreign change | no retry; quarantine `foreign-change` (8.8), exit 5 |
| exit 1, `cleanup` `tpm-stopped`, any other reason (`failed`, `unknown`, `migrated`, `saved`, `from snapshot`) | host failure | no retry; infra event `host-command-failed`, exit 4; slot `needs-reset` |
| exit 1, `cleanup` `destroyed` (reason `paused (I/O error)`, `paused (crashed)`, `paused (unknown)`, or another `<state> (…)` such as `crashed (…)`) | host failure | no retry; infra event `host-command-failed`, exit 4; the domain is off and its TPM unit stopped; slot `needs-reset` |
| exit 1, `cleanup` `left` or `failed`, whatever `settled_state` says | uncertain guest | no retry; quarantine `uncertain-guest`, exit 5 |
| exit 1, `data.start` null | host failure | no retry; then as the timeout row's status check; infra `host-command-failed`, exit 4 unless that check quarantines |
| exit 2, `data.admission` non-null (Edi capacity, 8.6; v7.4 r3, review PT-01-24 A3) | not an attempt | no evidence, no attempt counted: `boot.json` is rewritten without the entry and the attempt number is reused; the job keeps its slot lease and waits in place (16.11 D3): `last_reason` `edi`, retried after 30 s or when a job ends, within the job's deadline, cancellation checked at each retry; one `admission-wait` infra event with `step` `child-start#<a>` (`<a>` the reused attempt number; v7.4 r5, review PT-01-26 S3, as 16.11 D3) when it starts |
| exit 2, any other refusal (`data.admission` null) | refusal | no retry; the job ends `infra` (4) with `host-command-failed` (a refusal mid-job is a broken precondition) |
| exit 64 | — | `internal` (70): aiswarm sent a malformed argv (10.1) |
| step timeout or SSH failure | `timeout` / `host-command-failed` | no retry: close the SSH session (host cancellation, 10.1), then `rounds host child status <slot>`: `shut off` → slot `needs-reset`; `running`/`idle` → `rounds host child stop <slot> --hard`, then `needs-reset`; any other state, an unreadable state or a failed stop → quarantine `uncertain-guest`, exit 5; otherwise the job ends `infra` (4) |

  `first-boot-failed` is the kind for a running-domain timeout on **any** attempt (the name keeps #221's wording);
  the `crashed` row is retried because the domain is off and its TPM unit stopped, the same end state as exit 3.
  Immediately before the readiness-timeout hard stop, run the 8.8 Xid check after the existing evidence capture
  sequence, and on a new Xid quarantine the slot without issuing the hard stop or retrying.
  Before every retry the 8.8 Xid check runs; an Xid since the attempt started quarantines instead of retrying. After
  attempt 3 fails with a retried class, the job ends `infra` (4), as 4.11 says.
- **Evidence naming.** Host side (only with `--job`; the first write appends the `evidence` ledger lines of 10.1
  "Job IDs"): `/mnt/vgpu/evidence/jobs/<job-id>/<slot>/start-<a>/` with `domstate.txt` (the reason line),
  `qemu-tail.txt` (the deployed `qemu_log_tail`) and, for `cleanup` `kept-running` only, a screenshot written
  before the reply by `virsh screenshot <dom> <path>` (30 s). `virsh screenshot` writes the format libvirt and QEMU
  choose and prints its MIME type; the host names the file `screenshot.ppm` for `image/x-portable-pixmap`,
  `screenshot.png` for `image/png`, else `screenshot.bin`, and records the printed type in `detail.screenshot_mime`.
  A failed screenshot is recorded in `detail`, never retried. aiswarm pulls them to
  `tmp/runs/<job>/evidence/host/start-<a>/` (same names; `evidence` kinds `log`, `log`, `screenshot`). The infra
  event of the attempt has `evidence` = the screenshot when present, else `evidence/host/start-<a>/qemu-tail.txt`;
  its `detail` is `{attempt: int, class: str, settled_state, reason, cleanup, waited_s, screenshot_mime: str|null,
  files: [path, ...]}` listing every file of that attempt. One event per failed attempt, the last one included.
- **Durable attempt state.** Before each attempt the job rewrites `tmp/jobs/<job>/boot.json` atomically (8.1):
  `{schema:"rounds.boot/1", slot, attempts:[{attempt, step, started_utc, class: str|null, finished_utc: str|null}]}`
  with the new entry's `class` null, and again with the class after it. The `child` result's `attempts` is the
  length of that list. A killed job is never resumed (8.3); the `host-step` hook (8.3 f, PT-18) reads `boot.json`:
  when the last entry has `class` null, it runs `rounds host child status <slot>` and, if the domain is not
  `shut off`, `rounds host child stop <slot> --hard`; an unreadable state or a failed stop returns quarantine
  `uncertain-guest`. Then `slot-lease` makes the slot `needs-reset` as before. The next job starts at attempt 1.
- **Tests (PT-27, offline, fake host replies built from the deployed source's reply shapes; recorded replies from
  PT-18 replace them when they exist).** One test per classification row and per `cleanup` value; a kill after
  `boot.json` names attempt 2 and before its class, followed by recovery, gives one `hard stop` call and a
  `needs-reset` slot; a step timeout with the domain `running` gives one hard stop and `needs-reset`. Mutants:
  retrying `destroyed` (caught: no quarantine); `first-boot-failed` without the hard stop (caught: the next attempt's
  start is refused by the fake host); `cleanup` `left` with `settled_state` `shut off` treated as off (caught: no
  `uncertain-guest` quarantine); a step limit equal to `agent_timeout_s` (caught: the fake host's agent-timeout
  reply arrives after the step timeout); a fake host that refuses once with `data.admission` and then starts gives
  `attempts` 1 and one `admission-wait` event (v7.4 r3, A3; mutant: the capacity refusal ends the job `infra`, caught).
  PT-18 tests: `--job` refused (2) for a malformed ID; `--attempt 4` exits 64; the `evidence` ledger
  lines written once for two attempts of one job; `cleanup` for each branch of the table above.

### 16.3 `gc` concurrency, the board reader and the r11 gap (PT-33-2; review PT-01-21 N2, N5 (a); review PT-01-22)

- **Monotonic boundary (N2).** A card's boundary is the **largest** `boundary` field of its `card-done` lines (not the
  latest line's). `gc --apply` appends a new `card-done` line only when the `seq` it noted before its board read is
  above that largest boundary and the card holds at least one entry above it. Test: two `gc --apply` runs whose board
  reads overlap append at most one line each and the effective boundary never decreases. Mutant: the latest line's
  boundary (caught when the lower line is appended second).
- **Artifacts against reuse (N5 (a)).** Every job records, at creation under `scheduler` (3.3), the artifact keys
  its request names in `job.json` field `artifact_keys: [key]` (3.3 creation step 4; a build: its key; `--compare`,
  `default-unchanged`: also the base key; a run: the artifact of 4.9 step 3 (step 2 before v7.4 r3); a job naming no artifact: `[]`). A writer
  records `[]` only when it knows that the job names no artifact. A job whose creation path has not resolved its keys
  writes no `artifact_keys` field: unknown (16.10 D1), so it holds every artifact while its job directory exists.
  Until 4.9 step 3 is wired, this covers every job created from the queue (`Scheduler::create_admitted`; PT-15-11 makes the change, 16.9 r10). The
  card that wires the step passes the resolved key and removes this exception (v7.4 r10, PT-01-32 Q3). The writer
  is PT-15's `JobRecord` (`job.rs`), filled by PT-09 for build jobs and by PT-22 for run jobs. An open job (4.14 item 2) holds those artifacts. `gc --apply`,
  under `scheduler`, removes an artifact only after reading every `tmp/jobs/*/job.json` `artifact_keys` again and
  only while it holds `artifact-<key>` taken `LOCK_NB` (allowed under `scheduler`: a `LOCK_NB` lock never waits,
  8.2); held means a live build of that key, and the artifact is kept in this pass. A cache-hit reuse takes no
  `artifact-<key>` (8.2); it is protected by its job's `artifact_keys` alone. It holds
  `artifact-<key>` from its `removing` line to its `removed` line. Test: a stub build holding `artifact-<key>` keeps
  its artifact; a job created with that key keeps it. Mutant: no `LOCK_NB` test (caught by the first).
- **Mirror `main` during planning.** Before taking `scheduler`, `gc --apply` reads the mirror's `main` commit and tree
  (`git rev-parse`, under no lock). Under `scheduler` it reads `main` again by file only (the loose
  `refs/heads/main`, else its `packed-refs` line; no git process). If the commit differs, the plan removes no
  artifact and no `build` result in this pass and continues with the rest. It reports this as the line
  `skip artifacts and build results: main-moved <commit-before> <commit-after>` (dry run and `--apply`) and, with
  `--json`, as the top-level field `main_moved: {before, after} | null` of `gc`'s output document (null when main did
  not move). Main moves only
  under `mirror` (4.8 step 4), so a later move during the removals cannot affect D7-E1: the new main's artifacts
  belong to the merging card, which is not Done.
- **The r11 gap: refs and toolchains decided outside `scheduler`.** A job is created under `scheduler`; the r11
  re-reads ran under `mirror` or `toolchain` only, so a job created between the re-read and the removal could lose
  its tree or toolchain. v7.4 closes both:
  - **WIP refs.** `gc --apply` takes `scheduler` (30 s), then `mirror` with `LOCK_NB`; if `mirror` is held, it
    releases `scheduler`, waits 1 s and tries again, for at most 300 s (then no ref is removed in this pass). Holding
    both, it reads `tmp/jobs/`, `state/queue/` and `state/gate/` again, appends the `removing` lines and deletes the
    refs in one `git update-ref --stdin` transaction (timeout 30 s; this is the one git command allowed under
    `scheduler`, 8.2), appends `removed`, releases `scheduler` and, **still holding `mirror`**, runs the mirror prune
    (`git gc --prune=now`); it releases `mirror` only after the prune, and before the toolchain phase takes
    `scheduler` again (v7.4 r3, nit 5: `scheduler` precedes `mirror` in 8.2, so `gc` never waits for `scheduler`
    while holding `mirror`). Holding `mirror` from the `update-ref` to the
    end of the prune is what closes the gap: a `tree-check` (below) that ran between the deletion and the prune
    would pass, and the prune would then remove the tree under the job. A job that resolved its tree (4.0) before
    `gc` took `mirror` and was created after the deletion finds the tree missing at its first mirror read: every job
    whose request names a tree (resolved as 4.0; `child`, `base` and `self` jobs name none) runs as its first step `tree-check`, `git cat-file -e <tree>^{tree}` under `mirror`; a missing tree ends the job
    `infra` (4) with the new infra event `tree-removed` (`detail: {tree}`), never a partial build.
    A job whose `inputs.base_tree` is non-null (`--compare`, a gate's `default-unchanged`) checks it in the same step
    and `mirror` hold, after `inputs.tree`; `detail.tree` names the first missing tree (v7.4 r7, PT-15-9 question:
    a base tree can be a removable WIP ref too, and the check is the same one `cat-file`). A missing mirror directory
    counts as a missing tree. `detail` has no other field (v7.4 r10, PT-01-32: PT-33-4's `mirror_missing` is dropped
    with its duplicate check). The `gc --apply` re-read under `mirror` counts a job's `base_tree` as a tree it names,
    and so does the plan for a kept run (4.14 item 6, v7.4 r10). The re-read does not read kept runs (`tmp/runs/`):
    kept runs are read by the plan only (review PT-01-33 S1). A job created after the plan and ended before the
    re-read is therefore not counted for a ref that the plan chose to remove, for its `inputs.tree` as for its
    `base_tree`. A later re-run of that result ends `infra` with `tree-removed`, never with a wrong result. The window
    is the time between the plan and the re-read, and the result itself stays readable.
  - **Toolchains.** `gc --apply` takes `scheduler`, then `toolchain` `LOCK_NB` (held: no toolchain removed in this
    pass). Holding both, it reads `tmp/jobs/` again (4.14 item 8), and for each toolchain to remove appends
    `removing` and renames `tmp/toolchain/<digest>/` to `tmp/toolchain/.removing-<digest>/` (one `rename`). It then
    releases `scheduler`, removes the renamed directories under `toolchain`, appends `removed`, and releases
    `toolchain`. `tmp/toolchain/.removing-<digest>/` is not a ledgered path of its own: it is the fixed sibling of
    the ledgered `tmp/toolchain/<digest>/`, named by the same `removing` line (4.14 "only paths named in the
    ledger" counts it as that entry's path). `toolchain verify`, the import and every enumeration of
    `tmp/toolchain/` ignore names starting with `.removing-`. Recovery rule (a) for a toolchain `removing` line
    removes `.removing-<digest>/` when it exists, else `<digest>/`. A job created after the rename that names the digest sees it `absent` (4.4, 4.5).
  - Tests: a job created between the re-read and the deletion (stub `scheduler` waiter) keeps its ref and its
    toolchain; a job created after the deletion ends `infra` with `tree-removed`. Mutants: the r11 order (re-read
    under `mirror` only; caught by the first test); no `tree-check` (caught by the second).
- **Removals and mounts (v7.4 r10, review PT-33-4 caveat, N4, N5).** Every removal under `tmp/` checks its target
  twice: before its `removing` line, and again immediately before deleting. This covers `gc` removals, recovery rule
  (a), job end step 5, `work drop`, the cleanup of a partial, and a toolchain's `.removing-<digest>/`. The check walks
  the target without following symlinks. It refuses the removal if any entry's `st_dev` differs from `tmp/`'s, if
  `/proc/self/mountinfo` lists a mount point at or under the target, or if it lists one strictly between `tmp/` and
  the target. The last case means a `tmp/runs` mounted on its own disk makes every run removal refuse. An unreadable
  `/proc/self/mountinfo` also refuses. A refusal before the `removing` line journals nothing for that path: `gc` exits
  4, and job end step 5 is `internal` (70) with `tmp/jobs/<job>/` kept. When recovery (or `recover --retry`) ends a
  dead job whose end-step-5 check refuses before the `removing` line, that job is left `internal`, listed in
  `status.attention`, and the pass continues (4.16); the next pass meets the same job again and does not fail on it
  (review PT-01-33 nit 5). When recovery meets such a mount on a
  journaled `removing` line, it deletes nothing, and the `scheduler` open fails until the mount is gone. The deletion
  itself is not re-checked per directory. The design assumes that no process mounts into `tmp/` from the host
  namespace while a removal runs; the tool's own sandboxes mount only in private namespaces. A mount that appears
  inside that window is outside the contract. A card that mounts into `tmp/` from the host namespace must first
  replace the deletion with a walk that compares each directory's mount ID (a `sys_unix.rs` change; owner decision).
- **Board reader interface.** `rounds-core::board`:

```rust
pub trait Board {
    fn card_column(&self, card: u32) -> Result<CardRead, BoardError>;
}
pub struct CardRead { pub card: u32, pub column: String, pub read_utc: String }
pub enum BoardError { Exit { code: i32, stderr: String }, Timeout, Unparsable { detail: String } }
```

  The production reader `T3KbBoard` runs `<t3kb> kb_get_card card=<n> thread_id=<thread_id> cwd=<cwd>` (no `board=`, v7.4 r3, 16.10 D2)
  from 5.1 `[board]` with a 60 s timeout, no stdin, and parses stdout as one JSON object: `column` is the string at
  JSON pointer `/column`, else `/card/column`; the card number at `/number`, else `/card/number`, must equal `n`.
  Anything else is `Unparsable`. `read_utc` is the time the reply was read. Every `BoardError` is the 4.14 board
  failure (exit 4, `board_error: {card, kind, detail}`). The CLI's offline stub is replaced by `T3KbBoard`; tests
  use a replay `Board` built from PT-34's recorded `kb_get_card` fixtures (9.8 "Board"). Until those fixtures
  exist, PT-33's tests use its in-memory fake.
- **`--verify-repro` side B log (N5 (b)).** `evidence/build/verify-<profile>-b.log` (7.1); side A's log stays
  `evidence/build/build.log`.

### 16.4 Gate contract gaps from the PT-12-3 review (items a–f) and PT-12-4 (f, g)

- **(a) Host-test build view.** The host C toolchain and the programs that host tests start are **pinned in the
  driver toolchain** (one verified unit, as PT-12-1 decided; a separate "host" set would need a second
  verification status and skip reason). PT-07 adds, as directory roots: `/usr/libexec/gcc/x86_64-linux-gnu/16/`,
  `/usr/lib/gcc/x86_64-linux-gnu/16/`, `/usr/include/` (replacing the two Vulkan header roots) and
  `/usr/lib/linux/`; as single `system` files under `/usr/lib/x86_64-linux-gnu/`: `crt1.o`, `crti.o`, `crtn.o`,
  `Scrt1.o`, `libc_nonshared.a`, `libc.so`, `libm.so`, `libmvec.so`, `libpthread.a`, `liblsan.so.0`,
  `libasan.so.8`, `libubsan.so.1`; as programs: `git` (with root `/usr/lib/git-core/`), `flock`, `df`, `du`, `nice`,
  `find`, `head`, `ls`, `chmod`, `stat`, `uniq` (the drop-one evidence in
  `tmp/runs/REVIEW-PT/PT-12-3/r1-20261204T0620Z/logs`). Every driver build view gains `--size 1073741824 --tmpfs
  /tmp` (a private 1 GiB `/tmp`; glibc `tmpfile()` ignores `TMPDIR`); the 4.4 sentence "`/tmp` is not needed" is
  withdrawn. The tmpfs is memory: its use counts toward the job's 8.6 memory budget. **Completeness proof step
  (PT-07):** run `make -C windrivers2 test test-c` and the 6.4 `offline-goals`
  goals in the view, not only `make -nB`; each must exit 0 on the proof tree. 6.4 step 4's "`cc` and `gcc` … need no
  addition" is corrected by this list. `mkfifo` and `kill` are **not** pinned: PT-07 changes `cli.rs` to
  `/usr/bin/mkfifo` and `/usr/bin/kill` (tool suites run without a view, 8.5).
- **(b) GL goals need a display.** The gate gives every `offline-goals` goal whose name starts with `test-gl-` a
  private X server inside the view: the goal runs as `osvgpu-xrun -- make -C windrivers2 <goal>`, a new multicall of
  the `rounds` binary (link in `<scratch>/bin`, like `osvgpu-gen`). `osvgpu-xrun` starts the toolchain's `Xvfb :99
  -nolisten tcp -nolisten unix -noreset` (abstract socket only, which the view's private network namespace makes
  per job), waits up to 10 s for it to accept a connection on `@/tmp/.X11-unix/X99` (else exit 125, goal
  `cannot-run`), runs the argv with `DISPLAY=:99`, then sends `SIGTERM` to Xvfb, waits 5 s, sends `SIGKILL`, and
  exits with the argv's status (a signal death as 128 + n, which `offline-goals` reads as `fail`). Xvfb is in the
  step's process group. PT-07 pins `Xvfb`, `xkbcomp` and the root `/usr/share/X11/xkb/`, plus whatever else the
  in-view proof of (a) shows the three GL goals need. Goals without the prefix get no display.
- **(c) `vulkan-raster-state-replay`.** Like step 4 of `offline-goals`, the suite copies the same four
  `OSVGPU_COMPILER_DLLS` from the same four source paths as step 4 (`osvgpu-shader-compiler.dll`, for example, is at
  `<tc>/shader-compiler/build/mesa-nak-windows/src/nouveau/compiler/`) into `<scratch>/vulkan-fixture-compiler/` and passes
  `VULKAN_FIXTURE_COMPILER_DIR=<scratch>/vulkan-fixture-compiler` and the 8.5 kit variables. A missing source DLL is
  `cannot-run`.
- **(d) `umd-sweep` and `d3dcompiler/`.** PT-07 pins it: 4.4 "Required content" already requires
  `d3dcompiler/d3dcompiler_47.dll` (v7.3). Until PT-07's patch and the re-import, `cannot-run` is the contracted
  outcome. (a), (b) and (d) change the toolchain digest together: one re-import after PT-07's patch (4.4 sequencing
  rule).
- **(e)** is 16.5's mapping row "build failure on either side".
- **(f) Wine stop as a free function (PT-15; review PT-01-23 S1, PT-12-4).** No new types. PT-15's Wine module
  (`rounds-core/src/job/wine.rs`) exports, re-exported as `rounds_core::job::stop_job_wine`:

  ```rust
  pub fn stop_job_wine(state: &State, job_id: &str, digest: &str) -> io::Result<WineStop>;
  ```

  It derives the job's paths (`JobPaths::new(state, job_id)`, which refuses a malformed job ID) and calls main's
  existing `stop_wine(state, &paths, digest, job_id, journal)` (`job/wine.rs:137`, which stays `pub(super)`) with the
  live job's journal `tmp/jobs/<job-id>/steps.jsonl`. `Job::stop_wine(&mut self)` calls `stop_job_wine` with the
  job's own ID and `inputs.toolchain`; the gate's child suite worker calls it after each Wine suite and goal and
  returns the `WineStop` to the parent. A stop **failed** when `WineStop.cause` is `Some` (`toolchain-unverified`,
  `kill-timeout`, `server-alive` or `scan-error`); an `Err` is an operational I/O error (for example an invalid
  digest or a `State::path` refusal) and is reported as such, never as a stop outcome. The parent maps both as 6.4
  says (`infra`). The job-end path (3.3 step 3), recovery and `recover --retry` keep calling the internal function
  with their own journal (the job's current journal, 3.3); the keep-job handling stays in the job-end path.
- **(g) Capture validators.** The D3D11 float readback and Tutorial07
  paired-frame judges live in rounds-core collectors. They take probe evidence
  as input. Offline collector tests replay fixture cases independently of
  native qualification.

### 16.5 The `default-unchanged` hook (PT-10-2; PT-12 dispatcher)

```rust
pub fn default_unchanged(job: &mut Job, build: &BuildConfig, base_tree: TreeId, tree: TreeId,
                         declared_gated: bool) -> Result<DefaultUnchangedOutcome, HookError>;
pub enum DefaultUnchangedOutcome {
    Compared(DefaultUnchanged),                    // the 6.1 gate block, `accepted` already set
    BuildFailed { side: Side, log: PathBuf },      // Side = Base | Candidate
    MissingDefault { side: Side },
}
pub enum HookError { Unavailable, WineStop(WineStop), Io(std::io::Error) }   // WineStop: `cause` is Some
```

The hook takes `&mut Job` (steps, evidence, Wine stop) and the verified `BuildConfig` explicitly; PT-12 passes the
job's `BuildConfig` and `declared_gated` from `change.toml`. The dispatcher maps:

| Return | Suite status | Gate |
|---|---|---|
| `Compared` with `accepted: true` | `pass` | continues |
| `Compared` with `accepted: false` (rejected verdict) | `fail` | continues |
| `BuildFailed` (build failure on either side) | `fail`; the suite log is that side's build log | continues |
| `MissingDefault` | `fail` | continues |
| `Err(Unavailable)` (placeholder only) | `skipped-missing`, `compare-unavailable` | continues |
| `Err(WineStop(_))` (a stop whose `cause` is set; an `Err` from `stop_job_wine` is `Io`) | `infra` | ends `infra` (4), as after a failed Wine suite stop |
| `Err(Io)` (operational I/O: evidence write, scratch, mirror read) | `infra` | ends `infra` (4) |

6.1's suite `status` gains the value `infra` (it was already used by 6.4's failed Wine stop): `"pass|fail|
skipped-missing|timeout|infra"`; an `infra` suite fails the gate, and the gate's status is `infra`.

### 16.6 Binding details (PT-11-1)

- **Unavailable values.** Within `binaries[]`, `guest_path` is null when the file is not on the guest, `sha256`
  null when it could not be read; `expected_sha256` is never null (artifact manifest); `match` is false in both
  cases. `driver_store_path` is null when no device-reported path identifies the package directory; that alone does
  not make the run invalid. No new field: the failing entries are the `match: false` ones.
- **Which files are bound.** The artifact's `sys` file, plus the files named by the values `UserModeDriverName`
  (each distinct `REG_MULTI_SZ` element), `UserModeDriverNameWoW` and `VulkanDriverName` in the sections that the
  install section's `AddReg=` directives name (value names compared case-insensitively; `%13%\` is the package
  directory), plus, for `VulkanDriverName`, the DLL named by that JSON manifest's `ICD.library_path` (a relative path
  is resolved against the manifest's directory, as the Vulkan loader does; today `osvgpu-vulkan-x64.json` names
  `.\osvgpu-vulkan-icd.dll`). Today's `osvgpu-wddm.inf` gives `osvgpu-wddm-umd.dll`, `osvgpu-vulkan-x64.json` and
  `osvgpu-vulkan-icd.dll` (L66, L68); its `UserModeDriverNameWoW` (L73) is in `[OsVgpu.ObsoleteSoftware]`, which no
  `AddReg=` names, so it is not bound. An INF the artifact does not install (for example `osvgpu-wgl.inf`, whose
  `OpenGLDriverName` belongs to the `wgl-extension-package`) is not read. Each bound file must be among
  `driver_files`' paths with a matching digest, plus the runner (`hello.runner_sha256`). Other package DLLs (PT-09
  role `umd`) are not bound; loaded-dependency inventory is not in v7.4 (no new runner op).
- **Wrong tree.** A request whose artifact key's tree differs from the resolved tree is refused (2) before a job
  exists, as PT-11-1 implements; `invalid` (3) applies only when the binding, after the run, shows a different tree.
- **Recovery before binding.** The run job writes `tmp/jobs/<job>/binding.json` (atomic, 8.1) as soon as step 8
  computes it. Recovery copies it into the result. A run recovered without `binding.json` ends `infra` with
  `tool-recovered`, `binding` null, every test `not-run`: the 6.3 writer rule allows a null binding exactly for
  status `infra` or `quarantined` with no test run. `result post` posts such a result (it carries no verdict).
- **Ancestry.** `result show <job> [--candidate <commit>]` and `result diff <job-a> <job-b> [--candidate <commit>]`
  compute `tree_is_ancestor_of_candidate` against `--candidate` or, by default, the mirror's `main` at the time of
  the command. It is computed only when the result's `binding` is non-null; a null-binding result (6.1 check 2)
  carries no binding block, so nothing is computed and no warning is printed (v7.4 r10, review PT-01-31 nit 3,
  replacing r9's "null when the result has no tree": `inputs.tree` is required). v7.4 r9 (PT-34-4 review F4): ancestry is defined between commits
  (`git merge-base --is-ancestor <inputs.commit> <candidate>` in the mirror), so `--candidate` is not resolved as
  4.0. It accepts only a 40-hex ID, `main` or a queue ref, read in the mirror; `.`, a work-clone path or any other
  form is a usage error (64), so a display command never writes a tree or pushes a WIP ref. A 40-hex ID that is not
  a commit in the mirror (a tree ID, a missing object) is a failed read: null plus `warning: ancestry unavailable:
  <reason>`, exit unchanged (16.10 D3). A result whose `inputs.commit` is null (a work-clone tree) gives null plus
  `warning: ancestry unavailable: result has no commit`, exit unchanged; this warning, like the others, applies only
  when `binding` is non-null. To compare against work in progress, submit it and name its queue ref.
  - **Meaning (v7.4 r10, review PT-01-31 S1).** The value says whether this exact tested commit is in the
    candidate's history (equal counts as an ancestor), not whether its change is. `rounds merge` rebases a queue
    commit (4.8 step 1) and commits anew with parent `main` and a generated message (4.8 step 3), even when the
    rebase changes nothing, so a result whose `inputs.commit` is a queue-ref commit shows `false` against `main`,
    before and after its merge. Only results of commits on `main`'s own history show `true` there. The link from a
    merged change to its runs is the queue-ref record (`native_jobs`, `merge_job`, 3.2) and the merge commit message
    (4.8 step 3), not this field. Against `--candidate <its queue ref>` the value is `true` while that ref exists in
    the mirror; once it is gone, the candidate is a failed read (null plus the warning, 16.10 D3) (review PT-01-33
    nit 1). No tree
    comparison or patch-ID mapping is defined: it would need fields that v7.4 does not have.
  - **`diff` (v7.4 r10, review PT-01-31 S2).** `result diff` resolves the candidate once. It first compares the two
    stored binding blocks, ignoring the stored `tree_is_ancestor_of_candidate` of each, and prints `binding: null`
    when they are equal (4.13), with nothing computed and no warning. Otherwise it computes the value for both
    sides against that one candidate, each from its own result's `inputs.commit`, and writes it into `binding.a`
    and `binding.b`. Each side whose value is null prints its own warning line, a's before b's. A side whose binding
    is null keeps null in the `{a, b}` pair and gets no value and no warning.

### 16.7 Recorder (PT-18-6, review Q1, Q2 and the 9.8 N4 ruling)

- **Refusal exit.** A wrapper `W` that refuses before running its real command (log not writable, payload save
  failure, bad recorder environment) prints `rounds recorder: refused: <reason>` and exits 125; when the real
  command is not found in `ROUNDS_RECORD_REAL_PATH` it exits 127 (`rounds recorder: not found: <name>`). It writes no
  fixture line. Any exit collides with some real command's status, so the session stops on the `rounds recorder:`
  stderr line, not on the number; 125 and 127 follow `env(1)`. Reaper start failure stays 70.
- **`scan_failed`.** The `cancelled` object gains `scan_failed: bool`: true when the final scan of the `SIGKILL`
  phase failed, so `survivors` holds the last known carriers rather than a verified result. Lines written before
  v7.4 read it as false. A line with `scan_failed: true` stops the session like non-empty `survivors`.
- **N4: the `SIGKILL` phase lasts its full 10 s** (one way, as the first phase). It sends `SIGKILL` to the groups of
  every scan's carriers and never ends early on an empty scan; `survivors` comes from the scan at the deadline
  (retried every 100 ms for at most 1 s if it fails, then `scan_failed: true`). Why: `R` is detached from the caller,
  so the extra seconds cost the caller nothing, and an early end is the only place left where an empty or unreadable
  environ (a carrier mid-`execve`) could be read as "gone", which 9.8 step 4 forbids for the first phase. PT-18
  changes `record.rs` (drop the `last_known.is_empty()` break). Test: a carrier first seen 3 s into the `SIGKILL`
  phase is killed. Mutant: the early break. The N4 sentence moves after "rescans for up to 10 s more", which now
  reads "rescans for 10 s more".
- **8.3 b: the Wine-stop scan `S(P)` and the marker scan (review PT-01-23 B5, PT-15-8 review N4).** Revision 1
  ruled on the wrong clause. Two scans read `/proc/<pid>/environ` in 8.3 b:
  - **`S(P)`, the Wine-stop prefix scan** (procedure steps 2, 3 and 5; the stops after each build and gate Wine
    suite; the job-end stop). These run while the job is live, right after a step's group empties, so a client that
    the step started with `setsid wine foo &` can still be inside `execve` with an empty environ. 8.3 b now
    re-reads such an *unknown* process every 100 ms for up to 1 s and judges it by its first non-empty read; one
    still empty after 1 s has an empty environment and is **not** a carrier (not `scan-error`). The same bounded
    re-read applies in recovery's and `recover --retry`'s Wine stop, where it costs nothing (aiswarm had 0
    non-kernel processes with an empty environ, `logs/empty-environ-probe.log` of review PT-01-23).
  - **The `ROUNDS_STEP` marker scan of "Only a `spawning` line"** (recovery) keeps its single initial scan plus
    rescans in its 30 s wait (kill any newly found marker group), without the re-read: recovery runs only after the
    dead job's lock is free, long after any `execve`, and the wait already rescans.
  - **The recorder reaper's `SIGKILL` phase** keeps the full 10 s window above (9.8); its first phase already never
    treats an empty environ as absent.

### 16.8 Smaller items

- **PT-09-2, relocation (2.1).** An artifact key identifies bytes **within one site root `W`**: the toolchain's
  absolute path `W/tmp/toolchain/<digest>/` is part of the build input (`VULKAN-ICD-ARGV` and
  `compiler-source-manifest.json` embed it), so the same key under another `W`, or a same-digest toolchain at another
  path, may give different package bytes. Comparisons (`--verify-repro`, `--compare`, rule 6) always use the
  canonical toolchain path. This is the coordinator's decision (2026-12-04, review PT-01-23 S4). A fixed toolchain
  mount point inside the build view (which would make keys relocatable) is not adopted now; it remains a possible
  later change, which would change every key and the toolchain view (4.4).
- **PT-07-8 (4.4).** Full import digests are not reproducible: `wine-base/` holds Wine registry `#time=` stamps and
  random GUIDs, so re-importing the same inputs gives a new digest and the "existing `<digest>/` is reused" branch
  never runs in practice. The coordinator publishes one verified import and keeps it (as the shared import
  `194d07dc…`).
- **Qualification collector bindings (PT-21 with PT-19/PT-35/PT-36).** Allow only names with a typed
  binding for their §6.9 entry. The dispatcher supplies inputs from that test's verified manifest,
  §6.3/§16.6 run binding, operation receipts and evidence inventory. Scope each input to job, test
  attempt, child/boot and, for desktop inputs, console session. Check payload size and digest before
  parsing and preserve original bytes (including UTF-16 BOM when present); decode at the collector
  boundary. An input may be shared only by consumers of the same capture. Execute required
  collectors in dependency order after inputs are sealed. Publish typed judgments as
  `evidence/collectors/<name>/<test-name>.json` and list the report and retained input paths in
  the existing result evidence/collector entries. Other collectors remain replay-only until their
  input bindings are defined. Collector outcome contributes to its owning test: verified negative
  verdict or confirmed workload deadline is `fail`; absent/incomplete required acquisition,
  unconfirmed exec or collector error is `infra`; a digest or custody/binding mismatch in
  evidence presented as bound is `invalid`. Preserve the reason, use §6.1 aggregation and §8.8
  quarantine precedence, and never report pass without all required judgments.
- **Firefox launch and strict activity.** PT-19 starts Kernel-Process process/image ETW before
  browser launch and samples the CI Operational bookmark. Before invoking the workload, seal an
  independent root/GPU worker process receipt and a separate mapped module receipt (§9.4.9). Bind
  their digests in the launch journal and activity capture, respectively. After browser exit,
  PT-19's runner finalizes the trace and waits for the ending CI bookmark. Its typed
  `eventlog` CI variants take `{action:"ci-bookmark"}` (return boot/time and channel record ID)
  and `{action:"ci-bookmark",before,capture_end_utc}` (poll once per second for up to 30 s,
  capped by the remaining manifest deadline). Require the same boot, a strictly newer record
  ID, and a record timestamp between capture end and current guest UTC. On expiry the runner
  returns `timeout`; the dispatcher records incomplete acquisition as `infra` and retains
  partial evidence. Replay a stale first read followed by a qualifying record.
  `{action:"ci-export",before,after}` exports the inclusive record-ID range as EVTX on stream 0.
  PT-19 renders the finalized ETL and EVTX via Windows Event Log rendering into the legacy
  one-event-per-line kernel and CI XML in the job output directory for verified §9.4 hash/get.
  Retain the raw files, XML, hashes, counts, loss/cap metadata
  and optional TDH payload with its manifest digest. PT-35's existing `browser_etw` normalizes these
  sealed exports; PT-21 dispatches `firefox_launch_boundary` with native receipt required, then
  `firefox_gpu_activity::collect_strict` from the same capture. Verify the continuous same-boot CI
  bracket, process lifetimes, observed module identities, declared TDH replay when present, and
  positive activity attributed to the bound device's hardware NVIDIA DXGI LUID.
  The expected UMD comes from §16.6. For the compiler, find the exact package member
  `osvgpu-shader-compiler.dll` in the artifact inventory, take its expected digest from that
  member and resolve its installed path under the bound device's DriverStore package directory.
  Independently hash that file with §9.4 `hash` and normalize its path with the same-boot drive
  mapping. Compare the module observation to this path and digest. Use the verified artifact
  catalog's signer as the reference for each installed member's Windows trust check (including
  catalog membership). This is qualification evidence; §16.6's general binding set is unchanged.
  Diagnostic activity, screen pixels and page readback cannot stand in for strict GPU proof.
- **DWM soak.** One test judges one cold boot. The qualification caller (coordinator for #500)
  submits three successive ordinary `rounds run <tree> --tests <manifest> --cold` jobs for the
  same manifest and reads each job's own `result.json` (§7.2). All three must pass. PT-19 reads
  Windows `Win32_OperatingSystem.LastBootUpTime` in UTC, tied to the runner boot ID. At console readiness take the logon sample, run the bounded
  shell exercise inside the test, then take the end sample. An ordinary pre-test `soak:` step
  cannot supply this bracket. Retain ordered shell steps, legacy taskbar response times and DWM
  PID/FILETIME birth/session at logon, each step and end. Scope DWM/application crashes, System
  faults and live kernel reports from boot start through the final sample. Bind end driver
  problem code/version and loaded UMD to the installation. PT-21 projects committed GPU memory
  and engine time for **only** the bound device's observed adapter/LUID to the legacy
  `dwm_soak` judge key; drop all other adapter counters from the judge input. Failed measurement
  or unresolved mapping is `infra`; measured zero on the bound adapter is `fail`.
- **Desktop paint.** Before exec, fsync a `paint` start entry in the existing job `steps.jsonl`
  with the attempt identity, observed display, argv and budgets, approved probe path/digest,
  empty output inventory, absolute deadline and pull retry count zero. The paint-only typed
  exec option takes the expected probe digest and watchdog budget, checks the exact image
  before launch, and returns a lifecycle receipt alongside the usual streams. Its fields supply `ProbeStatus` (launch, child exit, watchdog, worker error and verified
  image identity). Use `task_result = 0` for a completed runner action, `1` for a confirmed
  runner action failure, independent of the child exit. Unconfirmed status is infra and
  cannot authorize cleanup. `ProbeOutput.frames` is the verified `result.frames` bytes;
  `stdout_present` and `stderr_present` come from verified exec streams 1 and 2, including
  verified empty streams. Persist streams as evidence as they arrive, and mark presence only
  once their lengths/digests and terminal response are verified.
  Extend §9.4 `cleanup` with paint-only `{action:"paint-inventory"|"paint-remove",job_id,test}`
  under the same lease and child. Derive only the exact §9.5 test `out` directory. Inventory
  returns `{present,files:[{name,bytes,sha256}]}` for the expected `result.frames` if present;
  it rejects unexpected files and never follows links. Remove only that directory and use inventory again to confirm absence.
  Journal terminal status and inventory before §9.4 `get`. Archive absent, malformed or
  changed responses. On interrupted pull, recheck the same custody and inventory, rehash
  already published objects and restart the unverified file from byte zero once. Fsync the
  incremented retry count before doing so and use the persisted absolute deadline. Recovery
  never launches paint.
  Publish verified evidence and `judge_probe` judgment before journaling cleanup intent
  (attempt and judgment digest). Only remove if the bound judgment allows it. After a lost
  acknowledgement, absence completes the intact intent; an identical untouched inventory may
  be removed once within the same deadline, with that retry journaled before removal. Partial
  removal, missing/torn intent or uncertain custody retains evidence. While a paint start has
  no safe terminal disposition, ordinary §9.5 cleanup must skip the job and slot release must
  withhold it from reset/reassignment through existing kept-job recovery and quarantine
  (§§3.3/8.3/8.8). In §8.3 case 4 step 4, the existing `SlotLeaseRecovery` (`slot-lease`)
  hook reads `steps.jsonl` under the slot lock. If the intent remains unresolved after any
  allowed same-custody readback, quarantine the slot against that job ID and return `HookOutcome.keep = true`
  before finalization. `recover --retry` rechecks a kept paint case 4 through that same hook;
  it never reruns paint. §4.11 release requires a verified terminal disposition in that
  journal or its archived copy.

- **§1 lint table (PT-23-6).** `[workspace.lints.cargo] unused_workspace_dependencies = "deny"` is part of the
  table (on main since PT-23-6). `missing_lints_inheritance` is **not** added: measured on cargo 1.100.0, a
  workspace-level setting does not reach a member that lacks `[lints] workspace = true` (that member gets the
  default `warn`, `logs/lint-probe-missing-inheritance.log` of PT-01-23). Instead, `tool-lint` fails when cargo's
  stderr contains a line `warning: \`<crate>\` (manifest) generated` (the `[lints.cargo]` summary line) or a line
  matching `^warning: .*Cargo\.toml` (older-style manifest warnings such as `unused manifest key`, which print no
  summary line).
- **§9.4.4 provider failure codes.** Already decided in v7.3 revision 3 (two exit classes, `ringlog-failed`);
  unchanged.

### 16.9 v7.4 impact (what code must change; revision 3, and revisions 4 and 5 in the rows marked **r4** and **r5**)

| Card | Change |
|---|---|
| PT-07 | Pin 16.4 (a) roots, files and programs, `Xvfb`/`xkbcomp`/xkb root (b), private `/tmp` in `view_args`; in-view completeness step; `cli.rs` absolute `mkfifo`/`kill`; land `d3dcompiler/` (d) before the one re-import; `.removing-*` ignored by `toolchain verify` and import enumeration (16.3). |
| PT-09 | Fill `job.json.artifact_keys` for build jobs; side B log `verify-<profile>-b.log`; no change for relocation (key within one `W`). |
| PT-10 | Hook signature, `DefaultUnchangedOutcome`, `HookError::WineStop(WineStop)` (16.5). |
| PT-11 | Null rules, bound-file set from `AddReg=` sections plus `ICD.library_path`, `binding.json`, `--candidate` (16.6). |
| PT-12 | Dispatcher table 16.5 incl. suite `infra`; `osvgpu-xrun` for `test-gl-*`; vulkan replay staging from step 4's source paths; the worker calls `job::stop_job_wine` and checks `WineStop.cause`; the four capture validators excluded from `python-tests` (16.4 g). |
| PT-15 | Export `stop_job_wine(state, job_id, digest)` and route `Job::stop_wine` through it (16.4 f; as in PT-12-4); `JobRecord.artifact_keys` written at creation step 4 (3.3, 16.3); `S(P)` bounded re-read of empty environments, PF_KTHREAD skip, its test and mutant (8.3 b); `tree-check` first step for jobs naming a tree and infra event `tree-removed`; recovery rule (a) `.removing-<digest>/`. |
| PT-18 | Recorder exits 125/127, `scan_failed`, full-window `SIGKILL` phase, 9.8 step 4 deadline-scan wording; `host-step` hook reads `boot.json`; host `child start --job --attempt` with `data.start.cleanup`, the `agent_timeout_s` > 900 refusal, `start-<a>/` evidence and screenshot MIME naming; `slot define --slot --job` with the mdev refusal; `evidence` ledger lines on first write (10.1 "Job IDs"); `put` to `inputs/runner/<tool-id>/` and ledger kind `input`; `base list`; `base build --recipe-json --runner-sha256`. r3: host exit 64 for malformed argv incl. `--attempt` outside `1..3`; capacity refusal `data.admission` (exit 2) and `data.admission` on success (10.1); `base build` refuses when any slot domain is not shut off and keeps `ledger.lock` for the whole build (16.1); empty `inputs/…` and `evidence/jobs/` directories removed under `ledger.lock` (3.4, 16.1). |
| PT-21 | Writes `binding.json`; recovered run without it is `infra`; bound-file set from the INF (16.6); originally replay-only; the #478/#481 addendum defines the qualification bindings (6.9, 16.8). Other capture validators apply only where a manifest wires them (16.4 g). |
| PT-22 | Scheduler records `artifact_keys` at creation for run jobs (superseded until 4.9 step 3 is wired: a queue-created job writes no `artifact_keys`, 16.3 and the r10 PT-15 row; v7.4 r10, review PT-01-33 nit 6). r3 (16.11): lease at admission in one `scheduler` decision (run, child, slot define, `base` with all four slots); `queue_seq` and `host.json` `queue_seq_next`; strict head of line with the pinned-slot exception; one CPU sample per pass outside `scheduler`; shared `recent-admissions.json`; custody read in every lease decision; per-item malformed state in `status.attention`; slot states after a job; `queue_position`; `rounds.queue/1` element shapes and text form; cancellation audit line `cancelled` plus `tmp/jobs/<job>/cancel` marker; connection threads separate from dispatch; the A1 test (run job not admitted during a base build). |
| PT-27 | r3: capacity-refusal row (not an attempt, wait in place, `admission-wait` step `child-start`), host 64 → `internal`, `virsh start`/TPM-check failure classified by `cleanup` (16.2). 16.2 classification keyed on `(exit, cleanup, reason)`, 1,080 s step limit, timeout row with session close, status check and hard stop, evidence names, `boot.json`, tests and mutants. |
| PT-29 | r3: all four slots leased and shut off for `base build`; `balloon-locate` miss rule with `guest-ping`; aiswarm `base` block (nullable `base_id`/`components`, `gate.result` `fail` with `mismatches`, exit-1 mapping); argv quotes not part of elements (16.1). 16.1 recipe parser (`absent`, inherited pins), canonical JSON, parent rule, runner staging and the QGA build sequence (step table, failure statuses), base gate through the c00 runner channel, `base.json` incl. `gate`, `base list`, `slot define`, tests and mutants. |
| PT-33 | r3: `T3KbBoard` without `board=`, board kind/id check (16.10 D2); `mirror` released before the toolchain phase takes `scheduler` (16.3). 16.3: largest boundary, artifact `LOCK_NB` + `artifact_keys`, `main-moved` line and `main_moved` field, ref phase under `scheduler`+`mirror` with `mirror` held through the prune, toolchain rename, `T3KbBoard`; host `gc --apply` removes unreferenced `input/runner/*` entries (16.1). |
| PT-34 | `result show/diff --candidate`; post of `infra` run results with null binding. r3 (16.10): strict readers; board argv without `board=`, `board_id` check and a proving read before each post; writes recorded only on the scratch card; ancestry null with a warning on git failure; D5 exit table and exit-3 error document; rehearsal identity by `(st_dev, st_ino)` and `post` refused there; ordered `--help` table (D9). |
| PT-15 (r3) | `admission` measured numbers `Option<f64>` (16.10 D7); `admission::check` samples CPU before `scheduler` and reads/appends `recent-admissions.json` (16.11 D7); step runner checks `tmp/jobs/<job>/cancel` at every step boundary and admission-wait retry (16.11 D5); envelope listed order, kind blocks code-point order (16.10 D4). |
| PT-31 | Ring-log provider failure emits infra event `ringlog-failed`, not `timeout`/`host-command-failed` (16.10 D8). |
| PT-35 | None now; bindings with PT-21. |
| PT-02 / PT-23 | `tool-lint` manifest-warning check with both patterns (16.8). |
| **r4** PT-22 | "Leasable" (`free` or `needs-reset`) in every lease decision, incl. `child reset`; `job.json` `admitted_slot_states`; D9 admission-state rule (a `base` job no longer frees every slot); head of line per resource class (slotless jobs pass a `no-slot` refusal); `base` blocking only while no slot is quarantined or unparseable; in-process decisions ordered after the queue while `serve` runs (refused (2) `wanted by waiting job` for `child`/`slot define`/`base`, 30 s in-process wait for `build`/`gate`/`run`); `base build --no-wait` queued; `queue_seq_next` fallback 1 + max; queue files without `queue_seq` first; fixed reversed job IDs in the D4 test; running cancel under `scheduler` with the live check and `refused: <job-id> finished`; `attention` `id`/`path` for `slot` and `audit`; `recent` `step` `"admission"`; heavy-step stale-sample refusal `cpu`; reader defaults (16.10 D1) for queue files, slot records and `host.json`. |
| **r4** PT-34 | Reader rules of 16.10 D1 (accept unknown fields, defaults for absent optional fields; refuse type errors, missing required fields, out-of-enum values, unknown majors) and their test and mutants; D5 "kept" row (2, all four commands) split from "pending"; `post` refusal in a rehearsal root ordered right after 64; lock `post-<job-id>` as 8.2 (240 s, exit 4 `detail {step: "post-lock", timeout_s: 240}`); `show` ancestry never from `W/src` `HEAD`, git spawn failure or timeout → null plus the warning; accept suite status `not-run`. |
| **r4** PT-12 | Cache pointer after `result.json`; a bad pointer is a miss and reruns, never `infra`; drop the cache lock (4.5); list never-run suites as `not-run` with `log` null (16.12 F14); `case-compare` accepts one `[[c_only]]` entry for a `test_ctest_*` suite as not a repeat (6.4). |
| **r4** PT-38 | None: `case-map.toml` keeps `test_ctest_runner`; the runner self-test keeps inner stderr on `/dev/null` (6.4 now says so). |
| **r4** PT-15 | Every job's end step takes `scheduler` before removing `tmp/jobs/<job>/` (16.11 D5 race); reader defaults (16.10 D1) for `job.json` (`artifact_keys` absent = unknown, `admitted_slot_states` absent = `{}`; r5: absent = unknown, never `{}`, 16.10 D1) and the ledger. |
| **r4** PT-27 / PT-29 / PT-18 | PT-27: `admission-wait` `step` `child-start#<a>`, no aiswarm heavy-step check on a capacity retry (16.11 D3); `child start`/`runner-check` on a `needs-reset` slot begin with `child-reset` (16.11 D2). PT-29: host exit 2 during `base build` → `infra` `host-command-failed` with `refused_reason` (16.11 D12); `balloon-locate` probes every letter, stops per letter at its first hit, 67 opens/66 pings in the fixture (16.1). PT-18: none. |
| **r5** PT-22 | In-process `child stop` never ordered against the queue (16.11 D2, D6); in-process `build`/`gate`/`run` waiter takes a `queue_seq` from `queue_seq_next` at its first refusal and keeps it in memory across retries; `base` in-process refusal names the first of c01..c04 refused; D12: host exit 2 of `base build` returns each slot to its `admitted_slot_states` value; `admitted_slot_states` absent = unknown (every leased slot `needs-reset`); the cancel's live check reads `tmp/jobs/<job>/job.json` (missing or `done:*` = finished) under `scheduler`; tests and mutants as D2, D5, D12. |
| **r5** PT-15 | Job end step 1 runs under `scheduler` (holding at most its own `slot-<slot>` locks; r6, nit 2): check `tmp/jobs/<job>/cancel`, then rewrite `job.json` `done:<status>`; marker → `pass`/`fail`/`invalid` become `infra` + `cancelled`, `infra`/`quarantined` keep their status and gain `cancelled` (3.3, 16.11 D5); end-path test hooks for D5's three cancel points; reader defaults (16.10 D1): ledger `detail.retries` and `card-done` `boundary` absent → 0, absent optional objects `None`, never `{}`. |
| **r5** PT-34 | D1 baseline (v7.4 r5) tests: unknown field, missing `summary` (3), synthetic post-baseline optional field and optional object, ledger `boundary`/`retries` absent; mutant: absent object read as `{}`. `serve` post retries on a worker thread, `post-<job-id>` `LOCK_NB`, held → next retry (4.13, 8.2). Reader for `not-run` merges no later than PT-12's writer; suite `log` may be null for `infra`. |
| **r5** PT-12 | Suite `log` may be null for `infra` (6.1, 16.12); the `not-run` writer merges after (or with) PT-34's reader. |
| **r5** PT-09 | Toolchain mismatch (or unfinished check) after the job exists → `infra` (4), infra event `toolchain-unverified` `detail {toolchain, path, message}`, `summary` `refused: toolchain <digest> modified: <path>`, no later build; before the job exists → refused (2). `--verify-repro` side B compile error → `infra`. Tests and mutants in 4.3. (PT-09-5 is implementing this.) |
| **r5** PT-07 / `self install` | No `config/timeouts.toml`: the 8.4 limits are code constants; `self install` copies no such file (1.6); no change if none was added. |
| **r5** PT-27 / PT-29 | PT-27: the 16.2 capacity row's `step` is `child-start#<a>` (as D3). PT-29: with PT-22, host exit 2 of `base build` leaves slots in their admission states (16.11 D12). |
| **r6** PT-15 | End steps 1 and 5 wait for `scheduler` without the 30 s limit, retrying (end step 1 logs each retry in `steps.jsonl`); 40 s hook test ends `pass`, mutant: generic 30 s acquire (3.3, 8.2, 16.11 D5). At most one `cancelled` event per job (D5). |
| **r6** PT-22 | The in-process waiter's `queue_seq` is a local ordering only (after a queue file with an equal `queue_seq`); no fairness claim; the D2 ordering test uses the non-dispatching listener; in-process `child stop` refusal texts are `slot <slot> is <state>` or `admission <reason>` (16.11 D2). |
| **r6** PT-09 | A `--verify-repro` job ended by `toolchain-unverified` before side B is compared, or by a side B compile error, has `build.repro` null; the side B compile error adds no infra event (4.3); 8.4 lists the `unverified:` summary. |
| **r7** PT-09 | Build log evidence `kind` `log`; a build with no artifact (a compile error, a failed validation) writes `artifact: null` and the other three fields null or as recorded, never `{}` (6.1); test: a `fail` compile-error result and a compiled result decode with the 6.1 reader. Heavy-step `admission` note lines unchanged (3.3). |
| **r7** PT-34 | `BuildBlock.artifact` becomes `Option<Artifact>`; `{}` stays accepted only for `infra` (6.1); tests: a `fail` build with `artifact: null` decodes; mutant: `artifact` required. |
| **r7** PT-15 | `retry` note line form `{step: "end-1-scheduler", op: "retry", ts}` adopted as in PT-15-9 (3.3); `tree-check` also checks a non-null `inputs.base_tree` after `inputs.tree` in the same `mirror` hold (16.3); test: a `--compare` job whose base tree is missing ends `infra` `tree-removed` with `detail.tree` the base tree; mutant: base tree unchecked. Whichever of PT-09 and PT-15 lands second keeps both note ops in one `StepOp` and skips both wherever steps are read (3.3). |
| **r7** PT-33 | The `gc --apply` ref re-read under `mirror` keeps a ref whose tree is a job's `inputs.base_tree` (16.3); no change if it already reads both. |
| **r7** PT-22 | D2 wording only: the waiter defers in D4 dispatch order (priority first); the D2 ordering test frees memory for one build only (16.11 D2). |
| **r8** PT-34 | `validate_run` per 6.1 "Run status": `pass`/`fail`/`invalid` equal the verdict status; `infra` and `quarantined` accepted with any test statuses and any binding match; null binding only for `infra`/`quarantined` with every test `not-run`; evidence and type checks unchanged. Tests: a cancelled run (`infra`, event `cancelled`, every test `pass`) decodes and `show` exits as for any readable `infra` result (16.10 D5); a recovered run (`infra`, `tool-recovered`, a `pass` test, binding present) decodes; a cancelled run with a binding mismatch (`infra`, a `match: false`) decodes; a `pass` run with a `fail` test is still refused (exit 3). Mutant: the old rule (status equals the worst test status for every status), caught by the cancelled-with-pass test. **Ownership:** PT-29-4 is making this shared validation change now (`tmp/qualification-queue/PT-29/`, in progress); whichever of PT-29-4 and PT-34 lands first owns it, and the other drops its copy. v7.4 r9 (review PT-01-30 nit 2): "it" is check 1 (the status-equals-verdict relaxation) with this row's four tests and mutant; "lands" means merged on main by X01. Check 2 (null binding only for `infra`/`quarantined` with every test `not-run`; the r1 PT-34 row, PT-34-4 review F1) stays with PT-34 (PT-34-5) whichever lands first. |
| **r8** PT-10 | `--compare` `build.artifact` is the first `compare[]` entry's base-side artifact, null when `compare` is `[]` or that side published and reused nothing (6.1); no change if PT-10-2's writer already does this. |
| **r8** PT-09 | None: "candidate validation" is now defined in 6.1 (profiles or build inputs unreadable after the job exists, `fail`, `artifact: null`). Superseded in part by the r9 PT-09 row: an I/O error reading an existing regular file is `infra` (4), not `fail` (v7.4 r10, review PT-01-31 nit 2). |
| **r8** PT-33 | The ref keep rule of 4.14 also counts a queued job's `inputs.base_tree` (as 16.3 r7 for live jobs); no change if the re-read already reads both fields of queue files. |
| **r8** PT-22 | `queue list` `step` skips note lines when it reads the journal (3.3); no change while it does not read the journal. |
| **r9** PT-34 | `result post`'s binding refusal (4.13) lets through a run result that check 2 accepts (`infra`/`quarantined`, every test `not-run`, binding null); no change once PT-34-5 reads it so. `--candidate` on `show` and `diff` per 16.6 "Ancestry" (PT-34-4's subset): 40-hex, `main` or a queue ref; `.`, a path or another form → 64; a non-commit 40-hex ID → null plus the warning; a result with null `inputs.commit` → null plus `warning: ancestry unavailable: result has no commit` (today a silent null). Tests: `show --candidate .` exits 64 and leaves `refs/wip/` unchanged; a tree ID as candidate gives null, the warning and exit 0; a result with null `inputs.commit` gives null, the warning and exit 0. Mutant: no warning for a null `inputs.commit` (caught by the last test). |
| **r9** PT-09 | Candidate validation (6.1) counts a missing file, a non-regular file and a parse or validation error as `fail`; an I/O error reading an existing regular file is `infra` (4), no new infra event kind (PT-09-5 review N2). Test: an injected read error on `windrivers2/profiles.toml` after the job exists ends `infra` (4); a malformed `profiles.toml` still ends `fail` with `artifact: null`. Mutant: every read error classified `fail` (caught by the first test). In PT-09-5 if X01 returns it, else the next PT-09 patch. v7.4 r10 (review PT-01-31 nit 2): PT-09-6 (cumulative, queued) routes every `Profiles::load` / `load_plan_inputs` error through `candidate_failure`, which is this row's mutant, so this row is open against the next PT-09 patch after PT-09-6; X01 and the PT-09-6 reviewer treat it as an open r9 item. No infra event is added (6.1, r10 nit 1). |
| **r10** order | Coordinator merge order for the r10 rows: PT-15-11 lands first, PT-22-5 rebases onto it, PT-33-5 rebases after both. A later patch keeps the earlier one's helpers and tests and drops its own copies. |
| **r10** PT-15 | PT-15-11 (lands first). End step 5 (3.3, 8.2, 16.11 D5): one helper takes `scheduler` once (no limit) and, inside that hold and in this order, writes the slot records, closes the job's `slot-<slot>` locks, removes `tmp/jobs/<job>/`, then releases `scheduler`. The `end-5-locked` hook moves from right after the acquisition (PT-15-10) to after the lock close and before the removal's first check, with `scheduler` held. Kill points (review PT-01-34 nit 1): `killed_jobs_recover_at_transaction_boundaries` (slotless, `job_child`) is unchanged; add the row `("lease", "end-5-locked")` to the pt22 kill table `recovers_atomic_queue_and_dead_lease`, expecting the slot `free` with `lease_job` null after recovery (the record end step 5 wrote before the kill; recovery leaves it alone, 16.11 D9) and `tmp/jobs/<job>/` handled as recovery case 1; its `queue-before-slot-release` row keeps `needs-reset` (that hook is before the record write). Mutant: recovery resetting the ended job's slot to `needs-reset` (caught by the new row). No second `scheduler` acquisition anywhere in end step 5; recovery and `recover --retry` keep their whole-pass hold. The D5 r10 tests and mutants (16.11 D5); they replace `review_workers_finish_while_scheduler_is_held`. **Finish error (3.3 "Finish error with leased slots", review PT-01-33 B1):** `run_slot`'s error path (PT-29-4) writes the slot record (`quarantined` for a `quarantined` status, else `needs-reset`; `lease_job` cleared) and closes `slot-<slot>` inside one `scheduler` hold: the hold the job already has when the failure is inside end step 1 or 5, or one new hold (no limit) taken after releasing it or when the failure is outside any hold; it never waits for `scheduler` while holding it (review PT-01-34 F1; PT-15-11's release-then-retake in `run_slot` conforms). PT-29-5's `check_result_encoding_failure` / `quarantined_result_encoding_failure_quarantines_slot` stay valid and are kept. Hooks (test-only names, as PT-15-11 uses them; review PT-01-34 F2): `queue-error-before-slot-write`, after the error path holds `scheduler` and before its first slot-record write; `queue-error-slot-unlocked`, after the lock close with `scheduler` still held (this replaces the r10 PT-01-34 name `finish-error-locked`). Test 1 (end step 1 failure): at `queue-error-slot-unlocked`, with a result that cannot be encoded, the slot record already reads its error state with `lease_job` null, `slot-<slot>` can be taken `LOCK_NB`, and `scheduler` cannot. Test 2 (end step 4 failure, outside any hold): pause at the `scratch-removed` hook (after end step 3, before end step 4's `write_result`; v7.4 r11, review PT-01-35 N3; on this path `scratch-removed` and `queue-error-before-slot-write` are pauses that resume when the test releases them, not kill points that park, through PT-15-11's test-only resume mechanism) and delete an evidence file listed in the result, so that `write_result`'s `verify_evidence` fails ("result evidence failed verification"; no fault hook; a directory or symlink at `result.json` does not fail on main and is not used; if the fixture's result lists no evidence file, the builder adds one to the fixture); at `queue-error-before-slot-write`, from another open file description, `scheduler` cannot be taken `LOCK_NB`, the slot record still reads `leased` with `lease_job` set, and `slot-<slot>` cannot be taken `LOCK_NB`; after the finish returns its error (70), the record reads `needs-reset` with `lease_job` null, the lock can be taken, no `result.json` exists and `tmp/jobs/<job>/` remains. No holder thread and no timing. Mutants: the record written after `scheduler` is released (caught by test 1); `slot-<slot>` closed after `scheduler` is released (test 1); the record written before the hold, as PT-29-4 does today (test 2: the record is not `leased` at the hook); `slot-<slot>` closed before the hold (test 2: `LOCK_NB` succeeds at the hook); no `scheduler` hold on the error path (test 2: `scheduler` takeable at the hook). The F1 relaxation needs no test: release-then-retake and reuse of the held hold are both conforming. `rounds-core::admission::Recent` is the single reader and writer of `state/recent-admissions.json` (16.11 D7); `admission::check` uses it. `Scheduler::create_admitted` writes no `artifact_keys` field (16.3, PT-01-32 Q3); test: a job created through it has no `artifact_keys` key in `job.json`; mutant: `Some(vec![])`. |
| **r10** PT-22 | PT-22-5 (rebased onto PT-15-11). Uses PT-15-11's end-5 helper and hook; drops `finish_releasing`, `lock_scheduler_for_finish` and `workers_wait_for_scheduler_before_finishing`, and does not restore `review_workers_finish_while_scheduler_is_held`. It keeps PT-15-11's finish-error path (3.3 "Finish error with leased slots") and PT-29-5's slot tests, and writes no slot record of its own outside `scheduler` (review PT-01-33 B1; PT-22-4 review F6). The scheduler's admission append goes through `admission::Recent` (16.11 D7), with no file code of its own. Test: D7's (a CLI build admitted right after a `serve` admission sees that job in `recent_admitted`). Mutant: the scheduler appending through its own writer that skips `recent-admissions.json`. `job::tests::pt22` and `serve::tests` three times each on GNU and musl. |
| **r10** PT-33 | PT-33-5 (after PT-15-11 and PT-22-5). No `scheduler` acquisition of its own at job end: delete `wait_end_scheduler`; `remove_job`'s removal checks run inside the single end-5 hold (3.3 step 5), after the slot locks are closed and the `end-5-locked` hook has run. Kept-run `base_tree` keeps its WIP ref (4.14 item 6). Kept runs are read by the plan only; the re-read under `scheduler` and `mirror` adds no `tmp/runs/` scan, and ruling test 7 covers the dry run and the `--apply` plan only (4.14 item 6, 16.3; review PT-01-33 S1). Use PT-15-11's `artifact_keys` field and creation path; delete PT-33-4's duplicate field and `create_admitted_with_artifacts`. Drop PT-33's `tree-check` copy and `mirror_missing` (PT-15 owns `tree-check`, r7; 16.3). Removals and mounts (16.3). Tests 1–11 and gates as in `tmp/qualification-queue/PT-01/PT-01-32-ruling.md` "Builder rows for PT-33-5"; for test 8 the `job.json` part is PT-15-11's, and PT-33-5 keeps the `gc --apply` part (an unreferenced artifact is kept while the queue-created job lives, removed after). |
| **r10** PT-34 | `result diff --candidate` per 16.6 "Ancestry" r10: compare the stored binding blocks first (ignoring the stored field), then annotate both sides against one candidate; nothing computed and no warning for a null binding, on `show` and `diff`. The usage string and the golden ordered help table (16.10 D9) say `[--candidate <commit>]`, not `<tree>` (review PT-01-31 nit 4). Tests: `diff --candidate C` of two runs with different bindings, where a's commit is an ancestor of C and b's is not, gives `true` in `binding.a` and `false` in `binding.b`; two runs whose stored blocks differ only in the stored `tree_is_ancestor_of_candidate` give `binding: null` and no warning; `show --candidate main` of a null-binding `infra` run with `inputs.commit` null prints no warning and exits 0 (review PT-01-33 nit 2). 7.3: the comment's second line is omitted for a null binding; no code change, PT-34-5 already omits it (PT-34-5 review N4). Test (owner PT-34, its next patch; review PT-01-34 nit 4): `rounds-cli/tests/result_post_env.rs` (harness-free `main`; since PT-34-6 it posts an `infra` run with null binding and every test `not-run`) also asserts that the posted comment has no line starting `tree ` and has, for each test, a line that starts with `  <name>: not-run (exit null, expected <e>)` (a prefix match: 7.3 appends `, reference <kind> <short capture>` for a test with a reference, as the fixture's `d3d12-device` with kind `warp`; v7.4 r11, review PT-01-35 N4). Mutants: left-only annotation (caught by the first); the equality check including the stored field (caught by the second); the null-commit warning printed for a null binding (caught by the third); the second line written for a null binding with null fields (caught by `result_post_env.rs`); the per-test loop inside the binding guard (caught by `result_post_env.rs`). |
| **r11** PT-15 | Owner: PT-15-11, which is still in progress and already steered to keep quarantine on this path; if PT-15-11 is queued without this test, the next PT-15 patch (PT-15-12) owns it. No behaviour change on main: `recover_released_slots` already follows D9 (3.3 "Finish error with leased slots", 16.11 D8; review PT-01-35 S1). Test (released-slot pass, quarantine branch): a slot record `leased` with `lease_job` = J, no live J (no `tmp/jobs/<J>/`), and a published `tmp/runs/<J>/result.json` with status `quarantined`; after a recovery pass the record reads `quarantined` with `lease_job` null and `quarantine.job_id` = J. Companion: the same with status `infra` reads `needs-reset`. Mutants: the released-slot pass always writing `needs-reset` (caught by the test); it always quarantining (caught by the companion). |

### 16.10 Result readers, the board and `result` exit codes (PT-34-1 review D1–D9)

- **D1. Reader rules (v7.4 r4, review PT-01-25 B1, coordinator direction; replaces r3's strict readers).** Documents
  outlive the tool that wrote them: `result.json` until `gc` (4.14), post records retried for 24 h (4.13), queue
  files across `serve` restarts (8.6), slot records indefinitely. So every reader of a document the tool itself
  writes on aiswarm (`rounds.result/1` in `result show|verify|diff|post`, recovery and `queue list`;
  `rounds.slot/1`, `rounds.post/1`, `rounds.boot/1`, `rounds.recent/1`, the queue file, `host.json` and every other
  3.2/3.3 file) must accept every earlier document of its major:
  - **Accepted:** unknown fields (ignored; a reader that rewrites the document need not keep them, because only a
    newer tool of the same major writes them); an absent **optional** field, read as its default.
  - **Refused:** a type error (including null where the field is not nullable); a missing **required** field; a
    value outside a closed enum (every enum value set in this note is closed); an unknown major (§6).
  - **Required and optional (v7.4 r5, review PT-01-26 B1, coordinator direction).** The **baseline** is this
    contract, v7.4 revision 5. Every field this revision lists for a document is required, unless the note marks it
    optional (absent allowed), nullable (present, may be null) or gives it a default; the defaults below make those
    fields optional. A field added **after** v7.4 revision 5 within a major is optional, and the line that adds it
    states its default (or "absent means unknown" with what the reader then does); a patch adding a field without
    one is incomplete and the review returns it. An absent optional **object** is read as absent (`Option::None`),
    never as `{}`; an absent array is `[]` only where its line says so. Why this baseline: no tool document of these
    kinds exists on aiswarm yet (the real root's `tmp/state/` holds only `audit.jsonl`, written by `toolchain
    verify` in the current shape, and `locks/`), so nothing written before it has to be read. Defaults stated so
    far:
    - queue file `queue_seq`: absent → the file sorts before every file with one within its priority, by
      `queued_utc`, then `job_id` (3.2, 16.11 D4);
    - `host.json` `queue_seq_next`: absent (or `host.json` missing) → 1 + the largest `queue_seq` in `state/queue/`,
      or 1 (3.2);
    - queue file `wait`: absent → null;
    - `job.json` `artifact_keys`: absent means unknown, so `gc` removes no artifact while that job is live (16.3);
    - `job.json` `admitted_slot_states` (16.11 D2): absent means unknown, so every slot the job leased is treated as
      `needs-reset` at admission (D9); a slot missing from a present map is treated the same way;
    - `cancelled.scan_failed`: absent → false (16.7);
    - ledger `detail.retries` (3.2): absent → 0 (the recovery line's value);
    - ledger `card-done` `boundary` (3.2, 4.14): absent → 0, so the line covers no entry; the card's entries count
      as held by a non-Done card, and the next `gc --apply` that reads the card Done appends a new `card-done` line
      with a real boundary (4.14: the card then holds entries above its boundary);
    - `admission` numbers: nullable, not optional (16.10 D7); a writer always writes them.
  - **Enum values or nullability added within a major** (for example the suite status `not-run`, 16.12 F14, or the
    nullable `build.artifact`, 6.1 r7): the readers' acceptance merges **no later than** the first writer (v7.4
    r5, nit 2; extended to nullability in v7.4 r8, review PT-01-29 nit 2; for `not-run`, PT-34's reader patch is
    merged before or together with PT-12's writer, and for `artifact: null` before or together with PT-09's, X01
    order notes in 15.2), so only a rolled-back tool can meet one; it refuses it (D5's "invalid" row).
  - Two reader classes stay **lenient** without defaults (unknown fields ignored; every field the reader uses must be
    present with its type): Edi `rounds.host/1` replies (the Edi binary is deployed separately by `self deploy-host`
    and may be newer), and `t3-kb` replies (external).
  - A refused read of a result is the status of D5's "invalid" row. Test (PT-34): a `result.json` fixture with an
    unknown extra field reads, and `show` exits 0; a fixture with a string where an integer is required exits 3; a
    fixture missing a baseline required field (`summary`) exits 3; the reader's optional-field handling is tested
    with a test-only document type carrying a synthetic post-baseline optional field with a stated default and a
    synthetic optional object with a required member (absent → reads, as `None`), and
    with a ledger fixture whose `card-done` line has no `boundary` (read as 0) and whose kept `failed` line has no
    `detail.retries` (read as 0). Test (PT-22): a queue file without `queue_seq` is listed and dispatched before a
    same-priority file with one; a `job.json` without `admitted_slot_states` ends with every leased slot
    `needs-reset` on `pass`. Mutants: absent optional field refused; unknown field refused; absent optional object
    read as `{}` instead of absent (each caught).
- **D2. Board argv, target and confinement.** Coordinator decision (2026-12-04): the board is always the configured
  thread board; the project board must be unaddressable by construction. So:
  - The tool never passes `board=`: the MCP schemas of `kb_comment` and `kb_attach` have no `board` property
    (`additionalProperties: false`), and the thread board is selected by `thread_id`, to which a thread with its own
    board is confined. The argv is `<t3kb> <tool> card=<n> thread_id=<thread_id> cwd=<cwd> agent=<agent> ...` with
    `T3_KB_THREAD=<thread_id>`; `kb_comment` adds `body=@<file>`, `kb_attach` adds `kind=text name=<name>
    content=@<file>`. `kb_get_card` takes no `agent=`.
  - `[board] board` must be `"thread"` and `board_id` must be a UUID; anything else is refused (2) when the
    configuration is loaded. There is no code path that names another board.
  - Every reply that carries a board (`kb_get_card`: `/board/kind`, `/board/id`, recorded in review PT-01-23's
    `logs/kb_get_card-443.json`) must have `/board/kind` `"thread"` and `/board/id` = `board_id`; otherwise the
    call is a board failure (`BoardError::Unparsable`, `detail` `wrong board <kind> <id>`). `result post` reads the
    card with `kb_get_card` before its first write (the read it already makes for the `started` check, now made
    always), so no comment or attachment is written unless that read proved the thread board.
  - **Recordings.** Reads (`kb_get_card`) may be recorded against any card on the thread board (PT-34 records card
    #443 and its own card). Writes (`kb_comment`, `kb_attach`) are recorded only against one scratch card on the
    thread board that the coordinator creates for this purpose (title `PT-34 board recordings (scratch)`) and names
    on PT-34; never against a working card, never on the project board. Until that card exists, PT-34's post tests
    replay fixtures built from the MCP schemas above, marked as such. Fields read from write replies: none but the
    exit status; `result post`'s `already-present` check uses the card read (`/comments/*/body` first line,
    `/assets/*/name`).
- **D3. `show` ancestry.** As 16.6 "Ancestry": `--candidate`, else the mirror's `main` at the time of the command.
  When the git read fails (mirror unreadable, object missing), `tree_is_ancestor_of_candidate` is null and stderr
  carries `warning: ancestry unavailable: <reason>`; the exit code is unchanged (`show` is a display). v7.4 r4
  (review PT-34-2 should-fix 4): `W/src` `HEAD` is never the candidate (the mirror is read as for every other
  mirror read of the tool), and a git spawn failure or timeout is a failed read like a non-zero exit (null plus the
  warning), never an abort of `show`. Test: a `git` that cannot be spawned gives null, the warning and exit 0.
- **D4. Field order.** The `rounds.result/1` envelope is serialised in 6.1's listed order (typed struct, as on main).
  Every kind block, every object nested in a kind block, `request` (parsed arguments) and every
  `infra_events[].detail` is serialised with keys in code-point order (PT-15's `serde_json::Value`, which the golden fixtures
  already pin). Field lists inside kind blocks in this note name fields, not their order. No `preserve_order`
  feature or new crate is added.
- **D5. Exit codes of `result show|verify|diff|post`.** Checked in this order for each named job (`diff`: `a`, then
  `b`; the first non-ok row decides):

| Job | `show` | `verify` | `diff` | `post` |
|---|---|---|---|---|
| malformed ID | 64 | 64 | 64 | 64 |
| removed by `gc` (ledger `run` entry ends `removed`) | 2 `removed by gc; see the card comment` | 2 (same) | 2 (same) | 2 (same) |
| unknown (no ledger entry, no queue file, no `tmp/jobs/<id>/`, no `tmp/runs/<id>/`) | 2 `unknown job <id>` | 2 | 2 | 2 |
| kept after a failed Wine stop without `result.json` (8.3 b case 2; v7.4 r4, review PT-01-25 B4: 7.2 stands) | 2 `refused: <id> is kept after a failed Wine stop (rounds recover --retry)` | 2 (same) | 2 (same) | 2 (same) |
| pending: queued, admitted or running (the pending document's `state`) | 7, pending document | 7, pending document | 7, pending document of the first pending job | 2 `<id> has no result yet` |
| `result.json` fails the read (D1) or its schema | 3, error document `name: "invalid"`, `detail: {path, problem}` | 3, `bad: [{path: "result.json", expected: "rounds.result/1", actual: <problem>}]` | 3, error document as `show` | 3, error document as `show` |
| finished and valid | 0 | 0, or 3 on an evidence digest mismatch | 0 (2 for different kinds) | as 4.13 |

  The error document of 4.0 gains exit 3 for these four commands (v7.4 r3). A kept job with `result.json` (case 1)
  is finished. In a rehearsal root (D6) the same table applies to the rehearsal root's own state; there `post` is
  refused (2) by D6 right after the "malformed ID" row and before every other row (v7.4 r4, nit 7). A kept case-2
  job is told apart from a pending one as in 7.2: its ledger `job` entry ends `failed` with `keep = true` and its
  `job.lock` is free; a pending document therefore never describes a kept job, and its `state` set is unchanged.
  Test (PT-34): a kept case-2 fixture gives 2 with that text for all four commands. Mutant: kept read as pending
  (caught: exit 7).
- **D6. Rehearsal roots.** A root is a rehearsal root when its canonical directory differs from the running binary's
  root `<R>` by identity: `stat` of both directories, compared by `(st_dev, st_ino)`; path text is never compared for
  identity. The location rule of 4.0 stays: the root's canonical path (`realpath`) must have `realpath(<R>)/tmp/
  rehearsal/` as a proper prefix by path components, else refused (2). In a rehearsal root an explicit `result post`
  is refused (2) `refused: rehearsal root: result post is off`, and a job's own post step (4.9 step 14) is skipped
  as with `--no-post` (no post record, nothing on stderr but `post: skipped (rehearsal root)`); `serve` there
  retries no posts. Test: a rehearsal root reached through a symlink whose text does not contain `rehearsal` is still
  a rehearsal root; `<R>` given through a symlink is not. Mutant: a string comparison of the two paths (caught by the
  symlink tests).
- **D7. Nullable admission numbers.** `cpu_percent`, `mem_percent`, `mem_available_gib` and `free_gib` are
  `Option<f64>` in `rounds-core::result`'s envelope type, serialised as JSON null; `checked_utc` stays a string (the
  decision time). PT-15 changes the type (it owns the envelope); PT-09 writes the nulls for a cache hit; strict
  readers (D1) accept null only for those four.
- **D8. `ringlog-failed`.** 9.4.4 and 6.1 stand: a ring-log provider failure is infra event `ringlog-failed`
  (informational), not `timeout`/`host-command-failed` with step `ringlog`. PT-31's collector on main is changed
  accordingly (16.9).
- **D9. `--help` order.** One usage line per command, in the order of the section 4 subsections: `work` (4.2),
  `build`, `toolchain`, `gate`, `submit`, `review`, `merge`, `run`, `queue`, `child`, `slot`, `custody`,
  `host-admission`, `base`, `result`, `gc`, `migration`, then 4.16's `version`, `status`, `self`, `serve`,
  `recover`, `mcp`, `host`, then `gen` (4.18). Commands not yet built are omitted; the others keep this relative
  order. `nvos --help` follows 4.17. Test: a golden `--help` text. `main.rs` builds the text from one ordered table,
  not by concatenating per-module `USAGE` strings.

### 16.11 Scheduler, slot leases and admission (PT-22-1 review D1–D11, S1–S8)

- **D2. When the slot lease is taken (r11 contradiction removed).** A job that needs a slot (`run`; `child` and
  `slot define` on their slot; `base` on all four) is admitted only together with its lease: in one decision under
  `scheduler`, the scheduler checks admission (8.6), custody (below) and that the slot is **leasable** (a pinned
  job: its pin; an unpinned run: the lowest-numbered leasable slot; `base`: all four), then removes the queue file,
  creates the job (3.3) and rewrites each slot record `leased` with `lease_job`, `leased_utc`, `updated_utc`, and
  records each slot's state at admission in `job.json` field `admitted_slot_states: {"<slot>": "free"|"needs-reset"}`
  (v7.4 r4; r5: absent means unknown, every leased slot then read as `needs-reset`, 16.10 D1; D9). No leasable slot is the wait
  reason `no-slot`. The process that runs the job takes `slot-<slot>` `LOCK_NB` itself (8.2) before its
  next step; the artifact step follows (4.9 steps 1–3). 4.9's previous order (artifact before lease) and 8.2's
  "a run job does its artifact step before its slot lease" are withdrawn. `child status` and `slot status` are
  read-only and take no lease.
  - **Leasable (v7.4 r4, review PT-01-25 B3; r5, review PT-01-26 S2; the one definition, used in 4.9, 4.12, 15.2,
    D2, D6 and D9).** A slot is **leasable** when its record parses (D8) and its `state` is `free` or `needs-reset`;
    never `leased` or `quarantined`. What the lease holder does with a `needs-reset` slot depends on whether it uses
    the guest:
    - **Lease with reset** (the job uses the guest): it resets a `needs-reset` slot before its first guest step.
      `run` in 4.9 step 4 (`reset = true`); `child reset` is the reset itself; `child start` and `child runner-check`
      begin with a child reset (step `child-reset`, the 8.4 host `child reset` limit and failure status).
    - **Lease without reset** (the job does not need a clean slot): `child stop`, `slot define` and `base` never
      start or use the guest, do no reset, and leave a `needs-reset` slot `needs-reset` (D9).
    So `child reset` of a `needs-reset` slot is admitted, a `base` is admitted with a `needs-reset` slot, and four
    infra jobs never leave the host without a usable slot.
  - **In-process jobs (v7.4 r4, review PT-01-25 B2, S1 (b)).** A job command run without `--no-wait` runs in the CLI
    process and is never queued. While `serve` is running (the 4.0 socket check, made before `scheduler` is taken)
    its decision is ordered **after the queue**: it is taken as if the job were a waiting job of its priority (5
    unless `--priority`) with its own `queue_seq` (below), so it is admitted only when D6 would let it pass every
    waiting job before it. When `serve` is not running, nothing dispatches the queue and the waiting jobs are not
    considered. **Exception (v7.4 r5, review PT-01-26 S1 (a)):** an in-process `child stop` is never ordered against
    the queue. It never uses the guest, holds its slot only for the host stop (8.4: 300 s), and is the step a waiting
    `base` needs (its slots must be shut off, 4.12); it still needs a leasable slot, custody and an open host, with no resource admission check. An
    in-process `child` (other than `stop`), `slot define` or `base` that is not admitted at once is refused (2):
    `refused: slot <slot> is <state>` when the slot is not leasable; `refused: slot <slot> is wanted by waiting job
    <job-id>` when it is leasable but a waiting job holds it by D6; `refused: admission <reason>` for a global
    refusal (8.6 reasons). For `base`, `<slot>` is the first of c01..c04, in that order, that is refused (v7.4 r5,
    nit 6). An in-process `child stop` that is not admitted at once is refused (2) with `refused: slot <slot> is
    <state>` or `refused: admission <reason>`, never `wanted by waiting job` (v7.4 r6, nit 5). An in-process
    `build`, `gate` or `run` that is not admitted waits in the CLI process and repeats the
    decision every 30 s, with no queue file; at its first refusal it takes a `queue_seq` from `host.json`
    `queue_seq_next` under `scheduler` (incremented and written as D4) and keeps it, in memory only, for every
    retry (v7.4 r5, nit 5). That number is a **local ordering only** (v7.4 r6, review PT-01-27 S2): in its own
    decision the waiter defers only to queue files before it in D4 dispatch order: a higher `priority`, or the same
    priority and no `queue_seq` or a lower or equal one (equal is possible after D4's fallback for a lost
    `host.json`; v7.4 r7, review PT-01-28 nit 3); `serve` does not see in-process waiters, so a
    job queued later may still be dispatched first, and an in-process waiter can be passed repeatedly by a fed
    queue (as 4.12 says, it has no queue position). A job that needs a fair queue position is submitted with
    `--no-wait` (4.0, 4.12). Before its first refusal it is ordered above every waiting job's
    `queue_seq`. Its waits become one `admission-wait` infra event (`step` `"admission"`) when it is admitted, as
    for a queued job (8.6). A waiter killed between retries leaves a gap in `queue_seq`, which is harmless (D4).
    Test (PT-22): with a socket listener that does not dispatch, an unpinned run waiting `no-slot` and c03 then
    freed, an in-process `child reset c03` is refused (2) `wanted by waiting job`; with `serve` stopped and the same
    queue file, it is admitted; with a `base` waiting for c03, an in-process `child stop c02` is admitted; with the
    same non-dispatching listener (so no queued job is admitted by anyone), an in-process `build` refused on
    memory, then a queued `build` of the same priority, then memory freed enough for one build only (v7.4 r7, nit 4): the in-process one is admitted at its
    next retry, ahead of the later queue file in its own decision (v7.4 r6, S2: this tests the local ordering only;
    with a dispatching `serve` the order depends on timing and is not asserted). Mutants: in-process decisions ignore the queue; `child stop` ordered after
    the queue; the in-process waiter re-sequenced above the queue at every retry (each caught).
- **D3. Edi refusing an admitted job.** No pre-admission Edi snapshot exists; the scheduler makes no SSH call under
  `scheduler` (S6). The Edi check runs inside `rounds host child start` (8.6). Its capacity refusal (10.1: exit 2 with
  `data.admission`) leaves the job admitted: it keeps its slot lease and `slot-<slot>`, does not return to
  `state/queue/`, and retries the same attempt after 30 s or when a job ends, against its own deadline (a deadline
  reached while waiting ends it `infra` with `timeout`), checking cancellation at each retry. Its waits are summarised
  in one infra event `admission-wait` with `step` `child-start#<a>` (v7.4 r4, review PT-01-25 S5: the `steps.jsonl`
  step name of 16.2, `<a>` the reused attempt number, as 8.6's "`step` = the step name") and `detail {first_utc,
  last_utc, count, last_reason: "edi"}`, in the result only (the job is not queued, so no queue `wait`). A retry
  does not repeat the aiswarm heavy-step check for the guest start (8.6; the guest workload is 0 on aiswarm): the
  Edi check alone decides. `admission.edi` is the `data.admission` of
  the start that succeeded (null for jobs that start no guest).
- **D4. FIFO tie-break.** `queued_utc` keeps second precision (§0). Each queue file gets `queue_seq`, an integer taken
  under `scheduler` from `state/host.json` `queue_seq_next`, which is incremented and written
  atomically **before** the queue file is written; a kill between the two leaves a gap, which is harmless. When
  `host.json` or `queue_seq_next` is missing, the value is 1 + the largest `queue_seq` in `state/queue/`, or 1 when
  none has one (v7.4 r4, nit 1: a recreated `host.json` never lets a new job jump ahead). Dispatch order: `priority`
  descending, then `queue_seq` ascending; within a priority, queue files without `queue_seq` (written before PT-22
  implements D4) come first, by `queued_utc`, then `job_id` (D1 default). `queue priority` changes `priority` only.
  Test: three jobs queued in one second with fixed job IDs whose suffixes sort in **reverse** submission order
  (v7.4 r4, nit 2) dispatch in submission order; a `host.json` removed while two queue files exist gives the next
  job the largest `queue_seq` + 1. Mutants: ordering by `job_id` (always caught by the reversed IDs); `missing = 1`
  (caught).
- **D6. Priority semantics (head of line per resource class; v7.4 r4, review PT-01-25 S1).** A scheduler pass walks
  the waiting jobs in dispatch order. A job needs slots (`run`, `child`, `slot define`, `base`: **slot jobs**) or
  none (every other job kind, for example `build`, `gate`, `self`: **slotless**).
  - A global refusal (`cpu`, `memory`, `disk`, `host-stopped`) stops the pass: no later job of either class is
    admitted in it (S2).
  - A `no-slot` refusal stops the pass for later **slot jobs** only; later slotless jobs are still considered,
    because they never take a slot and so cannot starve the refused job. Exceptions for slot jobs: a job pinned
    (`request.slot`) to a slot that is not leasable may be passed by later slot jobs for any other slot; a waiting
    `base` job blocks later slot jobs only while all four slot records parse and none is `quarantined` (until a
    `quarantine-release` it cannot be admitted, so it waits `no-slot` without blocking). Otherwise a waiting `base`
    job is passed by no slot job, and slots drain to it.
  - In-process jobs (D2) are ordered after the queue by the same rules, except an in-process `child stop`, which is
    never ordered against the queue (D2, v7.4 r5) and so may lease a slot a waiting `base` is draining. Heavy-step checks of admitted jobs (8.6) are
    never ordered against the queue.
  - Tests: a higher-priority job refused on memory and a lower one that would fit: neither is admitted in that
    pass; a job pinned to busy c02 and an unpinned one with c03 free: the unpinned one is admitted; all four slots
    leased, a waiting run (`no-slot`) and a later waiting build: the build is admitted; a waiting `base` job with c02
    leased and a later unpinned run when c03 frees: the run is not admitted; the same with c04 `quarantined`: the
    run is admitted. Mutants: skipping to the next entry after a global refusal; passing a waiting base job; a
    `no-slot` refusal stopping slotless jobs (each caught).
- **D7. Admission sampling and the shared `recent` list (S1, S8).** One CPU sample (1 s, `/proc/stat`) per scheduler
  pass, and one per heavy-step check, taken **before** `scheduler` is taken; then, under `scheduler`, memory
  (`/proc/meminfo`) and disk (`statvfs`) are read and `recent` is loaded from `state/recent-admissions.json` (3.2).
  A sample whose end is more than 5 s before `scheduler` was acquired is stale: the holder releases `scheduler`,
  samples again and retries (at most 3 times, then the pass waits for the next trigger with `last_reason` `cpu`; a
  heavy-step check after three stale samples is a refusal with reason `cpu`, retried as 8.6 says; v7.4 r4, nit 4).
  `recent-admissions.json` `entries[].step` is `"admission"` for a job admission and the step name for a
  heavy-step admission. A gate runs one worker at a time. At the next suite admission, under the same scheduler
  lock, replace that gate's previous reservations with the new suite's bounds on admission, or release them
  if the suite must wait. Keep every other live job's recent reservations in the projection.
  Within a pass, each admission is appended to `recent` before the next candidate is projected, so the one sample
  serves every candidate. `scheduler` is therefore never held across a 1 s sample, and a pass holds it for file reads
  and writes only. `recent-admissions.json` is the only `recent` source: PT-15's `admission::check` (CLI builds,
  gates, heavy steps) and PT-22's scheduler both read and append it under `scheduler`. The disk/cpu/memory
  classification of a refusal is `admission::check`'s, and gives `last_reason`. Test: a build admitted by the CLI
  right after a `serve` admission sees that job in `recent_admitted`. Mutant: `admission::check` passing `&[]`.
  v7.4 r10 (coordinator merge order, 16.9 r10): the file's single reader and writer is
  `rounds-core::admission::Recent` (PT-15-11); PT-22's scheduler appends through it and has no file code of its own.
- **Custody check placement (S7).** Submission refuses guest jobs without `state/custody.json` (4.9, 4.11). The
  scheduler also reads `custody.json` in every lease decision (D2) and never leases without it; a queued guest job
  that meets an absent custody record (it cannot be removed, so this is a broken invariant) ends `internal` (70)
  with nothing leased. The backend never leases slots by itself.
- **D1. `rounds.queue/1` elements.** `waiting`: the queue file as written (3.2: pending envelope plus `priority`,
  `submitter`, `queued_utc`, `queue_seq`, `wait`) with `queue_position` added; in dispatch order. `running`: `{job_id,
  kind, state: "admitted"|"running", slot: str|null, slots: [str], caller, admitted_utc, step: str|null}` from
  `job.json` and the job's journal (`step` the last started step; `slots` all leased slots, for `base` four), in
  `admitted_utc` order; `job.json` internals are not shown. `finished` (`--all` only): `{job_id, kind, status,
  exit_code, finished_utc}`, newest first, at most 200. Text form: one line per element, `<job_id> waiting
  <queue_position> p<priority> <last_reason|->`, `<job_id> <state> <slot|-> <step|->`, `<job_id> <status>
  <finished_utc>`.
- **D5. Cancellation.** The commit line is the command's own audit line (one line, no second generic line): the
  normal `audit.jsonl` fields with `job_id` set, the exact `argv`, `exit_code` 0, plus `cancelled: "waiting" |
  "running"`. Waiting: as 4.10 (line first, then the queue file is removed; recovery removes a queue file whose job
  has such a line). Running, any job kind and any runner (`serve` or a CLI process): after the line, the command
  writes the empty marker `tmp/jobs/<job>/cancel` (8.1); PT-15's step runner checks for it at every step boundary
  and at every admission-wait retry, for every job, and ends the job as 4.10 says. A kill between the line and the
  marker means the command did not exit 0; the coordinator repeats it (a repeated line is harmless). `queue cancel`
  of a finished or unknown job is refused (2). **Race with the job's end (v7.4 r4, review PT-01-25 S4; r5, review
  PT-01-26 B2).** The status decision and the cancel are serialised by `scheduler`:
  - **Cancel (running case).** Take `scheduler`; the job is **live** when its `job.lock` is held (a `LOCK_NB` test as
    in 4.16 `status`) **and** `tmp/jobs/<job>/job.json` exists and its state is not `done:*` (after end step 2 it is
    no longer there, which also counts as not live). If live: append the line, write the marker, release, exit 0.
    Otherwise release and refuse (2) `refused: <job-id> finished`, with no line (an unknown ID keeps the plain
    unknown-job refusal).
  - **Job end step 1 (3.3) under `scheduler`.** After stopping its step process groups, and holding no 8.2 lock
    except its own `slot-<slot>` locks (v7.4 r6, nit 2: a `base` job holds four; 8.6 allows waiting for `scheduler` with it; `artifact-<key>`, `mirror`,
    `versions` and `ledger` are not held, and `post-<job-id>` is taken only after the result write, 4.9 step 14), the job takes `scheduler`, checks for
    `tmp/jobs/<job>/cancel`, decides its status and rewrites `job.json` `done:<status>` (3.3 step 1), then releases
    `scheduler` (a short hold: one `stat` and one atomic rewrite, no git, no sample, no `ledger` append). If the
    marker exists, a status of `pass`, `fail` or `invalid` becomes `infra` (4) with infra event `cancelled`; an
    `infra` status keeps `infra` and gains `cancelled` unless it already has one (a marker seen at a step boundary);
    `quarantined` stays `quarantined` (a quarantine outranks a cancel) and gains `cancelled` (v7.4 r6, nit 1: at
    most one `cancelled` event). Tests keep their recorded statuses, so an `infra` result may carry `pass` tests
    (6.1 "Run status", v7.4 r8). A cancel line therefore describes a job that ended with `cancelled`, for every job
    that reaches end step 1; a job killed after the marker and before end step 1 is ended by recovery (8.3 b case
    4), unchanged, without the event.
  - **Job end step 5** waits for `scheduler` without a limit, holding only its own `slot-<slot>` locks, `job.lock`
    and, in a `serve` worker, `serve`. Under that one hold, in this order, it writes the slot records (D9, D12),
    closes its `slot-<slot>` locks, removes `tmp/jobs/<job>/`, and releases `scheduler`. A slotless job does the
    removal only. A slot therefore stays `leased` while another process holds `scheduler`, and a live job's slot
    leaves `leased` only inside a `scheduler` hold: this one, or the one hold of a failed finish (3.3 "Finish error
    with leased slots"); only a killed job's slot, or one whose record write failed, waits for recovery (D8) (v7.4
    r10, PT-01-32 Q2, review PT-01-33 B1, review PT-01-34 nit 3; 3.3 step 5, 8.2). The `end-5-locked` hook sits after the lock close and before the removal's first check,
    with `scheduler` held (review PT-01-33 B2). Test 1 (PT-15-11, 16.9 r10; replaces PT-22-1's
    `review_workers_finish_while_scheduler_is_held`, which asserted the opposite), a behaviour test: four workers
    whose backends have returned while another process holds `scheduler`. While it holds `scheduler`, every slot
    reads `leased` and no `result.json` exists. After it releases, all four slots read `free` and four results
    exist. It claims no mutant: end step 1 already waits for `scheduler`, so the workers are blocked before
    `result.json` whatever end step 5 does. Test 2: at the `end-5-locked` hook, each slot record already reads its D9
    state (`free` in the fixture), `slot-<slot>` can be taken `LOCK_NB`, `scheduler` cannot, and `tmp/jobs/<job>/`
    exists. Mutants: the slot record written after `scheduler` is released (caught by test 2: the record is not
    final at the hook); `slot-<slot>` closed after `scheduler` is released (caught by test 2: `LOCK_NB` fails). The
    finish-error path's tests and mutants are in the r10 PT-15 row (16.9).
  - **No wait limit at end steps 1 and 5 (v7.4 r6, review PT-01-27 S1).** A job's end steps 1 and 5 wait for
    `scheduler` without the 30 s limit of 8.2: they retry the wait (each 30 s attempt), and end step 1 logs each
    retry as a `retry` note line `{step: "end-1-scheduler", op: "retry", ts}` in `steps.jsonl` (3.3; v7.4 r7, review
    PT-01-28 nit 1, PT-15-9's form; end step 5 runs after `steps.jsonl` has moved and `result.json` exists, so its
    retries are not logged). This cannot deadlock (v7.4 r7, nit 2): the waiting job holds no lock that any
    `scheduler` holder waits for (its `slot-<slot>` locks, its `job.lock` and, in a `serve` worker, `serve` are only
    taken `LOCK_NB` by others, 8.2), and every `scheduler` holder (recovery, `recover --retry`, `gc --apply`, a
    scheduler pass) finishes without waiting on the job: its waits are bounded by 8.4 and 8.3 b/f (recovery's orphan
    wait and hooks), and `gc --apply`'s local removals are finite work. The generic limit is not
    used because a holder may keep `scheduler` past 30 s (recovery's or `recover --retry`'s Wine stop, 8.4), and a
    finished job that gave up at end step 1 would be ended `infra` `tool-recovered` by the next recovery, losing
    its status. A kill while waiting is 8.3 b case 4 (step 1) or case 1 (step 5).
  - So every cancel either reaches the job (written before end step 1 took `scheduler`, and seen there or at an
    earlier step boundary) or is refused `finished` with no line. Recovery's end steps for a dead job are
    unchanged: a dead job's `job.lock` is free, so its cancel is refused `finished` and recovery ends it as 8.3 b
    says.
  - Test (PT-15/PT-22), with test hooks in the job's end path: a cancel issued at a hook after the last step and
    before end step 1 gives `infra` with `cancelled` and exit 0 for the cancel; a cancel issued at a hook between
    end steps 1 and 2 is refused (2) `finished` and appends no line; a cancel issued at a hook inside end step 1
    (after the marker check, before the rewrite, `scheduler` held) waits and is then refused `finished` with no
    line; a hook that holds `scheduler` for 40 s across the job's end step 1 (after its last step passed): the job
    ends `pass`, not `infra` (v7.4 r6, S1). Mutants: the cancel's check outside `scheduler` (caught by a hook
    between its check and its line); end step 1 outside `scheduler` (caught by the in-step-1 hook: the cancel then
    exits 0 and the job ends `pass`); the generic 30 s `scheduler` acquire at end step 1 (caught by the 40 s hook).
- **D8. Malformed state outside `jobs/`.** Reported per item, never failing every `scheduler` user (S3): an
  unparseable slot record makes that slot unleasable and appears in `status.attention` (`kind` `slot`, `id` the slot,
  `path` `state/slots/<slot>.json`, `reason` `internal`, `detail {message}`); a leased slot whose `lease_job` is
  missing or not a live job is released by recovery and reported, to the D9 state for that job's status:
  `quarantined` (the D9 object) when the job is `quarantined` (an earlier recovery hook returned quarantine, or its
  published result is `quarantined`), else `needs-reset`; a `quarantined` job's slot never becomes `needs-reset`
  (v7.4 r11, review PT-01-35 S1). Two recovery paths do it (review PT-01-35 N2): the `slot-lease` hook, when rule
  (b) ends a job that still held its `slot-lease` resource (the record names the job, or has `lease_job` null and
  is not `quarantined`, as at pt22 `queue-resource-recorded`); and, after rule (b), the released-slot pass
  (PT-15 `recover_released_slots`) for a record still `leased` to a job that had already released that resource (a
  failed finish, 3.3, or a kill after the release), once `tmp/runs/<job>/result.json` exists, from that result's
  status. Until the result exists (recovery of the job failed and is reported), the record stays `leased`; an
  unparseable complete line in `audit.jsonl` is skipped by recovery and reported (`kind` `audit`, `id` its 1-based
  line number as a decimal string, `path` `state/audit.jsonl`, `reason` `internal`, `detail {message}`; v7.4 r4,
  nit 5). The scheduler continues with the rest.
- **D9. Slot state after a job (v7.4 r4, review PT-01-25 B3: a slot's state at admission is kept unless the job
  reset it).** `pass`, `fail` → `free` when the slot was `free` at admission (`admitted_slot_states`, D2) or the job
  completed a child reset of it; otherwise (`needs-reset` at admission and not reset: `child stop`, `slot define`,
  `base`, or a job that failed before its reset) → `needs-reset`. `invalid`, `infra` (cancellation included), a job
  ended by recovery with a status other than `quarantined` (for a slot still leased to that job: its record names
  the job, or the job still holds the slot's `slot-lease` resource and the record has `lease_job` null, D8; v7.4
  r11, review PT-01-35 N1; a slot whose record the job's end step 5 wrote before the kill keeps that record, and
  recovery leaves it alone: v7.4 r10, review PT-01-34 nit 2), or an error document (`internal`) whose job is not
  `quarantined` (3.3 "Finish error with leased slots") → `needs-reset`, except a `base` job ended `infra` by a host
  exit 2 of `base build`, whose slots return to their admission states (D12, v7.4 r5). `quarantined` → `quarantined` with
  `quarantine: {reason, at_utc, job_id: <the job>, xid: run.quarantine.xid or null, released_utc: null, released_by:
  null, release_reason: null}` (the same object whether PT-30 or the backend quarantines). So a `base` job returns
  each of the four slots to its admission state on `pass` and `fail` (their domains were never started) and
  `needs-reset` otherwise. Test: a `needs-reset` slot is leased to a run with `reset = true`, and to `child reset`;
  a `base` job admitted with c02 `needs-reset` that passes leaves c02 `needs-reset` and the others `free`. Mutants:
  `free` only leasable; `base` releasing all four `free` (each caught).
- **D10. `queue_position`.** 1-based position in dispatch order (D4) among waiting jobs, computed when the document is
  written; null for jobs that are not waiting. `queue list` shows it in `waiting` elements.
- **D11. Threads in `serve`.** Socket connections are served on their own threads (at most 16, 4.16), never on the
  dispatch thread; a slow client never delays dispatch. Connection threads take `scheduler` only through the same
  calls the CLI makes.
- **D12. Host refusal during `base build` (v7.4 r4, review PT-01-25 S3, nit 6).** Once the aiswarm `base` job exists
  and holds its four leases, a host exit 2 of `rounds host base build` (for example `refused: slot c03 is not shut
  off`, `parent <id> is not a live published base`, a missing runner input) ends the job `infra` (4) with infra
  event `host-command-failed`, `detail` the reply's `refused_reason` (as 16.2's "any other refusal" row); no error
  document is written (4.0: the job reached an end status). **Slots after a host exit 2 (v7.4 r5, review PT-01-26
  S1 (b)):** host exit 2 means nothing was changed (4.1), and no domain was started, so each of the four slots
  returns to its `admitted_slot_states` value (D2; absent → `needs-reset`, 16.10 D1), not to D9's `infra` →
  `needs-reset`; the status stays `infra` with `host-command-failed`. This is the one exception to D9's `infra`
  row. Every other `infra` end of a `base` job (host exit 1, a timeout, an SSH failure) follows D9 (`needs-reset`).
  Host exit 1 keeps 16.1's mapping; host 64 is `internal` (70). Test (PT-29/PT-22): a fake host that refuses `slot
  c03 is not shut off` gives `infra` with that `detail`, all four leases are released, and slots admitted `free`,
  `needs-reset`, `free`, `free` return to exactly those states. Mutants: an error document with exit 2; a host
  refusal setting every slot `needs-reset` (each caught). **`gc` during a base build:** the host keeps `ledger.lock` for the whole build (16.1 "Parent"), so the
  aiswarm `gc --apply` (`[[schedule]]` 04:00) cannot run its host phase meanwhile: the host `gc --apply` waits for
  `ledger.lock` up to its 8.4 limit (600 s), the aiswarm `gc` ends 4 (4.14) and the next daily run repeats it. This
  is accepted; `gc` does not skip the host phase.
- **Tests (PT-22).** Each rule above with its named test; plus the 85 % and 100 GiB boundaries exactly (S4), lock order,
  priority order at dispatch (not only in the listing), running-job cancellation → `infra` with `cancelled`, and
  `needs-reset` → `reset = true`.

### 16.12 Builder items since revision 3 (PT-12-5 F12/F14, PT-38-10 F1/F5, PT-34-2)

- **F12, gate cache (PT-12-2 review F12, carried in PT-12-3/-4/-5).** Decided in 4.5 "Cache pointer and misses":
  pointer after `result.json`, a bad pointer is a miss and reruns (never `infra`), no cache lock.
- **F14, suites that never ran (PT-12-2 review F14).** `gate.suites` lists every selected suite, in `gate.toml`
  order. A suite that did not start because the gate ended earlier (an `infra` suite, 6.4 and 16.5) has status
  **`not-run`**: `skip_reason` null, `duration_ms` 0, `log` null, `cases` null, `failed_cases` `[]`. 6.1's suite
  `status` set becomes `"pass|fail|skipped-missing|timeout|infra|not-run"`; `log` is always null for `not-run`, may be
  null for `infra` (for example an evidence write failure, 16.5 `Err(Io)`, where no log could be written; v7.4 r5,
  review PT-01-26 nit 3), and is an object for every other status. `not-run` changes nothing in the gate status (the suite that ended the gate already decides it). The
  failed-toolchain case keeps `suites = []` (4.5: no suite was ever going to run). Test (PT-12): a gate whose second
  of three suites ends `infra` lists the third as `not-run`. Mutant: omitting not-run suites (caught). PT-34's
  readers accept the new value, and that reader patch merges no later than PT-12's writer (X01 order note; v7.4 r5,
  nit 2; 16.10 D1, enum values).
- **PT-38-10 F1, F5.** 6.4: a `test_ctest_*` suite may have one `[[c_only]]` entry, which is not a repeat;
  `case-map.toml` on main keeps `test_ctest_runner`. The runner self-test discards inner stderr (`/dev/null`).
- **PT-34-2.** Lock `post-<job-id>` in 8.2 (table and order); `show` ancestry per 16.10 D3 (mirror `main` or
  `--candidate`, never `W/src` `HEAD`; a spawn failure or timeout is null plus the warning).

## Changelog

- **#478 and #481 (owner-approved 2026-12-05).** Specify browser and desktop qualification manifests,
  managed runner observations and collector receipts (§§6.9, 9.4.9, 16.8), and resolve Mesa preparation
  and the live compiler replay caller (§§4.4, 6.4, 8.4, 15.2).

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
- 2026-12-03, v7.3 (PT-01-11; revision 2 PT-01-13, on v7.2 revision 3): **PT-40-1:** 4.17 `nvos catalog generate`
  in three stages, a pinned input snapshot `tmp/nvos-inputs/<digest>/` named by the checked-in `windrivers2/nvos/inputs.manifest` (`nvos inputs
  import/verify/list`), the checked-in `catalog-overrides.json` with unknown, stale and redundant-entry validation,
  `--adopt`, a one-time canonical rewrite of `catalog.json`, the output `nvos.catalog/1` and its exit table (3.1, 3.2,
  4.14, 5.2, 8.2, 8.3 a, 8.4). **PT-12-1:** toolchains verified as units in the gate step `toolchain-verify`; a
  `failed` toolchain is infra (4) with no suites run; `skipped-missing` only with `skip_reason` (4.5, 6.1);
  `default-unchanged` is `compare-unavailable` until PT-10 fills the hook. **PT-15:** toolchain executables are
  validated through `Verified::program` (4.4). **PT-20-4 review:** gate suites `inventory-live` and
  `offline-goals`, the umd-sweep inputs from the toolchain, and `d3dcompiler_47.dll` in the toolchain (4.4, 6.4).
  **Revision 2:** 8.3 a `mirror` `intent` skipped while a `work start` reservation is live (review PT-15-4 note 3);
  the coordinator answers to the five v7.3 questions written into 4.5, 4.17, 6.4 and 15.2 (none open). 14 updated.
- 2026-12-04, v7.3 revision 3 (PT-01-14, on v7.3 revision 2 rebased onto main `1663736a7`): review PT-01-13 R1–R7
  and N1–N11 (4.17 overrides `move` and API creation by `scope`, adopt entry order and write order, import under
  `scheduler` with the PT-07 ledger sequence; 4.5 `rust` suites need the driver toolchain; 4.4 d3dcompiler sequencing
  before the first driver toolchain import and `Verified::program`/`open_inventory` as built; 6.4 `offline-goals`
  deadlines and statuses; 8.2/8.3 a `nvos-inputs-partial`), plus PT-31-2 (9.4.4 provider exits, infra kind
  `ringlog-failed`, hook callers), PT-39-1 item 7 (suite naming) and notes, PT-34-1 (`result diff`, `result post`
  output, post record and retry, comment formatting), PT-22-1 (`serve` framing, `serve stop`, SIGTERM, slot record
  keys, durable `admission-wait`, heavy-step admission, cancel commit point) and the 8.3 recovery `mirror` rule for
  PT-15 (3.2, 4.0, 4.1, 4.10, 4.13, 4.16, 6.1, 7.3, 8.6, 9.7); 14 rows; 15.2 O1–O2.
- 2026-12-04, v7.3 revision 4: after review PT-15-5. F1: the Wine stop of 3.3 step 3 and 8.3 b is judged by an
  observable post-condition (no process carries the job's `WINEPREFIX`, found by a `/proc` scan), not by the
  `wineserver -k` exit status; on Wine 11.0 exit 1 means "no server reachable" (measured: never started, already
  exited, or reached through another `TMPDIR`); no live process means no `-k` and no toolchain; a failed stop ends
  the job entry with `failed`, `keep = true` and a `detail` (new ledger field) after one recovery attempt, so recovery
  never loops (8.3 b "Wine stop", 3.2, 3.3). F3: an uncleaned job directory is a toolchain reference for `gc` (4.14
  item 8); a toolchain that no longer verifies is the `toolchain-unverified` cause of that outcome. F4: 4.4 rule 1
  names inventory-only verification and both signatures as built. F5, as corrected by the coordinator from review
  PT-07-4 finding 4: `program()` accepts a recorded `..` target (byte-equal to its `link` line) resolved against the
  physical prefix, within the allowed roots, and PT-07's import checks every `PROGRAMS` chain with that same resolver
  (4.4 rule 2). PT-07-4 review finding 5: `x86_64-w64-mingw32-ar` in the 4.4 program list. `steps.jsonl` end line
  field `exit_code` (3.3). 14 rows PT-07, PT-15, PT-33; 15.2 O3.
- 2026-12-04, v7.3 revision 5 (PT-01-16): coordinator decision on 15.2 O3: `rounds recover --retry <job-id>` (4.16,
  5.2, 4.0, 3.2 `detail.retries`, 3.3 ledger sequence, 8.3 b, 13.1); PT-13-1: declared cases are `c-tests` IDs run
  by full `test-c` trials, `no-result` with `detail` and `mutants[].test_status` (6.1, 6.8); PT-16-1: legacy queue
  close-out rule without an importer and the submit commit format (4.6), empty diff refused and `patch_id` defined
  (4.6, 4.8, 6.5), `rounds queue refs` (4.10, 5.2); 14 rows PT-13, PT-15, PT-16, PT-17; 15.2 O3 closed.
- 2026-12-04, v7.3 revision 6 (PT-01-17): review PT-01-16 F1–F7 and N1–N10: the Wine-stop step names and the job's
  current journal (3.3, 4.16 steps 5–6, 8.3 b case 1 and step 5) with the case 2 kill-point test; `gc` keeps the run
  directory of every existing job directory (4.14 item 2); `rounds.status/1` `attention`, the 4.0 exit-70 exception
  and the `result show` refusal of a kept job (4.16, 4.0, 7.2); 15.2 O1 and O2 recorded as answered by the
  coordinator (01:40Z); the 8.3 b Wine-stop block moved after case 4 step 5; Wine-stop and `recover --retry` rows in
  8.4 and the `serve stop`/`queue refs` lock statements (8.2); `recover` not exposed over MCP and its role
  "coordinator, owner" (4.16); nits in 3.3, 4.4, 4.6, 6.8, 8.3 b, 8.6, 14. Coordinator decisions: allocated-space job
  limit (7.1, 8.7; PT-12-2 F4), `grep`, `tail`, `realpath`, `spirv-as` and host `as` pinned after a recipe scan
  (4.4; PT-12-2 F5), the 8.3 b Wine stop after gate Wine suites (3.3, 6.4; PT-12-2 F1), no admission for a build
  cache hit (4.3, 6.1, 8.2, 8.6; PT-09-1), verified toolchain programs in the replay and ISO steps (4.3, 6.2;
  PT-08-2 F3), the minimum `[toolchain]` keys and the refusals of `toolchain verify` without a name (4.4; PT-08-2 F5),
  `repro.reason`/`reason_detail` and the stale `repro/` rule (6.1, 6.2 item 5; PT-08-2 F2), `regex-syntax` only as a
  transitive dependency of `regex` (1.4; PT-23-4 finding 2), `exit_line_ok` by the EXIT line alone (6.9; PT-23-4
  finding 3), `ROUNDS_BUILD_SCRATCH` (8.5; PT-07-5 nit 5). 14 rows PT-07, PT-08, PT-09, PT-12, PT-13, PT-15, PT-22,
  PT-23, PT-33; 15.2 has nothing open.
- 2026-12-04, v7.3 revision 7 (PT-01-18): review PT-01-17 R1–R4 with the coordinator decisions: one Wine prefix
  and `TMPDIR` per job, gate Wine suites sequential with the 8.3 b stop after each (3.3, 4.5, 6.4; R1); the build
  cache hit narrowed to a plain build without `--verify-repro`, `--compare` and every compile admitted,
  `repro-main-default` admitted (4.3, 4.16, 6.1, 8.2, 8.6; R2); `repro.reason` when the proof runs and `rsds` for an
  unsigned-SYS byte outside the GUID, value set unchanged (6.1, 6.2 item 5; R3); `timeout`, `spirv-val` and
  `x86_64-w64-mingw32-dlltool` pinned, recipe scan scope and method (4.4, 6.4; R4). Nits N1–N7 (6.9, 14 PT-20, 7.2,
  4.0, 8.5, 8.3 b, 4.16 `status`, 8.4). PT-10-1: profiles compared only on both sides, `compare_unmatched` and
  `default_unchanged.candidate_only_profiles` (4.3, 4.5, 6.1, 6.8). PT-09-1 review finding 4: `--no-wait` without
  `serve` refused (2), a cache hit included (4.0, 4.16). The revision-6 entries above keep their wording; revision
  7 supersedes them where they differ. 14 rows PT-07, PT-08, PT-09, PT-10, PT-12, PT-20, PT-22; 15.2 has nothing
  open.
- 2026-12-04, v7.3 revision 8 (PT-01-19): review PT-01-18 F1, F2 and N1–N5 with the coordinator decisions, and two
  pending contract questions. F1: fixed build-side directories `scratch/verify/` (second `--verify-repro` build) and
  `scratch/compare/{base,candidate}/` (compare and `default-unchanged` builds), distinct from the 6.2 proof
  directory `scratch/repro/`; every build of a job uses the job's one Wine prefix and Wine `TMPDIR`, runs
  sequentially with the 8.3 b Wine stop after each build; job-end stop, recovery and `recover --retry` stay
  single-path (3.3, 4.3, 4.5, 6.2 item 5, 6.4, 8.5 `HOME`, `TMPDIR`, `WINEPREFIX`, `ROUNDS_BUILD_SCRATCH`). F2:
  PT-07-6 (`a32272b5b`) pinned five programs, PT-07-7 adds `timeout`, `spirv-val` and
  `x86_64-w64-mingw32-dlltool` before the one driver toolchain import (4.4, 14 PT-07, 15.2). N1 `--compare` usage
  default (4.3); N2 masked-set files present on both sides (6.1, 6.2 item 5); N3 the `status` `LOCK_NB` test is
  transient and harmless (4.16); N4 the `--no-wait` check follows argument parsing and the role check (4.0); N5
  heavy-step admission of a compile without `artifact-<key>` (4.3, 8.2, 8.6). PT-06-3 review F1: a key registered
  with a different tree or profile is `internal` (70), registry corruption read by the reader is `infra` (4) (2.3,
  4.1). PT-18-4 review F4: the reaper's first phase scans for the full 10 s, and an empty environ is never
  "absent" within it (9.8 step 4). 14 rows PT-06, PT-07, PT-08, PT-09, PT-10, PT-18; 15.2 has nothing open.
- 2026-12-04, v7.3 revision 9 (PT-01-20): review PT-01-19 F1–F4 and N1–N4 with the coordinator decisions, review
  PT-08-3 nit 4 and the PT-33-1 contract questions. F1: the build view binds the job's `scratch/` for every build
  side and `--chdir <side>/src/windrivers2` names the side (4.4, 8.3 b). F2: a plain build and the first
  `--verify-repro` build use `scratch/`; every `--compare` and `default-unchanged` build is a compare side, also
  as the job's first or only build (unpublished base key: base side first; published: candidate side only); the
  full list of side paths; side directories removed between compared profiles; `CCACHE_TEMPDIR` is the job's
  (3.3, 4.3, 6.2 item 5, 8.5). F3: a failed Wine stop after a build ends the job `infra` (4), no further build
  starts, the prefix stays for the job-end stop and `recover --retry`; in a gate as after a failed Wine suite stop
  (3.3, 4.3, 8.4). F4: `--verify-repro` side A publishes or abandons its partial and releases `artifact-<key>`
  before side B's admission, independent of the repro outcome; the 8.2 re-check does not apply and both sides
  always compile (4.3, 8.2). N1 wording of the allocation failures (2.3); N2 main `4385e9f46` (2.3); N3 15.2
  heading and the revision 8 and 9 decision lists; N4 the reaper's second mutant and a persisting scan failure
  (9.8 step 4). PT-08-3 nit 4: `replay-mismatch` covers differing keys, recipes and build identities, and the replay
  calls the multicalls' library entry points in-process with the `Verified` handle (6.2 items 2 and 5); reason
  values unchanged. PT-33-1: "recent" caller jobs, the `card-done` line shape, the per-card boundary for later Done
  cycles, and a lock-free (but `ledger` for the audit line), recovery-free, write-free dry run and `--report` (3.2,
  4.14). 14 rows PT-07, PT-08, PT-09, PT-10, PT-18, PT-33; 15.2 has nothing open.
- 2026-12-04, v7.3 revision 10 (PT-01-21): review PT-01-20 F1–F3 and N1–N5. F1 (coordinator decision: the
  reviewer's proposal): the `card-done` line gets the field `boundary`, the highest ledger `seq` noted before the
  board read that saw the card Done; `gc --apply` reads the board holding no lock, then takes `scheduler` for
  recovery, the plan, its `card-done` lines and the `removing` lines and removals of the local paths under `tmp/`
  (ref and toolchain `removing` lines only under `mirror`, after a re-read of jobs, queue and gate pointers, and
  `toolchain`; revision 11, review PT-01-21 F1), and releases it before
  ref removals, snapshot removals through `rounds host`, the toolchain batch and the mirror maintenance; an entry
  appended after the boundary is never removed in that pass; new test and mutant (3.2, 4.14). F2: keys and build
  identities are checked before any step is replayed, recipes are compared after both sides have replayed, and a
  replay step that fails before that comparison is `replay-failed` (6.2 item 5). F3: the dry run and `--report`
  take no lock but `ledger` for their `audit.jsonl` line and never `scheduler`; only `gc --apply` writes
  `state/cards/` (3.2, 4.14). N1: side A's publish and `artifact-<key>` release precede its Wine stop; the
  after-build and gate-suite stops are named `wineserver -k` (3.3, 4.3). N2: `infra` (4) is the result's status
  and the process exit follows 3.3 step 3; the `compare` block keeps the profiles recorded before a failed stop
  (4.3). N3: the replayed argv has paths below the side's `stage/` moved to `repro/stage/` (6.2 item 2). N4:
  `gc --apply --report` is refused (64) (4.14). N5: `evidence/build/compare-<profile>-{base,candidate}.log` (4.3,
  7.1). No command, field, exit code or reason is renamed; `boundary` is the only new field. 14 rows PT-08,
  PT-09, PT-10, PT-33; 15.2 has nothing open.
- 2026-12-04, v7.3 revision 11 (PT-01-22): review PT-01-21 F1, F2, N1, N3 and N4. F1: under `scheduler`,
  `gc --apply` appends `removing` lines only for the local paths under `tmp/` it removes there, never for a
  toolchain; a WIP ref's `removing` line is appended under `mirror` after `tmp/jobs/`, `state/queue/` and
  `state/gate/` are read again (a ref whose tree a job, a queued job or a gate pointer now names is kept), a
  toolchain's under `toolchain` after the item 8 read, and none while `toolchain` is held, so rule (a) of 8.3 completes
  only removals decided under their own lock; two tests and two mutants (4.14). F2: the 15.2 revision 9 PT-33-1
  bullet names the `boundary` field, not the `card-done` line's `seq` (15.2). N1: test and mutant for an entry
  created during the board read (4.14). N3: the 8.4 Wine-stop row names `infra` (4) as the result's status (8.4). N4: a
  `--verify-repro` job whose stop after side A fails has `repro` null (4.3). N2 and N5 deferred to v7.4 (15.2). No
  command, field, exit code or reason is added or renamed. 14 row PT-33; 15.2 has nothing open for v7.3.
- 2026-12-04, v7.4 revision 1 (PT-01-23, on main `c2232b307`): new section 16 with one-line pointers in 1.1, 2.1,
  4.4, 4.5, 4.11, 4.12, 4.14, 6.1, 6.3, 6.4, 8.2, 9.8 and 10.1. **PT-29-1:** recipe schema
  `rounds.base-recipe/1` (TOML keys, canonical JSON, `recipe_sha256`), set-versus-checked pins, Windows build
  granularity (`CurrentBuild`, optional UBR), recorded update settings, runner tool ID chosen by the coordinator,
  `base.json` fields, legacy bases recorded, `rounds.base-list/1` with host `base list`, host
  `slot define --slot <slot>` and `base build --recipe-json` (16.1). **PT-27-1:** attempt classes per host outcome
  and shut-off reason, `start-<a>/` evidence names, event `evidence`/`detail.files`, `boot.json` and the `host-step`
  recovery (16.2). **PT-33-2 and the r11 gap:** largest `boundary`, `artifact_keys` and `artifact-<key>` `LOCK_NB`,
  `main-moved`, ref deletion and toolchain rename under `scheduler`, `tree-check` with infra event `tree-removed`,
  the `Board` trait and `T3KbBoard`, side B log `verify-<profile>-b.log` (16.3). **PT-12-3 review a–f:** host C
  toolchain and host-test programs pinned in the driver toolchain, private `/tmp`, in-view completeness step,
  `osvgpu-xrun` with Xvfb for `test-gl-*`, `VULKAN_FIXTURE_COMPILER_DIR` staging, `d3dcompiler/` stays PT-07's,
  free `job::wine_stop` (16.4). **PT-10-2:** hook signature and dispatcher table, suite status `infra` (16.5).
  **PT-11-1:** null rules, bound files, `binding.json`, `--candidate` (16.6). **PT-18-6:** recorder exits 125/127,
  `scan_failed`, full-window `SIGKILL` phase (16.7). **Smaller:** key scope within `W` (PT-09-2), import digests
  not reproducible (PT-07-8), collectors deferred to PT-21 with the interim decision (PT-35-1), cargo lint table and
  manifest-warning check (PT-23-6) (16.8). Impact per card in 16.9; 15.2 has one owner question (Q1).
- 2026-12-04, v7.4 revision 2 (PT-01-24, on base `c2232b307`; DESIGN.md is unchanged on main `ad9b7b2e2`): review
  PT-01-23 B1–B5, S1–S5, nits 1–11, and the coordinator additions from PT-12-4. **B1:** host `child start` step limit
  1,080 s (`agent_timeout_s` + 180 s, host refuses `agent_timeout_s` above 900), timeout row with SSH close, status
  check and hard stop (8.4, 16.2). **B2:** `data.start.cleanup` (`kept-running`, `tpm-stopped`, `destroyed`, `left`,
  `failed`) mapped from the deployed cleanup branches; classification keyed on `(exit, cleanup, reason)`; `destroyed`
  and null `data.start` rows (16.2). **B3:** `child start --job --attempt`, `slot define --slot --job`, job-ID
  refusal and the `evidence` ledger lines on first write (10.1, 16.1, 16.2). **B4:** the runner is staged by `put` at
  `/mnt/vgpu/inputs/runner/<tool-id>/rounds-runner.exe` (ledger kind `input`, outside `slots/c00/`); the base build's
  guest steps run over QGA with explicit argv, limits and accepted exits (runner bootstrap, balloon, `HiberbootEnabled`,
  tidy subset), Authenticode checks replaced by the ISO digest; the base gate runs through the c00 runner channel
  (3.4, 10.1, 16.1). **B5:** `S(P)` re-reads an empty environ for up to 1 s, still empty = not a carrier; recovery's
  marker scan keeps its single scan; the reaper keeps the full `SIGKILL` window (8.3 b, 16.7). **S1 / PT-12-4:**
  `stop_job_wine(state, job_id, digest) -> io::Result<WineStop>` over main's `stop_wine`; `HookError::WineStop(WineStop)`
  (16.4 f, 16.5). **S2:** bound files from the `AddReg=` sections plus `ICD.library_path` (16.6). **S3:** parent rule,
  `base.json.gate`, mdev refusal, absent registry values (16.1). **S4:** coordinator decisions written (15.2, 16.8).
  **S5:** `mirror` held through the prune, `main-moved` line and `main_moved` field, `tree-check` only for jobs naming a
  tree, `artifact_keys` in `job.json` (3.3, 16.3). **PT-12-4 (b):** four capture validators native-only (16.4 g).
  **Q1 (pending owner confirmation):** registry pins without `value` are recorded by the first build and checked
  against the parent's record by every later build; never set (16.1). Nits: CurrentBuild parsed as decimal,
  screenshot MIME naming, "a live build", 9.8 deadline-scan wording, `.removing-*` naming, lint patterns, tmpfs
  memory, step 4's DLL paths, triage row 16 citation (handoff), wording. 16.9 lists the impact per card.
- 2026-12-04, v7.4 revision 3 (PT-01-25, on base `c2232b307`; DESIGN.md is unchanged on main `494437ee0`): review
  PT-01-24 A1–A3, S1–S7 and nits 1–8, the PT-34-1 review questions D1–D9 and the PT-22-1 review questions D1–D11.
  **A1:** `base build` needs all four slots c01–c04 idle and shut off; the scheduler leases all four to the base job;
  the host keeps `ledger.lock` for the whole build as deployed, named as an exception to 10.1 "Locks"; first-live-use
  step 4 updated; new-tool `evidence/jobs/*` entries break the old tool's `round open` (`KeyError('round')`), accepted
  only under D9's no coexistence (3.4, 4.12, 10.1, 10.2, 16.1). **A2:** a failed `guest-file-open` in
  `balloon-locate` is a miss when `guest-ping` succeeds (16.1). **A3:** the Edi capacity refusal is exit 2 with
  `data.admission`; 16.2 splits the exit-2 row (capacity: not an attempt, wait in place; other: `infra`) (8.6, 10.1,
  16.2). **S1:** empty `inputs/…` and `evidence/jobs/` directories removed under `ledger.lock`. **S2:** runner inputs
  released when no pending build names them. **S3:** aiswarm `base` block restated with nullable `base_id` and
  `components`, `gate.result` `fail` and `mismatches`, and the host exit-1 mapping (6.1, 16.1). **S4:** `virsh
  start`/TPM-check failures carry `data.start` (16.2). **S5:** host exit 64, mapped to `internal` on aiswarm;
  `--attempt` outside `1..3` is 64 (10.1). **S6:** Q1 marked pending owner confirmation in 15.2 and 16.1. **S7:**
  status line. Nits: argv quotes, `balloon-unregister` query limit, normal-case step limit, one shared 1 s `S(P)`
  window per scan, `mirror` released before the toolchain phase, 4.11 pointer, 16.4 (g) reason. **PT-34-1 (16.10):**
  strict readers, lenient for `rounds.host/1` and board replies (D1); no `board=`, `board` must be `thread`, new
  `[board] board_id` checked against every reply, proving read before each post, write recordings on a scratch card
  (D2); ancestry null with a warning (D3); envelope listed order, kind blocks code-point order (D4); exit table for
  `result show|verify|diff|post` and the exit-3 error document (D5); rehearsal identity by `(st_dev, st_ino)` and
  `post` refused there (D6); `Option<f64>` admission numbers, PT-15 (D7); `ringlog-failed` stands, PT-31 fixes (D8);
  `--help` order (D9). **PT-22-1 (16.11):** lease at admission in one `scheduler` decision; the r11 contradiction
  (4.9 artifact before lease vs 8.6 `no-slot`) removed in 4.9 and 8.2 (D2); Edi refusal after admission waits in
  place, no Edi call under `scheduler` (D3); `queue_seq` (D4); strict head of line with a pinned-slot exception
  (D6); one CPU sample per pass outside `scheduler` and the shared `state/recent-admissions.json` (D7); custody read
  in every lease decision; element shapes (D1); cancellation line and `cancel` marker for every job (D5); per-item
  malformed state (D8); slot states after a job (D9); `queue_position` (D10); connection threads (D11). New names:
  `rounds.recent/1`, `queue_seq`, `queue_seq_next`, `board_id`, `tmp/jobs/<job>/cancel`, the audit field
  `cancelled`, host exit 64, host `data.admission`, `data.build.pins`. 16.9 lists the impact per card; 15.2 keeps
  Q1 open (pending owner confirmation) and one coordinator action (the scratch card).
- 2026-12-04, v7.4 revision 4 (PT-01-26, card #443, on base `c2232b307`; DESIGN.md is unchanged on main
  `447fbe562`): review PT-01-25 B1–B4, S1–S5, nits 1–7; PT-38-10 F1, F5; PT-34-2 (lock, ancestry); PT-12 F12, F14.
  **B1:** readers accept unknown fields and use stated defaults for absent optional fields; refuse type errors,
  missing required fields, out-of-enum values, unknown majors; documents survive `self install`; defaults listed
  (`queue_seq`, `queue_seq_next`, `scan_failed`, `artifact_keys`, `admitted_slot_states`) (6, 3.2, 16.10 D1).
  **B2:** `base build --no-wait` queues and slots drain to it; without `--no-wait` it is refused (2) unless admitted
  at once (4.12, 16.11 D2, D6). **B3:** "leasable" = `free` or `needs-reset` (r5 wording: a holder that uses the guest resets first; `child stop`,
  `slot define` and `base` lease without reset),
  used in 4.9 step 1, 4.12, D2, D6, D9; `child start`/`runner-check` reset first; D9 keeps a slot's admission state
  unless the job reset it, so `base` no longer frees `needs-reset` slots (new `job.json` field
  `admitted_slot_states`). **B4:** 7.2 stands; D5 gets a "kept" row (2, all four commands); the pending `state` set
  is unchanged. **S1:** head of line per resource class (slotless jobs pass `no-slot`); in-process jobs ordered after
  the queue while `serve` runs, refusal text `wanted by waiting job <job-id>` (16.11 D2, D6). **S2:** 5.1 says
  reads are checked and writes preceded by a proving read; the old argv bullet marked superseded. **S3:** host exit 2
  during `base build` → `infra` `host-command-failed` (16.11 D12). **S4:** running cancel under `scheduler` with a
  live check; every job end takes `scheduler` before removing `tmp/jobs/<job>/`; `refused: <job-id> finished`
  (16.11 D5). **S5:** `admission-wait` `step` `child-start#<a>`; no aiswarm heavy-step check on that retry (16.11
  D3). Nits: `queue_seq_next` fallback 1 + max and old files first (1); reversed fixed IDs in the D4 test (2);
  `balloon-locate` probes every letter, stops per letter at its first hit, 67 opens/66 pings (3); stale-sample
  heavy-step refusal `cpu`, `recent` `step` `"admission"` (4); `attention` `id`/`path` for `slot` and `audit` (5);
  `gc` during a base build ends 4 and retries next day (6); D6 `post` refusal ordered after 64 (7). **PT-38-10:**
  one `[[c_only]]` entry allowed for a `test_ctest_*` suite (F1); inner stderr to `/dev/null` (F5) (6.4).
  **PT-34-2:** lock `post-<job-id>` (8.2, 240 s, exit 4 `post-lock`, order before `ledger`); ancestry never from
  `W/src` `HEAD`, spawn failure → null (16.10 D3). **PT-12 F12:** pointer after `result.json`, bad pointer = miss,
  no cache lock (4.5); **F14:** suite status `not-run`, `log` null (6.1, 16.12). New names: `admitted_slot_states`,
  suite status `not-run`, lock `post-<job-id>`, `base build --no-wait`, refusal texts `slot <slot> is wanted by
  waiting job <job-id>`, `admission <reason>`, `<job-id> finished`, error `detail.step` `post-lock`, step
  `child-reset`. Q1 stays pending owner confirmation.
- 2026-12-04, v7.4 revision 5 (PT-01-27, card #443, on base `c2232b307`; DESIGN.md is unchanged on main
  `aab927e5c`): review PT-01-26 B1, B2, S1–S3, nits 1–6; PT-09-4 review F1; PT-07-10 review N3. **B1:** the
  baseline for "required" is this contract at v7.4 revision 5; later fields within a major are optional with a
  stated default; an absent optional object is absent, never `{}`; defaults listed, including ledger
  `detail.retries` and `card-done` `boundary` absent → 0 and `admitted_slot_states` absent = unknown (6, 16.10
  D1). **B2:** the job's end step 1 (status decision) runs under `scheduler` and checks the cancel marker; the
  cancel's live check is `job.lock` held and `tmp/jobs/<job>/job.json` present and not `done:*`; the r4
  parenthetical that conceded a late cancel is removed and the test has three hook points (3.3, 16.11 D5). **S1:**
  in-process `child stop` is never ordered against the queue; a host exit 2 of `base build` returns each slot to
  its admission state (4.12, 16.11 D2, D6, D9, D12). **S2:** "leasable" defined once with "lease with reset" and
  "lease without reset" (4.9, 4.12, 15.2, 16.11 D2). **S3:** 16.2 capacity row `step` `child-start#<a>`. Nits:
  D1 lists `admitted_slot_states` (1); `not-run` reader merges no later than its writer, X01 order note (2, 15.2,
  16.10 D1, 16.12); suite `log` may be null for `infra` (3, 6.1, 16.12); `serve` post retries on a worker thread
  with `post-<job-id>` `LOCK_NB` (4, 4.13, 8.2); in-process waiters keep a `queue_seq` taken at their first refusal
  (5, 16.11 D2); 4.12 points to D2's three refusal texts, `base` names the first refused of c01..c04 (6).
  **PT-09-4 F1:** a toolchain mismatch after a build job exists ends `infra` (4) with `toolchain-unverified` and a
  `refused:` summary; before the job exists it stays refused (2); a `--verify-repro` side B compile error is
  `infra` (4.3, 8.4, 6.1). **PT-07-10 N3:** the 8.4 limits are code constants; `config/timeouts.toml` is removed
  from 1.1, 1.6 and 4.5. New names: `toolchain-unverified` `detail {toolchain, path, message}` for build jobs,
  summary `refused: toolchain <digest> unverified: <message>`. Q1 stays pending owner confirmation.
- 2026-12-04, v7.4 revision 6 (PT-01-28, card #443, on base `c2232b307`; DESIGN.md is unchanged on main
  `0412b06ee`): review PT-01-27 S1, S2, nits 1–7. **S1:** a job's end steps 1 and 5 wait for `scheduler` without
  the 30 s limit (retried; end step 1 logs each retry); no deadlock, because the job then holds only its own
  `slot-<slot>` locks, which nothing waits for; 40 s hook test and mutant (3.3, 8.2, 8.3, 16.11 D5). **S2:** the
  in-process waiter's `queue_seq` is a local ordering only; the "cannot be starved" claim is withdrawn, D2 agrees
  with 4.12, `--no-wait` gives a fair queue position, a tie with a queue file goes after it, and the D2 test uses
  the non-dispatching listener (16.11 D2). Nits: at most one `cancelled`, and the cancel-line claim is limited to
  jobs that reach end step 1 (1, D5); "its own `slot-<slot>` locks" (2, D5, 16.9); the 8.4 `toolchain verify` row
  gives the `unverified:` summary form (3); `build.repro` null after `toolchain-unverified` before side B and
  after a side B compile error, which adds no infra event (4, 4.3); in-process `child stop` refusal texts (5, D2);
  15.2 headings (6); `rounds.toml` intervals are not 8.4 limits (7, 8.4). No new names. Q1 stays pending owner
  confirmation.
- 2026-12-04, v7.4 revision 7 (PT-01-29, card #443, on base `fb54c5065`): review PT-01-28 nits 1–4, PT-09-5 review
  F1/F2 and PT-15-9's open question. **Nit 1:** `steps.jsonl` note lines (`op` `admission`, PT-09-5's form, and
  `retry` with step `end-1-scheduler`, PT-15-9's form) neither open nor close a step and are skipped by 8.3 b case 4
  step 1 and every step reader (3.3, 8.3, 8.6, D5). **Nit 2:** the no-deadlock sentence names `job.lock` and
  `serve` and points recovery's limits at 8.3 b/f (D5). **Nit 3:** the in-process waiter defers in D4 dispatch
  order, priority first (D2). **Nit 4:** the D2 test frees memory for one build only. **PT-09-5 F2:** the `build`
  block's `artifact` is nullable, null when no artifact was published or reused (a compile-error `fail`), never `{}`
  outside `infra`; **F1:** build logs are evidence `kind` `log` (6.1). **PT-15-9:** `tree-check` also checks a
  non-null `inputs.base_tree` (16.3). Builder rows in 16.9 r7. New names: note ops `admission`, `retry`; step
  `end-1-scheduler`. Q1 stays pending owner confirmation.
- 2026-12-04, v7.4 revision 8 (PT-01-30, card #443, on base `ab4cf6552`): review PT-01-29 S1 and nits 1–5. **S1**
  (coordinator decision): 6.1 "Run status" replaces "the run status is the worst test status": `pass`, `fail` and
  `invalid` equal the verdict status (worst test, raised to `invalid` by a bad binding); `infra` and `quarantined`
  are set by the job (cancel, recovery, other infra events after tests ran) and may carry tests with any recorded
  status, `pass` included; the reader keeps exactly the listed checks; the same holds for other kinds (6.1, D5).
  **Nit 1:** `artifact` is `{…} | null` in the 6.1 block. **Nit 2:** reader-before-writer extended to nullability,
  with the X01 order note for `build.artifact` (15.2, 16.10 D1). **Nit 3:** "candidate validation" defined, and
  `artifact` in a `--compare` job is the first `compare[]` entry's base-side artifact or null (6.1). **Nit 4:** the
  3.3 journal reader list names 16.11 D1's `queue list` `step`; 8.3 b case 4 step 3 skips note lines. **Nit 5:**
  4.14's ref keep rule counts a queued or live job's `inputs.base_tree`. Builder rows in 16.9 r8 (PT-34 owns the
  `validate_run` change unless PT-29-4 lands it first). No new field, enum, command or file names ("verdict status" is a
  prose term). Q1 stays pending owner confirmation.
- 2026-12-04, v7.4 revision 9 (PT-01-31, card #443, on base `35e93c9f2`): review PT-01-30 nits 1–4 and PT-34-4 review
  F4. **Nit 1:** 4.13 `post`'s binding refusal names the check-2 exception (6.1, 6.3, 16.6). **Nit 2:** the 16.9 r8
  PT-34 ownership note covers check 1 and its tests only; check 2 stays with PT-34 (PT-34-5); "lands" means merged
  by X01. **Nit 3:** 6.1 "the `build` block has no status check" now names the `{}`-only-for-`infra` rule. **Nit 4:**
  candidate validation is narrowed to missing, non-regular, unparsable or invalid files; an I/O error reading an
  existing file is `infra` (PT-09-5 review N2). **PT-34-4 F4:** `result show`/`diff` `--candidate` takes a commit
  (40-hex, `main` or a queue ref), not a 4.0 tree argument; a path is 64, so no display command pushes a WIP ref; a
  non-commit ID and a result without `inputs.commit` give null plus the warning (16.6); 4.13's grammar lists
  `--candidate`. Builder rows in 16.9 r9. No new field, enum, command, exit code or file names. Q1 stays pending owner
  confirmation.
- 2026-12-04, v7.4 revision 10 (PT-01-33, card #443, on base `4293b9f54`): the PT-01-32 ruling and review PT-01-31
  (S1, S2, nits 1–4). **Ruling Q2:** job end step 5 takes `scheduler` once (no limit) and, inside that hold, writes the
  slot records, closes the job's `slot-<slot>` locks and removes `tmp/jobs/<job>/` (3.3 step 5, 8.2 `slot-<slot>`,
  16.11 D5 with two tests and mutants). **Q1:** a kept run's non-null `inputs.base_tree` keeps its WIP ref (4.14 item
  6, 16.3). **Q3:** a job whose creation has not resolved its artifact keys writes no `artifact_keys` (unknown); queue-
  created jobs until 4.9 step 3 is wired (3.3 `job.json`, 16.3). **N3:** `mirror_missing` rejected; a missing mirror
  counts as a missing tree (16.3). **Mounts/N4/N5:** 16.3 "Removals and mounts" (fail-closed checks before `removing`
  and before deleting, stated host-namespace assumption). **S1:** 6.3 defines `tree_is_ancestor_of_candidate` by
  commit ancestry, as 16.6; 16.6 states that a rebased queue-ref commit is never an ancestor of `main`. **S2:** `diff`
  compares the stored blocks first, then annotates both sides against one candidate (4.13, 16.6). **Nit 1:** the 6.1
  I/O-error case adds no infra event, as a 4.3 side B compile error. **Nit 2:** the r9 PT-09 row targets the patch
  after PT-09-6; the r8 PT-09 row is annotated. **Nit 3:** 16.6 ancestry is not computed, and warns nothing, for a
  null binding. **Nit 4:** PT-34 usage and help golden say `<commit>`. 16.11 D7 names `admission::Recent` as the
  single reader and writer of `recent-admissions.json`. Builder rows in 16.9 r10 with the coordinator merge order
  (PT-15-11, then PT-22-5, then PT-33-5). No new field, enum, command, exit code or file names. Q1 stays pending owner
  confirmation.
- 2026-12-04, v7.4 revision 10, revised (PT-01-34, card #443, on base `4293b9f54`, cumulative with PT-01-33): review
  PT-01-33 and the coordinator decisions for PT-15-11. **B2:** end step 5's order inside its one `scheduler` hold is
  slot records, then the `slot-<slot>` close, then the removal of `tmp/jobs/<job>/`, then the release; the
  `end-5-locked` hook sits after the close and before the removal; D5 test 2 asserts the final records, the free
  `slot-<slot>`, the held `scheduler` and the job directory, and catches both mutants; D5 test 1 stays as a behaviour
  test with no mutant (3.3 step 5, 16.11 D5, 16.9 r10 PT-15). **B1:** 3.3 "Finish error with leased slots": a live
  job whose finish fails writes its slot records (`quarantined` or `needs-reset`, `lease_job` cleared) and closes its
  locks inside one `scheduler` hold, the one it holds already when the failure is inside end step 1 or 5; only a
  killed job leaves its records to recovery (3.3, 8.2, 16.11 D5); PT-29-5's tests stay; the r10 PT-15 row has two
  tests and four mutants and the PT-22 row keeps the path. **S1:** kept runs are read by the gc plan only; the
  re-read under `scheduler` and `mirror` reads no `tmp/runs/`, with the window stated (4.14 item 6, 16.3, r10 PT-33
  row). **Nits:** 6.3 and 16.6 cite 4.8 steps 1 and 3, and a queue-ref candidate is `true` only while the ref exists
  (1); the third r10 PT-34 test has `inputs.commit` null (2); 8.3 (a) and (b) note that a live end step 5 cannot
  overlap recovery (3); 3.3 step 5 says that recovered jobs run it inside the recovery hold (4); 16.3 says that a
  recovered job whose step-5 check refuses is left `internal` and the pass continues (5); the base PT-22 row's
  `artifact_keys` item is marked superseded (6). **r11 item (PT-34-5 review N4):** 7.3 omits the comment's second
  line for a null binding (no code change; noted in the r10 PT-34 row). No new field, enum, command, exit code or
  file names; `finish-error-locked` is a test hook name like `end-5-locked`. Q1 stays pending owner confirmation.
- 2026-12-04, v7.4 revision 10, revised again (PT-01-35, card #443, on base `4293b9f54`, cumulative with PT-01-34):
  review PT-01-34 and the coordinator decisions. **F1:** 3.3 "Finish error with leased slots" is relaxed: the job
  never waits for `scheduler` while holding it; a failure inside end step 1 or 5 writes the records and closes the
  locks inside the hold it has, or releases it and takes exactly one new hold for that write; the safety argument is
  stated (r10 PT-15 row; PT-15-11's release-then-retake conforms; no test distinguishes the two forms and none is
  needed). **F2:** the finish-error path has a wait-point hook `queue-error-before-slot-write` (after `scheduler` is
  held, before the first slot-record write) and keeps the after-close hook, renamed `queue-error-slot-unlocked`
  (formerly `finish-error-locked`), both test-only names taken from PT-15-11; test 2 forces the end step 4 failure by
  deleting a listed evidence file at the 3/4 pause and asserts at the wait point (`scheduler` held, slot `leased`,
  `slot-<slot>` held), with a fifth mutant (no hold). **Nits:** the pt22 kill table gains `("lease",
  "end-5-locked")` expecting `free`, and `killed_jobs_recover_at_transaction_boundaries` is unchanged (1); D9's
  "ended by recovery" → `needs-reset` applies only to a slot still leased to that job (2); a failed slot-record write
  leaves that record `leased` for the D8 sweep after the process exits (3.3, 8.2, 16.11 D5) (3); the 7.3 null-binding
  rule is tested by PT-34's `result_post_env.rs` with two mutants (4). No new field, enum, command, exit code or file
  names. Q1 stays pending owner confirmation.
- 2026-12-04, v7.4 revision 11 (PT-01-36, card #443, on base `6b379f792`): review PT-01-35. **S1:** after a failed
  slot-record write, recovery releases the `leased` record to the D9 state for the job's status, `quarantined` for a
  `quarantined` job and `needs-reset` otherwise, never `needs-reset` for a `quarantined` job (3.3 "Finish error with
  leased slots", 8.2 `slot-<slot>`, 16.11 D8, D9); main's `recover_released_slots` already does this; the r11 PT-15
  row adds a test and two mutants (owner PT-15-11, else PT-15-12). **N1:** D9's "still leased to that job" means the
  record names the job, or the job still holds the slot's `slot-lease` resource and the record has `lease_job` null.
  **N2:** D8 names both recovery release paths: the `slot-lease` hook for a job that still held that resource, and the
  released-slot pass after `result.json` is published for a job that had released it (a failed finish); until then
  the record stays `leased` (3.3, 8.2). **N3:** the r10 PT-15 finish-error test 2 pauses at `scratch-removed`, and
  the hooks on that path resume. **N4:** the r10 PT-34 `result_post_env.rs` per-test assertion is a line-prefix match
  (7.3 appends the reference part). No new field, enum, command, exit code or file names. Q1 stays pending owner
  confirmation.
- 2026-12-05, card #506 (owner-approved 2026-12-05): scheduler-signed child release permits (5.3) and an Edi-side
  Xid check before guest shutdown (8.8). Fix attempt 1 selects the JSON envelope in the forced host command (3.4).


- 2026-12-05, v7.4 amendment (FU-PT27, card #510, owner-approved 2026-12-05): §16.2 samples Xid before the
  readiness-timeout hard stop and quarantines on a new Xid.

## Errata 2026-12-04 (GATE-1)

- §6.4 step 4 uses absolute toolchain paths for `WINCC` and `WINCXX`, under `<toolchain>/bin/`.
- §12.3 item 10 requires the absolute `preserved` value to end in
  `tmp/migration-helpers/<sha256>/<basename>`. Read and hash the copy at that suffix under the gate root.
- §16.4(a) also pins `awk`, `git` and the `/usr/lib/git-core` directory.
- §16.4(b) includes these GL runtime paths under `/usr/lib/x86_64-linux-gnu/`:
  `libGL.so.1`, `libGLX.so.0`, `libGLX_mesa.so.0`, `libGLdispatch.so.0`, `libEGL.so.1`,
  `libEGL_mesa.so.0`, `libgbm.so.1`, `gbm/dri_gbm.so`, `dri/swrast_dri.so`,
  `libgallium-26.1.6-1.so`, `libvulkan.so.1`, `libXcomposite.so.1`, `libXi.so.6`,
  `libXrandr.so.2`, `libXxf86vm.so.1`, `libXrender.so.1` and `libXext.so.6`.
  Include `/usr/share/glvnd/egl_vendor.d` and `/usr/share/drirc.d`.

## Amendment 2026-12-05

- **PT-18, card #503 (owner-approved 2026-12-05).** §10.2 uses stable child identity and verifies the published backing disk.
