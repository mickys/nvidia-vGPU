# Historical gate comparison inputs

Use the repository and private index from the historical source replay.
The projection adds the [default profile](profiles.toml) at
`windrivers2/profiles.toml` with blob
`77d66777f31117d0d56f03dd7ee2f53cf55eda36`. Keep historical Makefiles,
test inputs and source paths so that the selected checks run against the
same code and test definitions. The comparison registry and toolchain are
out-of-tree inputs. This projection supports scoped comparison. The
modern full gate also requires the migration-era C suite, inventory,
manifests and Rust workspace.

From the rehearsal-plan checkout, materialize the profile in the private
replay Git store with `git --git-dir="$E/replay.git" hash-object -w
tools/rounds/rehearsal/profiles.toml`. For each original tree or commit in
the historical replay, run `git read-tree <object>` with that replay's
`GIT_DIR` and `GIT_INDEX_FILE`, then
`git update-index --add --cacheinfo 100644,77d66777f31117d0d56f03dd7ee2f53cf55eda36,windrivers2/profiles.toml`
and `git write-tree`. Use the staged base, staged candidate, historical
merge parent and historical merge commit in that order. Keep the original
tree IDs alongside these projected IDs. For #280 B, use A's staged tree
as B's staged base.

| Case | Projected staged base | Projected staged candidate | Projected merge parent | Projected historical merge |
|---|---|---|---|---|
| 29-r3 | `a3470fb49abfc6a896a592d2c9e65f21f66f9312` | `58e0760499ead2c6b00b11048647247c4f76f158` | `90e410223eabeec5351f5e9529ac14512fa5c8e0` | `564d0766f6baf304ac1caef4d576181ce08b2452` |
| 29-r4 | `564d0766f6baf304ac1caef4d576181ce08b2452` | `dce2c858b20836c8acc30a664cee07cc1b50fa76` | `3621b0a3847b5490255f494bf603ec1e74123dc6` | `fe4f6f82e1cdc911193bd16566ac0224f55d06ca` |
| 265 | `90e410223eabeec5351f5e9529ac14512fa5c8e0` | `0b2ac7be2878fe399e3be1992b36de7eb07cbfe2` | `fcc039909ca51363334223f23a6abc09839cb124` | `2cabd389f7806493d390fe34e91cd88ed3a3d676` |
| 147 | `564d0766f6baf304ac1caef4d576181ce08b2452` | `d0d1c538a8b1667be7b735687ec867483f6827c1` | `2cabd389f7806493d390fe34e91cd88ed3a3d676` | `3621b0a3847b5490255f494bf603ec1e74123dc6` |
| 280-A | `90e410223eabeec5351f5e9529ac14512fa5c8e0` | `7c86b4a82ec0b4017bfd37731914e36187657523` | `564d0766f6baf304ac1caef4d576181ce08b2452` | `57cb06e7f861f3f4859f22e4313567f5b549348a` |
| 280-B | `7c86b4a82ec0b4017bfd37731914e36187657523` | `e3252672c1c240aeb4507660049f70d224294a39` | `57cb06e7f861f3f4859f22e4313567f5b549348a` | `eb8ef703c94816fd3ba1ae93cb1a94db3bb09477` |
| 436 | `90e410223eabeec5351f5e9529ac14512fa5c8e0` | `3fd4bafb65756a82cbe1681eaa3b840f3a9dbf64` | `eb8ef703c94816fd3ba1ae93cb1a94db3bb09477` | `fcc039909ca51363334223f23a6abc09839cb124` |

For #29 r4, projecting the patch reapplied to the historical merge parent
produces `7f0a5b22828f7d6a08cfc327c0463fd07172ec0b`. Compared with
the projected historical merge, its only extra change is the
`test-wddm-present-pitch` prerequisite on `test`. Keep the staged and
reapplied trees for the historical aggregate that included present-pitch.
Run the projection of the merged aggregate and the targeted present-pitch
check separately.

For #265 adjusted, after reading the original staged base or staged
candidate, replace the extractor with
`git update-index --cacheinfo 100644,928cdb091acb8f771aff19b1cdf026b510725136,windrivers2/tests/extract_present_callbacks.py`
before writing the projected tree. The stock extractor blob is
`65b9e8dd86a8b78d51396643543709d24a8f9966` on both inputs. The replacement
comes from #29 r3 and requests the same unchanged production function
immediately before `destroy_allocation`, matching the retained #265
adjustment in the generated include. The adjusted projected base is
`8cc0859f760add0b0c1d1a7c6b70a9d36abb2238` and the adjusted projected
candidate is `7cdcde57a12868b62fff8db39f550a7265a6ea1d`. The #265
historical merge already carries the adjusted extractor through #29 r3.
Use the staged pair for the stock failure and the adjusted pair for the
adjusted pass.

