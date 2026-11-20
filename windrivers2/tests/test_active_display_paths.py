#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check collector output using scripted Windows API responses."""
import shlex
import subprocess
import sys
import tempfile

runner, fixture = sys.argv[1:]
cases = {
    "stable": (0, 'source_luid=0xfffffffe:0x00001234 source_id=4',
               'target_luid=0x00000003:0x00005678 target_id=7',
               r'gdi="\\.\DISPLAY2"', 'monitor_path="fixture-monitor"',
               'source_mode=800x600 position=-800,0', 'evidence=complete'),
    "retry": (0, 'capture attempt=1 QueryDisplayConfig status=122',
              'capture attempt=2 GetDisplayConfigBufferSizes status=0', 'evidence=complete'),
    "retry_limit": (1, 'capture attempt=5 QueryDisplayConfig status=122',
                    'capture retry_limit_reached', 'evidence=capture_failed'),
    "size_error": (1, 'capture attempt=1 GetDisplayConfigBufferSizes status=5',
                   'evidence=capture_failed'),
    "empty": (1, 'capture paths=0 modes=0', 'evidence=incomplete'),
    "changed": (1, 'target_id=7', 'evidence=topology_changed'),
    "mode_changed": (1, 'evidence=topology_changed'),
    "confirm_error": (1, 'confirm attempt=1 QueryDisplayConfig status=31',
                      'evidence=confirmation_failed'),
    "lookup_error": (1, 'GET_SOURCE_NAME status=1168 gdi=""',
                     'monitor_path="fixture-monitor"', 'evidence=incomplete'),
    "adapter_error": (1, 'target GET_ADAPTER_NAME status=1168 path=""',
                      'evidence=incomplete'),
    "empty_target": (1, 'GET_TARGET_NAME status=0 monitor_path=""', 'evidence=incomplete'),
    "wrong_mode": (1, 'source_mode=unavailable mode_index=0', 'evidence=incomplete'),
}
for case, (status, *expected) in cases.items():
    # Wine service processes can inherit output handles from the loader.
    with tempfile.TemporaryFile(mode="w+t") as output:
        result = subprocess.run([*shlex.split(runner), fixture, case],
                                stdout=output, stderr=output, timeout=60)
        output.seek(0)
        log = output.read()
    assert result.returncode == status, (case, result.returncode, log)
    for line in expected:
        assert line in log, (case, line, log)
    assert log.splitlines()[-1] == expected[-1], (case, log)
    print(f"{case}: passed", flush=True)
