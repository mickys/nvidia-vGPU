# Test signing identity

These files sign the experimental driver packages until the project has a
published signing identity. They are deliberately kept in the repository (owner
decision, 2026-11-27): the previous key pair existed only in a scratch
directory and was lost, which blocked every new kernel build from loading.

They protect nothing. Anyone can sign with them, so enrol the certificates only
on disposable test guests that already run with `testsigning` enabled.

| File | Purpose | SHA-256 of the DER certificate |
| --- | --- | --- |
| `osvgpu-test-ca-key.pem` | private key of the test root | |
| `osvgpu-test-ca.pem` | test root, `CN=osvgpu test CA` | `0674905b152a30d4577b7b854bb36bbb695fce3c004c3eec75bfdf9c7380345b` |
| `osvgpu-key.pem` | private key of the signing certificate | |
| `osvgpu-test-leaf.pem` | signing certificate, `CN=osvgpu test signing` | `5f6cfb5501d4dbaa7cf92d78fa122d8204f1635e59f199c8139148423ab97aa6` |

## Using them

Point the package build at this directory:

```sh
make wddm-package OSVGPU_KEY=keys/osvgpu-key.pem OSVGPU_CERT=keys/osvgpu-test-leaf.pem \
  OSVGPU_CA_CERT=keys/osvgpu-test-ca.pem OSVGPU_CA_KEY=keys/osvgpu-test-ca-key.pem
```

A guest accepts the package once the root is in `LocalMachine\Root` and the
signing certificate is in `LocalMachine\TrustedPublisher`:

```powershell
certutil -f -addstore Root osvgpu-test-root.cer
certutil -f -addstore TrustedPublisher osvgpu-test-publisher.cer
```

The `.cer` files are the DER form of the two certificates
(`openssl x509 -in <pem> -outform DER`); the package build writes them next to
the driver.

## Where they are enrolled

Both certificates were verified present on 2026-11-27 in all four running test
guests, each with `testsigning` on:

| Lane | libvirt domain on `edi` | Computer name |
| --- | --- | --- |
| W11-01 | `windrivers-w11-01` | `WD-W11-01` |
| W11-02 | `windrivers-w11-02-current-diag` | `WINDOWS-11-GRID` |
| W11-03 | `windrivers-w11-03` | `WD-W11-03` |
| W11-04 | `windrivers-w11-04` | `WD-W11-04` |

Enrolment lives on the disk each guest was running from that day. A guest that
is moved back to an earlier disk or a different overlay needs the two commands
above again. The shut-off `windrivers-w11-02` domain was not enrolled.

The earlier certificates stay in the stores so already-installed drivers keep
validating. The private keys of the `c5d744c7…` / `eda0d872…` identity no
longer exist.
