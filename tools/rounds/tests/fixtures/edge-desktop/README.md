Before implementing the port, `python3 -I -B` copied the rectangle declarations from
the legacy Edge visible-pixel script and the default/per-app Edge result rows from
`g03-flip-modes-20261129.md` at 847ff34ac. The rows summarize native runs on
DISPLAY2. Raw PowerShell stdout, original screen PNGs and DevTools JSON were
unavailable offline. The fake renders the recorded rectangle inputs into runner
PNG stream 0 and models the recorded WARP observations. This provides a replay
of the published verdicts and controlled mutations of each input.
