The input comes from the fake host setup of
`windrivers2/tests/test_vgpu_rounds.py::test_ledger_compact_keeps_live_state`
(seed base, define c01, open and close a round). Two failed build records
exercise the legacy keep filter. The input clock was fixed and the temporary
root was replaced with `/fixture` before invoking the archived legacy CLI.

The snapshot and CLI streams were recorded by running
`/usr/bin/python3 -I -B <archived-script> --root <fixture-root> ledger compact`.
The archived script's SHA-256 was
`a1aba0805ed373a574630c3efdb762aaa348c65c434b62a956e630797ed56419`.
Its backup was byte-identical to the input. The replay compares the snapshot
with its generated timestamp normalized and the Rust tool marker checked
separately.
