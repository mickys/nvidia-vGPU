#!/usr/bin/env python3
"""Reject a UMD without its runtime entry points before packaging or staging."""
import re
import shutil
import subprocess
import sys
from pathlib import Path

def check(path):
    tool=shutil.which('llvm-readobj-19') or shutil.which('llvm-readobj')
    if not tool:
        raise SystemExit('llvm-readobj is required to verify UMD exports')
    result=subprocess.run([tool,'--coff-exports',str(path)],check=True,capture_output=True,text=True)
    names=set(re.findall(r'^\s*Name: (\S+)\s*$',result.stdout,re.M))
    missing={'OpenAdapter10','OpenAdapter10_2'}-names
    if missing:
        raise SystemExit('Missing UMD exports: '+', '.join(sorted(missing)))
    print('UMD adapter exports verified:',path)

if __name__=='__main__':
    if len(sys.argv)!=2:raise SystemExit('usage: check_umd_exports.py UMD.dll')
    check(Path(sys.argv[1]))