## Gate registry and verdicts

Use one private installed-shaped tool copy per comparison configuration,
with the rehearsal root under its `tmp/rehearsal/`. Its
`config/gate.toml` uses schema 1 and the named make suite from
`tools/rounds/gate.toml` as a template. Set `make` to
`["-C", "windrivers2", ...]`, with the exact goals and switch assignments
in the mapping. Preserve `results = "exit"` and the timeout. Give
Wine-backed goals the `wdk`, `mingw` and `wine` needs as required. Use
`test-umd` as the registry name for additional Wine goals. In particular,
use that name for the #29 r4 staged `test` aggregate because `make-test`
enforces host-only execution. Run each switch setting in its own gate job
with its own build and Wine scratch. The switch settings below are literal
make assignments. “Default” means no overrides. Save the registry with
its digest, exact command, stdout, stderr, exit, job result and evidence.

```bash
rounds --root "$R" --json gate "$projected_tree" --base "$projected_base" \
    --card "$card" --suite "$suite" --no-cache
rounds --root "$R" --json result verify "$gate_job"
```

A pass requires exit 0 and a passing suite that ran the mapped goals.
For the stock #265 comparison, require gate exit 1, the mapped suite
failure and the missing `osvgpu_wddm_mark_allocations_destroying`
compilation diagnostic. An infra verdict, a skipped test, or a failure
from another cause does not match. “Supplemental” means the current gate
registry has no same-scope recipe. Carry the original command and logs as
required comparisons. Use an approved run-private recipe with verified
prerequisites and output paths, or keep those rows open. An installed full
gate cannot be replaced by a scoped or supplemental receipt.

The UMD sweeps require historical DLL fixtures. Set
`UMD_SWEEP_COMPILER` to the directory holding the normal shader compiler
and its runtime DLLs, `UMD_SWEEP_TESS_COMPILER` to the indicated DLL and
`UMD_SWEEP_D3DCOMPILER` to the SDK DLL. Stage verified private copies
where the gate sandbox can read them. The scoped CLI has no input staging
option for such files. Use the supplemental procedure until a reviewed
projection or toolchain supplies those inputs inside the sandbox.

| Sweep | Normal compiler SHA-256 | Tessellation compiler SHA-256 | SDK d3dcompiler_47.dll SHA-256 |
|---|---|---|---|
| #265, both HAL settings | `7b9d58b659641db8c02cb69007e479108f12bb2d2506c6ae020efdd8d8cfedca` | `c2d2eafd4a9bfba9c8064afdf4dc79caf44597ed1aa91d0e61c22d93e9b6172c` | `9489124759292316d11eae5ffb67b74bfaf0e1853b968137b047567f31c76232` |
| #280 A/B, both HAL settings | `b36aa9b7c0f4c95247ef7104ce80b6767be504fd60f351ff889fb66302ab0918` | Same normal compiler | `9489124759292316d11eae5ffb67b74bfaf0e1853b968137b047567f31c76232` |

The historical sweep logs list the DLL paths and fixture digests in their
`input` rows. Preserve the compiler import closure and record the resolved
inputs for each run.

