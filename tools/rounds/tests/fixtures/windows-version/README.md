# Legacy Windows version fixtures

The input INF was written with CRLF, a lowercase directive, a tab before
the directive, and two trailing spaces after version 2026.12.3.6437.
The two Python scripts were run unmodified from base
`62d640d33203da47dd5e99d69556ca0fd55cda0c` with
`PYTHONDONTWRITEBYTECODE=1`. Here `fixture` is this directory and the
commands that create COFF output run in the private run directory.

```text
python3 windrivers2/tools/gen_windows_version.py --inf fixture/authored.inf --kind K --output fixture/default.K
```

The command above ran for each of `inf`, `kmd`, `umd`, and `wgl`. All four
exited 0. These commands produced the trial and checker fixtures.

```text
python3 windrivers2/tools/gen_windows_version.py --inf fixture/authored.inf --kind inf --driver-ver 12/03/2026,2026.12.3.20000 --output fixture/trial.inf
python3 windrivers2/tools/gen_windows_version.py --inf fixture/trial.inf --kind kmd --output fixture/trial.kmd
x86_64-w64-mingw32-windres -J rc -O coff -i fixture/trial.kmd -o trial.sys
x86_64-w64-mingw32-windres -J coff -O rc -i trial.sys > fixture/trial.windres
python3 windrivers2/tools/check_wddm_version.py fixture/trial.inf trial.sys > fixture/check.stdout
python3 windrivers2/tools/check_wddm_version.py fixture/authored.inf trial.sys 2> fixture/mismatch.stderr
```

The final command exited 1 with empty stdout. Every other command exited 0.
The CRLF and trailing spaces in the input and staged INF are part of the test.
