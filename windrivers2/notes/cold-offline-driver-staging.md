# Cold offline WDDM staging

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
   `stage_wddm_offline.cmd` at the root and the base INF under `wddm\`.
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
   `D:\stage_wddm_offline.cmd C: oem4.inf`. Keep
   `C:\OSVGPU-Offline` as evidence. The helper inventories third-party
   packages and uses DISM `/Add-Driver` without a signature override.
   Confirm successful DISM exit and the old and new published names.
   If DISM rejects the package, keep the logs and stop before a
   candidate Windows boot. Preserve signing and security policy.
4. Shut WinPE down with `wpeutil shutdown`. Restore the normal child
   boot configuration with the assigned mdev and private EFI/TPM.
   Perform one cold Windows boot with the lane's approved existing
   mdev procedure. Capture the exact selected INF and version and
   match its installed catalog and signer to the verified package.
   Confirm Code 0, the running Driver Store SYS, selected UMD and
   compiler paths and hashes, unchanged security settings, and healthy
   interactive display. Check for new Windows graphics or shell faults
   and host GPU errors from cold start. DISM adds a Driver Store
   candidate. Windows PnP selects by rank at boot. If Windows selects
   the baseline or any unexpected package, preserve the selection and
   SetupAPI evidence and roll back.
5. Only after the first-boot gate passes, run the ordinary 192×192
   HWND blit-discard hardware control on the assigned output. Record
   native exit, Present status, exact visible pixels, module hashes,
   and post-run display and device health. G02 can then apply its own
   application criteria in its lane. G04 can apply its own WGL criteria
   after verifying the selected extension and ICD.
6. Shut down the child, restore the exact saved definition, and cold
   start the original disk with its private EFI/TPM. Verify the
   original mdev, disk chain, security settings, exact driver hashes,
   Code 0, and display health. Keep the candidate child offline for
   evidence. Keep the host reset prototype offline throughout.

## G01 result

Stock Windows 11 setup WinPE staged the test-signed .348 base from
`53ec673e5c9245f858d816df6bcafef000d053dd` as `oem8.inf`. DISM exited
0 and retained .336 as `oem4.inf`. The first Windows boot retained the
existing .336 binding at Code 0 even though PnPUtil reported .348 as
best ranked. Windows independently verified the staged catalog and the
Driver Store bytes matched the signed manifest. Staging is validated
for this package. Automatic replacement of the existing binding and
candidate presentation remain unqualified.