| Case and projected input | Gate suite and actual scope | Settings and expected result | Retained evidence under the qualification queue unless noted |
|---|---|---|---|
| #29 r3 staged | `make-test` → `test` | Default, pass | `card29-committed-buffer-r3/HANDOFF.md` |
| #29 r3 and r4 staged | `wddm-check` → `wddm-check`; `test-umd` → `test-wddm-virtual` | Separate default and `OSVGPU_INTERNAL_GPUMMU=1 OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE=1 OSVGPU_INTERNAL_D3D12=1` runs for each goal and tree, all pass | r3 and r4 handoffs, r4 `evidence/check-{wddm,virtual}-{off,on}.*` |
| #29 r3 and r4 staged | Supplemental, build both `test_umd_d3d12_device.exe` and `test_umd_d3d12_adapter.exe` and execute each under Wine | Default, both exit 0 | r3 and r4 handoffs, r4 `check-{test-exe,wine,adapter-exe,adapter-wine}.command` and logs |
| #29 r4 staged | `test-umd` → `test` | Default, pass including present-pitch | r4 `evidence/check-test.command`, `check-test.log`, `check-summary` |
| #29 r4 staged | `present-pitch` → `test-wddm-present-pitch` | The three switches on as above, pass | r4 `evidence/check-present-on.log` and handoff |
| #29 r4 historical merge | `make-test` → `test`; separate `present-pitch` → `test-wddm-present-pitch` | Default, both pass. Only the second runs present-pitch on this tree. | `tmp/runs/X01/29r4-20261203T1230Z/logs/{summary.txt,test.log,test-wddm-present-pitch.log}` |
| #265 staged | `make-test` → `test`; `test-umd` → `test-umd`; supplemental `umd-sweep` | `OSVGPU_INTERNAL_D3D9_HAL=0` and `=1` separately, all pass, 40/40 sweep per setting. Use the rebuilt compiler fixture for each setting. | `card265-mrt-word-limit/evidence/{final-off,final-on,sweep0,sweep1}.log` and handoff |
| #265 staged | `wddm-check` → `wddm-check wddm` | `OSVGPU_INTERNAL_GPUMMU=0` and `=1` separately, both pass | #265 `evidence/gpummu.log` and handoff |
| #265 stock projected base and candidate | `present-pitch` → `test-wddm-present-pitch` | Default, both compile-fail on omitted function, no Wine verdict | #265 `evidence/replay-present-base.log`, `replays.log` and handoff |
| #265 adjusted projected base and candidate | `present-pitch` → `test-wddm-present-pitch` | Default, both pass | #265 `evidence/replay-present-base-adjusted.log` and `replay-present-adjusted.log` |
| #265 staged | `test-umd` → `test-wddm-c6-callbacks`; separate `test-umd` → `test-wddm-stop` | Default, both pass | #265 `evidence/replay-c6.log`, `replay-stop.log` |
| #147 historical merge | `make-test`, `wddm-check`, `test-umd` with their standard goals | Default, all pass | `tmp/runs/X01/147-20261203T1150Z/logs/summary.txt` |
| #280 A and B staged | `make-test` → `test`; supplemental `umd-sweep` | `OSVGPU_INTERNAL_D3D9_HAL=0` and `=1` separately, all pass, 40/40 sweep per setting using A's rebuilt normal compiler | `card280-compiler-export-r2/evidence/{a-default,a-hal,sweep-0,sweep-1}.log` and `card280-hs-ds-bind-draw/evidence/b-sweep-{0,1}.log`, plus handoffs |
| #280 A staged | Supplemental, AMD64 and PE32 compiler rebuilds and exact export/ABI/closure checks, Wine compiler fixtures and signed AMD64 package | Both export the undecorated `osvgpu_compile_tessellation_pair` at ordinal 13, with ordinals 1–12 unchanged and no ordinal 13 on the base. Both ABI fixtures pass. AMD64 stage/sign and standalone x86 shader stage pass. Supplemental dual-bitness package helper refuses AMD64 `dxgi.dll`, `gdi32.dll`, `user32.dll` imports. | A `evidence/{compiler,compiler-test,export-check,x86-export,x86-stage-pass,x86-fixture,package,wow64-package}.log` |
| #280 B staged | `test-umd` → `test-umd-d3d11-table` | Internal DDI table target, pass 6,935 checks. Retain the separate AMD64 and WoW64 internal builds with `OSVGPU_INTERNAL_D3D11_DDI=1` and WoW64 export check, all pass. | B `evidence/b-internal.log` and handoff |
| #280 B staged | `test-umd` → `test-wddm-c6-callbacks` | `OSVGPU_INTERNAL_TESSELLATION_DRAW=1`, pass, matches 2,640 DMA bytes and preserves cursors for 84 malformed packets | B `evidence/b-c6.log` |
| #280 B staged | Supplemental, table controls | Old base fails patch validation and, with those assertions skipped, fails hull binding. Stage collision and missing domain count mutants fail their named assertions. | B `evidence/b-control-{validation,binding}.log`, `b-mutant-{stage,count}.log` |

For #29 r4 the copy/readback verdict is recorded. Explicit fence completion
is an **unresolved baseline**. In the native replay, capture the signaled
and completed fence values on each required queue for the same copy, boot
and probe process, alongside the readback and HRESULT evidence.

For #147 r3b, the completed native verdict for the pinned package and probe
is **unresolved baseline**. On a disposable native child with those exact
pins, execute the r3b handoff's referenced r3 procedure and record device
identity, probe arguments and exit, decisive readback and matching oracle.
For #436, the original handoff's interactive reference-device verdict is
**unresolved baseline**. Binding the pinned trial and reference device and
completing the interactive reference-device procedure in the r2
`NATIVE.md` will establish whether that follow-up qualifies. If the r2
pins differ from the original, record a separate r2 verdict. #280 A has no
native comparison. #280 B native submission is **unresolved baseline**
outside B's recorded offline scope. A separately reviewed native submit
implementation and FL11_0-capable probe must complete the actual HS/DS
patch draw and readback with a WARP control before claiming a native result.
