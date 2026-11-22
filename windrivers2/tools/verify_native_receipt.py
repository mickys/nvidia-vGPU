#!/usr/bin/env python3
"""Compare a Windows reg.exe export to independently captured binary bytes.

Binary JSON maps registry value names to lowercase hex bytes. The export must
contain one Parameters key. Only the requested REG_BINARY values are compared.
"""
import argparse
import json
from pathlib import Path
import re


KEY = r'HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters'
BINARY = re.compile(r'hex:(?:[0-9a-fA-F]{2}(?:,[0-9a-fA-F]{2})*)?')
OTHER_VALUE = re.compile(r'(?:"(?:[^"\\]|\\["\\])*"|dword:[0-9a-fA-F]{8}|'
                         r'hex\([0-9a-fA-F]+\):(?:[0-9a-fA-F]{2}(?:,[0-9a-fA-F]{2})*)?)')


def registry_values(path, names):
    data = path.read_bytes()
    encoding = 'utf-16' if data.startswith(b'\xff\xfe') else 'utf-8-sig'
    text = '\n'.join(data.decode(encoding).splitlines())
    header, _, text = text.partition('\n')
    if header != 'Windows Registry Editor Version 5.00':
        raise ValueError('invalid registry export header')
    text = re.sub(r'(?<=,)\\\n[ \t]+', '', text)
    values = {}
    seen = set()
    has_key = False
    for line in text.splitlines():
        if not line.strip():
            continue
        if not has_key:
            if line.casefold() != f'[{KEY}]'.casefold():
                raise ValueError('expected one osvgpu-wddm Parameters key')
            has_key = True
            continue
        match = re.fullmatch(r'("(?:[^"\\]|\\["\\])*"|@)=(.*)', line)
        if not match:
            raise ValueError('unexpected registry export entry')
        label, raw = match.groups()
        name = None if label == '@' else re.sub(r'\\(["\\])', r'\1', label[1:-1]).casefold()
        if name in seen:
            raise ValueError('duplicate registry value: ' + label)
        seen.add(name)
        if BINARY.fullmatch(raw):
            if name in names:
                values[name] = bytes.fromhex(raw[4:].replace(',', ''))
        elif name in names or not OTHER_VALUE.fullmatch(raw):
            raise ValueError('unsupported registry value: ' + label)
    if not has_key:
        raise ValueError('missing osvgpu-wddm Parameters key')
    return values


def verify(export, binary, stage, restored):
    expected = json.loads(binary.read_text(encoding='utf-8-sig'))
    if not isinstance(expected, dict) or not expected:
        raise ValueError('missing binary values')
    names = {name.casefold() for name in expected}
    actual = registry_values(export, names)
    if len(names) != len(expected) or set(actual) != names:
        raise ValueError('registry value names differ')
    for name, value in expected.items():
        if not isinstance(value, str) or not re.fullmatch(r'(?:[0-9a-fA-F]{2})*', value):
            raise ValueError('invalid binary value: ' + name)
        if actual[name.casefold()] != bytes.fromhex(value):
            raise ValueError('binary mismatch: ' + name)
    install = stage.read_text(encoding='utf-8-sig')
    restore = json.loads(restored.read_text(encoding='utf-8-sig'))
    if install.count('Published Name:         oem10.inf') != 1 or install.count('StagedOem=oem10.inf ') != 1:
        raise ValueError('original G03 install field mismatch')
    if restore.get('Oem') != 'oem7.inf' or restore.get('Code') != 0:
        raise ValueError('original G03 restore field mismatch')
    print('selected registry bytes match; separate retained G03 install and restore fields match')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for item in ('export', 'binary', 'stage', 'restored'):
        parser.add_argument(item, type=Path)
    args = parser.parse_args()
    try:
        verify(args.export, args.binary, args.stage, args.restored)
    except (ValueError, OSError, KeyError, AttributeError) as exc:
        parser.exit(1, f'{exc}\n')
