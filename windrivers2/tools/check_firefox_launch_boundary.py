#!/usr/bin/env python3
"""Fail closed on a retained Firefox launch journal and raw ETL/CI export boundary.

The journal is an independent observation: it must be saved before ETL ingestion.
It records the exact logger, boot, interval, root/worker PID and creation key,
and CI record IDs immediately before and after the launch interval.
"""
import argparse
from datetime import datetime
import hashlib
import json
import re
from pathlib import Path
import xml.etree.ElementTree as ET

from browser_capture_artifacts import verified_text, verify_raw

NS = '{http://schemas.microsoft.com/win/2004/08/events/event}'
KERNEL = '22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716'


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def utc(value):
    stamp = datetime.fromisoformat(value)
    require(stamp.utcoffset() is not None, 'timestamp lacks UTC offset')
    return stamp


def birth_filetime(value):
    """Normalize Kernel-Process XML without truncating its seventh UTC digit."""
    if isinstance(value, str) and re.fullmatch(r'[1-9][0-9]{0,18}', value):
        return int(value)
    match = re.fullmatch(r'([0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2})'
                         r'(?:\.([0-9]{1,7}))?Z', value or '')
    require(match is not None, 'unsupported process CreateTime format')
    delta = datetime.fromisoformat(match[1]) - datetime(1601, 1, 1)
    ticks = (delta.days * 86400 + delta.seconds) * 10_000_000
    ticks += int((match[2] or '').ljust(7, '0'))
    require(ticks > 0, 'invalid process CreateTime')
    return ticks


def lines(path):
    return path.read_text(encoding='utf-8-sig').splitlines()


def check(capture, journal, kernel_lines, ci_lines, raw_digests=None):
    for field in ('computer', 'boot', 'start', 'end', 'logger'):
        require(capture.get(field) == journal.get(field), f'{field} mismatch')
    for name, source in (('kernel', kernel_lines), ('ci', ci_lines)):
        digest = (raw_digests or {}).get(name, hashlib.sha256('\n'.join(source).encode()).hexdigest())
        require(capture[name + '_sha256'] == digest, f'{name} export digest mismatch')
        require(capture[name + '_records'] == len(source), f'{name} export count mismatch')
    require(capture['events_lost'] == capture['buffers_lost'] == 0 and
            capture['buffers_written'] > 0 and capture['size_limited'] is False,
            'incomplete ETL')
    start, end = utc(journal['start']), utc(journal['end'])
    require(utc(journal['boot']) <= start < end, 'invalid launch interval')
    require(journal['logger'].startswith('OSVGPU-browser-'), 'unexpected logger')
    starts = {}
    for line in kernel_lines:
        event = ET.fromstring(line)
        system = event.find(NS + 'System')
        require(system is not None and system.findtext(NS + 'Computer') == journal['computer'],
                'kernel computer mismatch')
        require(system.find(NS + 'Provider').get('Guid', '').strip('{}').lower() == KERNEL,
                'kernel provider mismatch')
        if system.findtext(NS + 'EventID') != '1':
            continue
        when = utc(system.find(NS + 'TimeCreated').get('SystemTime'))
        fields = {e.get('Name'): e.text for e in event.findall(NS + 'EventData/' + NS + 'Data')}
        require(len(fields) == len(event.findall(NS + 'EventData/' + NS + 'Data')),
                'duplicate process field')
        if start <= when <= end:
            key = (fields.get('ProcessID'), birth_filetime(fields.get('CreateTime')))
            require(key not in starts, 'duplicate process birth')
            starts[key] = fields
    for role in ('root', 'worker'):
        item = journal[role]
        key = (str(item['pid']), birth_filetime(item['create_time']))
        require(key in starts, f'{role} birth absent from raw ETL')
        require(starts[key].get('ImageName', '').casefold() == item['image'].casefold(),
                f'{role} image mismatch')
        require(starts[key].get('SessionID') == str(journal['session']),
                f'{role} session mismatch')
    require(starts[(str(journal['worker']['pid']), birth_filetime(journal['worker']['create_time']))]
            .get('ParentProcessID') == str(journal['root']['pid']), 'worker parent mismatch')
    ids = []
    for line in ci_lines:
        event = ET.fromstring(line)
        system = event.find(NS + 'System')
        require(system is not None and system.findtext(NS + 'Computer') == journal['computer'],
                'CI computer mismatch')
        require(system.find(NS + 'Provider').get('Name') == 'Microsoft-Windows-CodeIntegrity' and
                system.findtext(NS + 'Channel') == 'Microsoft-Windows-CodeIntegrity/Operational',
                'CI channel mismatch')
        ids.append((int(system.findtext(NS + 'EventRecordID')),
                    utc(system.find(NS + 'TimeCreated').get('SystemTime'))))
    before, after = journal['ci_before'], journal['ci_after']
    require(ids and (before['record'], utc(before['utc'])) in ids and
            (after['record'], utc(after['utc'])) in ids, 'missing CI brackets')
    require(utc(journal['boot']) <= utc(before['utc']) <= start < end <= utc(after['utc']) and
            before['record'] < after['record'] and
            ids == sorted(ids) and len({i for i, _ in ids}) == len(ids),
            'invalid CI continuity')
    require([i for i, _ in ids] == list(range(before['record'], after['record'] + 1)),
            'CI record gap')
    return {'root': journal['root'], 'worker': journal['worker'], 'logger': journal['logger'],
            'boot': journal['boot'], 'ci_records': len(ids)}


def verify_launch_files(capture_path, journal_path, kernel_path, ci_path, *, require_native_receipt=False):
    """Validate the raw capture, XML digests, launch identity, and CI brackets."""
    capture = json.loads(capture_path.read_text(encoding='utf-8-sig'))
    verify_raw(capture_path.parent, capture)
    journal = json.loads(journal_path.read_text(encoding='utf-8-sig'))
    if require_native_receipt:
        require('receipt_sha256' in journal, 'independent launch receipt required')
    if 'receipt_sha256' in journal:
        receipt_path = journal_path.parent / 'launch-receipt.json'
        receipt_bytes = receipt_path.read_bytes()
        require(hashlib.sha256(receipt_bytes).hexdigest() == journal['receipt_sha256'],
                'launch receipt digest mismatch')
        receipt = json.loads(receipt_bytes.decode('utf-8-sig'))
        require(receipt['source'] == 'Win32_Process snapshot before workload' and
                receipt['root']['session'] == receipt['worker']['session'] == journal['session'] and
                receipt['worker']['parent'] == receipt['root']['pid'] and
                all(receipt[role][key] == journal[role][key]
                    for role in ('root', 'worker') for key in ('pid', 'create_time', 'image')),
                'launch receipt disagrees with journal')
    kernel = verified_text(kernel_path.parent, kernel_path.name, capture['kernel_sha256'])
    ci = verified_text(ci_path.parent, ci_path.name, capture['ci_sha256'])
    result = check(capture, journal,
                   kernel, ci, {name: capture[name + '_sha256'].lower()
                                for name in ('kernel', 'ci')})
    return capture, journal, result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('capture', 'journal', 'kernel', 'ci'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--require-native-receipt', action='store_true')
    args = parser.parse_args()
    try:
        _, _, result = verify_launch_files(args.capture, args.journal, args.kernel, args.ci,
                                           require_native_receipt=args.require_native_receipt)
    except (ValueError, KeyError, OSError, TypeError, AttributeError, ET.ParseError) as error:
        parser.exit(1, f'evidence=incomplete: {error}\n')
    print(json.dumps(result, sort_keys=True))
    print('evidence=launch_boundary')


if __name__ == '__main__':
    main()
