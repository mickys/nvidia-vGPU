# Cold offline WDDM selection

Use the assigned lane and a disposable QCOW2 child. Record the running
and saved definitions, domain UUID, exact PCI instance and mdev, active
backing chain, private EFI and TPM, Windows boot and application-control
settings, selected base and extension, and running SYS and selected UMD
paths and hashes. Save the original boot definition and preserve the
original disk. Verify that the target OS volume can be serviced with
authorized access and existing security settings.

1. Verify the signed package against its authenticated manifest, including
   the catalog, INF, SYS, UMD and compiler payload. Record the source
   revision and manifest digest. Put the package on read-only media with
   `rounds-runner.exe` at the root and
   the base INF under `wddm\`.
   The helper stages exactly that base INF. G04 should keep the base and
   any opt-in extension individually identified and report extension
   selection separately. Keep an unchanged extension in the cloned
   baseline when testing a new base independently.
2. Shut down the backing guest gracefully. Pin the backing path and
   metadata before creating the child. Use private EFI and TPM state for
   the child and a temporary firmware-variable copy for WinPE. Boot
   Microsoft Windows setup media into WinPE with networking and the
   mdev absent. Attach only the child as a writable disk. Use Shift+F10
   at setup and use DiskPart's `list volume` to confirm the Windows and
   package volumes. Drive letters are assigned by WinPE.
3. Run the helper with the offline Windows volume and the baseline's
   published base INF. For example, when WinPE assigns C: to Windows
   and D: to package media, run
   `D:\rounds-runner.exe --offline-wddm stage C: oem4.inf`. Keep
   `C:\OSVGPU-Offline` as evidence. The helper inventories third-party
   packages and uses DISM `/Add-Driver` without a signature override.
   Confirm successful DISM exit, `stage-complete.txt`, and the old and new
   published names in `after.txt`.
   If DISM rejects the package, keep the logs and stop before a
   candidate Windows boot. Preserve signing and security policy.
4. If the qualification calls for replacing the installed binding and the
   baseline and candidate identities match, run the selection helper in
   the same WinPE session. Supply the drive letter and the published
   name and version of each package from this child's DISM inventory.
   For the package identities recorded on G01, use

   ```cmd
   D:\rounds-runner.exe --offline-wddm select C: oem4.inf 2026.11.19.336 oem8.inf 2026.11.19.348
   ```

   The helper verifies that staging introduced the candidate published name
   and checks both inventory entries before removing the superseded base via
   DISM `/Remove-Driver`. Check the removal exit code, the final inventory
   and `select-complete.txt` before booting. Keep older packages, any
   extension and the recovery display driver. If removal fails or the
   inventory changes unexpectedly, preserve the logs and restore the
   original guest. Microsoft documents the offline [DISM driver servicing
   commands](https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/dism-driver-servicing-command-line-options-s14?view=windows-11#remove-driver).
5. Shut WinPE down with `wpeutil shutdown`. Restore the normal child
   boot configuration with the assigned mdev and private EFI/TPM.
   Perform one cold Windows boot with the lane's approved existing
   mdev procedure. Capture the exact selected INF and version and
   match its installed catalog and signer to the verified package.
   Confirm Code 0, the running Driver Store SYS, selected UMD and
   compiler paths and hashes, unchanged security settings, and healthy
   interactive display. Check for new Windows graphics or shell faults
   and host GPU errors from cold start. Record the compiler hash on disk
   and its loaded path and hash when the shell or workload maps it.
   A stale device instance can retain its missing INF binding after
   removal. If the device reports a problem, collect read-only PnP and
   SetupAPI evidence before shutting the child down. On G01, the old
   instance still pointed to the removed `oem4.inf`, at Code 39, and
   PnPUtil ranked `oem8.inf` first.

   For a cold enumeration check on a lane that permits temporary child
   topology changes, shut down the child and place the same assigned
   mdev behind a previously unused PCIe root port in its child boot
   definition. Preserve the saved original definition and existing device
   addresses. Keep the mdev UUID, disk, private EFI and TPM, and security
   policy fixed. Cold boot and record both the old and fresh PCI instance
   IDs. Confirm exactly one present vGPU of the assigned hardware ID
   before checking binding and display health. Roll back if it selects an
   unexpected package. If SetupAPI records that updating the service
   image requires a restart, capture the current binding and device code.
   For that case, perform one clean shutdown and cold boot with the same
   child topology. Continue only after the health gate passes.
6. Only after the first-boot gate passes, run the ordinary 192×192
   HWND blit-discard hardware control on the assigned output. Record
   native exit, Present status, exact visible pixels, module hashes,
   and post-run display and device health. G02 can then apply its own
   application criteria in its lane. G04 can apply its own WGL criteria
   after verifying the selected extension and ICD.
7. Shut down the child, restore the exact saved definition, and cold
   start the original disk with its private EFI/TPM. Verify the
   original mdev, disk chain, security settings, exact driver hashes,
   Code 0, and display health. Keep the candidate child offline for
   evidence. Keep the host reset prototype offline throughout.

## G01 staging-only result

Stock Windows 11 setup WinPE staged the test-signed .348 base from
`53ec673e5c9245f858d816df6bcafef000d053dd` as `oem8.inf`. DISM exited
0 and retained .336 as `oem4.inf`. The first Windows boot retained the
existing .336 binding at Code 0 even though PnPUtil reported .348 as
best ranked. Windows independently verified the staged catalog and the
Driver Store bytes matched the signed manifest. Staging is validated
for this package. Automatic replacement of the existing binding and
candidate presentation remain unqualified.

## G01 cold selection result

Stock Windows 11 WinPE DISM added `.348/oem8.inf` and removed
`.336/oem4.inf` on a fresh G01 child. Both operations exited 0. The
inventory changed only for those two packages. The first boot at the
original PCI address retained the stale `oem4.inf` binding and
reported Code 39. Windows selected `.348/oem8.inf` when the same
assigned mdev enumerated behind a new PCIe root port on the powered-off
child. SetupAPI recorded a service image path change that required a
restart.

The next cold boot still selected `.348/oem8.inf` and reported Code 43
with the miniport service stopped. The selected Driver Store SYS, UMD,
compiler, catalog and INF matched the authenticated media by SHA-256.
This validates package selection on a fresh PCI instance. The running
driver and display health gate failed, so the 192×192 discard control
was skipped. Other lanes must qualify their own post-selection health
before any graphics workload.
