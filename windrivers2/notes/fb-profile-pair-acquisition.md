# G03 Fn51/Fn80 paired capture kit

This is an acquisition recipe for a future authorized G03 boot, not a display
capability claim. Build the same source revision with
`OSVGPU_DIAGNOSTIC_FN51_FRAMEBUFFER=1 OSVGPU_DIAGNOSTIC_FN80_PROFILE=1`.
Record the source commit, build flags, signed SYS SHA-256, installed SYS path
and loaded image identity. Do not combine captures from different binaries.

The diagnostic writes two REG_BINARY values under
`HKLM:\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters` during
StartDevice. Fn51 is written after its successful RPC exchange; Fn80 is
queried next. Both values are overwritten by later attempts, so export them
together immediately after the intended StartDevice and before another
restart. Preserve a registry export as a second raw receipt. Run the
following in the authorized guest; choose a fresh output directory for each
attempt and keep its files together. Before the trial, retain the exact G03 domain and mdev UUIDs, active disk
and backing chain, private EFI and TPM identity, healthy baseline (Code 0),
selected OEM INF, loaded SYS path and SHA-256, output topology, and rollback
media. Record the UTC FILETIME immediately before initiating the intended Start
as the trial floor. Record the candidate install command, exit, and selected
OEM from the bounded SetupAPI receipt.

```powershell
$ErrorActionPreference = 'Stop'
$key = 'HKLM:\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters'
$out = 'C:\capture\g03-fb-pair-attempt-01'
New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
$before = (Get-Date).ToUniversalTime().ToString('o')
$values = Get-ItemProperty -LiteralPath $key -ErrorAction Stop
$fn51 = [byte[]]$values.Fn51FramebufferReplyTrace
$fn80 = [byte[]]$values.Fn80FramebufferProfileReplyTrace
if ($fn51.Length -ne 840 -or $fn80.Length -ne 80) {
    throw "Unexpected receipt lengths: Fn51=$($fn51.Length), Fn80=$($fn80.Length)"
}
[IO.File]::WriteAllBytes((Join-Path $out 'fn51.bin'), $fn51)
[IO.File]::WriteAllBytes((Join-Path $out 'fn80.bin'), $fn80)
$after = (Get-Date).ToUniversalTime().ToString('o')
reg.exe export 'HKLM\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters' (Join-Path $out 'parameters.reg') /y
if ($LASTEXITCODE -ne 0) { throw "reg export failed: $LASTEXITCODE" }
Get-FileHash (Join-Path $out 'fn51.bin'), (Join-Path $out 'fn80.bin'), (Join-Path $out 'parameters.reg') -Algorithm SHA256 |
    Select-Object Path,Hash | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $out 'sha256.json')
@{ before_utc=$before; after_utc=$after; computer=$env:COMPUTERNAME;
   capture_end_100ns=([DateTimeOffset]::Parse($after).UtcDateTime.ToFileTimeUtc()) } |
    ConvertTo-Json | Set-Content -LiteralPath (Join-Path $out 'acquisition.json')
```

Copy the original bytes, registry export, metadata and hashes to an isolated
qualification directory. Verify hashes before decoding. The registry export
must contain the same values; a later StartDevice can overwrite them, so a
disagreement invalidates this receipt. On the offline machine, run:

```sh
python3 windrivers2/tools/validate_fb_profile_pair.py fn51.bin fn80.bin --scope scope.json
```

Populate `scope.json` from the independently retained trial receipts. Require
`boot_id_before` and `boot_id_after` observed on the capture boot bracketing the
registry reads, `boot_time_100ns`, `start_floor_100ns`, and
`capture_end_100ns` in UTC FILETIME units, `fn51_sha256` and `fn80_sha256` from
the collected files, `expected_sys_sha256` from the verified package manifest,
and `loaded_sys_sha256`, `loaded_sys_path`, `selected_oem_inf`, and the integer
`device_problem_code` from the native driver and device receipt. Keep the raw
receipts alongside the derived scope. If the loaded image cannot be tied to
the pinned package or the Start and boot windows are uncertain, report
inconclusive. A validator run without scope reports `evidence: offline_wire_check`.

With `--scope`, the validator reports `evidence: offline_receipt_consistency`.
It checks the bytes and supplied values for consistency. It does not authenticate
or read the underlying boot inventory, install receipts, or rollback evidence.
Do not put a result into the native qualification record until the original
boot, install, loaded image, signed-package, and post-rollback receipts have
been independently verified. A passing offline consistency result plus missing
native receipts leaves the native result inconclusive. Report device health
separately. After each trial, require the
rollback command and actual exit, the restored boot and topology, Code 0,
and the restored exact OEM and loaded SYS path and hash checked against
the pre-trial baseline. Keep the package install and restore receipts with
the trial. Record
the raw Fn51 bounds and Fn80 tax, length and usable span; equality of spans
is a profile-coordinate observation only. Retain a failed or poisoned Fn80
receipt, but classify it as unpaired. The pair does not identify a Windows
allocation, host backing object, source-0 display consumer, or a latch.

## Negative control and host question

For an offline cross-boot control, pair Fn51 from one boot with Fn80 from a
later boot that reused the same attempt ID. Keep the later boot scope. The
original file digest must reject the substitution. A synthetic scope with a
recomputed Fn51 digest must still reject a timestamp preceding the later boot
or intended Start floor. The portable fixture exercises that second rejection.
Retain the original pair and do not promote the mixed pair to evidence.

Ask the host owner for the deployed profile's source-0 consumer implementation,
the namespace and identity of the backing object it reads, the binding from
guest allocation generation to that object, and the format, pitch, offset and
mode generation it uses. A decisive paired test needs two different known
pixel buffers and a host-side read or target-specific observation of the
accepted generation at those coordinates. Fn51/Fn80 alone cannot answer
that question. Until it is answered, keep flip capability disabled and do
not treat a software vblank, console query or guest-side pin as release proof.
