# Offline KMT regression corpus

From the checkout root, import one evidence directory or its specific run directory:

```sh
python3 -B windrivers2/tests/tools/trace_corpus.py add /path/to/evidence/run-N
```

The importer writes a deterministic gzip-compressed C fixture under `windrivers2/tests/trace-corpus/`. It retains every numbered KMT call in order. A trace containing only probe results produces a zero-call entry. Pass a second directory to the importer to maintain an external corpus.

With the WDK and Wine replay environment configured, run `make -C windrivers2 test-trace-corpus`. Use `TRACE_CORPUS=/absolute/directory` to select an external corpus. The target runs the discovery miniport and Windows paging model locally and writes detailed logs to `$(BUILD)/trace-corpus/`. Each run prints call, match, mismatch, and unreplayable counts. Recorded Windows service replies count as unreplayable. An incomplete harness execution fails the target.

### Changing an expectation

Keep the guest status in the capture. In the directory containing `NAME.inc.gz`, add or edit `NAME.expected.json` with the call number and the new expected NTSTATUS, for example `{"216": "0x00000000"}`. Run the target and review the raw guest and replay statuses in the per-call log. The run-9 override records the kind-0x80 allocation fix present in 798ece7e0. Every other comparable call defaults to its captured status. An unused override fails the run.

### Coverage limits

- SubmitCommand needs the submitting context's live GPU page tables, command buffers, and scheduling state. QueryVideoMemoryInfo needs the Windows memory-budget service.
- QueryAdapterInfo includes Windows registry, identity, version, and other OS queries. Recorded replies can supply fixture dependencies. The private NVIDIA record query exercises the miniport when its buffer is complete.
- CreateAllocation, CreateContextVirtual, and Escape need complete private input. Some suite exports contain only a prefix. A complete allocation exceeding the stand-in host's 16-frame limit cannot exercise its backing RPC. The paging model can use a captured handle and extent for subsequent calls without grading that allocation as a match.
- DestroyContext, DestroyAllocation2, MakeResident, MapGpuVirtualAddress, FreeGpuVirtualAddress, and fence waits need corresponding live handles, reservations or fence producers. The teardown model supports single-resource destroys; the synchronization model supports monitored fences. Other forms and missing dependencies are reported per call.
- Matches labeled `source=paging-model` cover Windows-side state transitions. They do not measure installed PTEs, GPU execution, residency latency, or the accessible length of a guest pointer.
