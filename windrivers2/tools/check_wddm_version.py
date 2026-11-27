#!/usr/bin/env python3
"""Check the Windows file version embedded in a packaged miniport."""

import argparse
from pathlib import Path
import re
import subprocess

from gen_windows_version import inf_file_version


def check_version(inf, miniport, windres):
    expected = inf_file_version(inf.read_text(encoding='utf-8-sig'))
    resource = subprocess.run(
        [windres, '-J', 'coff', '-O', 'rc', '-i', str(miniport)],
        check=True, capture_output=True, text=True,
    ).stdout
    versions = re.findall(
        r'^[ \t]*FILEVERSION[ \t]+(\d+),[ \t]*(\d+),[ \t]*(\d+),[ \t]*(\d+)[ \t]*$',
        resource, re.MULTILINE,
    )
    if not versions:
        raise ValueError('miniport has no fixed VERSIONINFO file version')
    for fields in versions:
        actual = tuple(map(int, fields))
        if actual != expected:
            raise ValueError(f'INF DriverVer {".".join(map(str, expected))} differs from '
                             f'SYS FILEVERSION {".".join(fields)}')
    return '.'.join(map(str, expected))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--windres', default='x86_64-w64-mingw32-windres')
    parser.add_argument('inf', type=Path)
    parser.add_argument('miniport', type=Path)
    args = parser.parse_args()
    try:
        version = check_version(args.inf, args.miniport, args.windres)
    except subprocess.CalledProcessError as error:
        parser.exit(1, f'{args.miniport}: cannot read PE resources: {error.stderr.strip()}\n')
    except (OSError, ValueError) as error:
        parser.exit(1, f'{args.miniport}: {error}\n')
    print(f'Verified matching INF and SYS version {version}')


if __name__ == '__main__':
    main()
