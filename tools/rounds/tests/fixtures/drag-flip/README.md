# PT-36 legacy recordings

- `drag-failed.txt` is the exact failed attempt line from card 45's retained
  `goal5/lane3-card45/evidence-5312/drag-off.log`.
- `boots.jsonl` and `flip-stdout.txt` came from the unchanged
  `flip_logon_loop.py` via `python3 -I -B`. Its fake DWM guest replayed the
  first on and first off diagnostics from card 76's retained
  `goal5/card76/evidence/loop/boots.jsonl`. Logon used a synthetic username
  and a controlled clock (agent at 17 seconds and logon at 22 seconds for
  both boots). The arguments were `--slot c02 --per-arm 1 --block 1
  --expect-version 2026.11.29.5214` and a private output directory.
- `flip-help.txt` and `flip-order-no-input.txt` came from the original Python
  entry points with `python3 -I -B`. The no-input flip-order exit was 2.
