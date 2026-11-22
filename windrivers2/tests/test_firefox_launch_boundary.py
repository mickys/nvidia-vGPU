"""Serialized ETL and CI boundary replay; no synthetic in-memory event objects."""
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

spec = importlib.util.spec_from_file_location('boundary', Path(__file__).resolve().parents[1] / 'tools/check_firefox_launch_boundary.py')
boundary = importlib.util.module_from_spec(spec)
spec.loader.exec_module(boundary)
N = 'http://schemas.microsoft.com/win/2004/08/events/event'
BOOT = '2026-11-21T14:59:00Z'
START = '2026-11-21T15:11:00Z'
END = '2026-11-21T15:11:30Z'
ROOT_CREATE = '2026-11-21T15:11:17.1273702Z'
WORKER_CREATE = '2026-11-21T15:11:18.1273702Z'
ROOT_FILETIME = '134397474771273702'
WORKER_FILETIME = '134397474781273702'
IMAGE = r'\Device\HarddiskVolume3\Browser\firefox.exe'


def kernel(pid, birth, second, parent):
    return f'<Event xmlns="{N}"><System><Provider Guid="{{{boundary.KERNEL}}}"/><EventID>1</EventID><TimeCreated SystemTime="2026-11-21T15:11:{second:02d}Z"/><Computer>host</Computer></System><EventData><Data Name="ProcessID">{pid}</Data><Data Name="CreateTime">{birth}</Data><Data Name="ParentProcessID">{parent}</Data><Data Name="SessionID">1</Data><Data Name="ImageName">{IMAGE}</Data></EventData></Event>'


def ci(record, second):
    return f'<Event xmlns="{N}"><System><Provider Name="Microsoft-Windows-CodeIntegrity"/><EventID>3089</EventID><Channel>Microsoft-Windows-CodeIntegrity/Operational</Channel><EventRecordID>{record}</EventRecordID><TimeCreated SystemTime="2026-11-21T15:11:{second:02d}Z"/><Computer>host</Computer></System></Event>'


class Boundary(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name)
        self.kernel = [kernel(10, ROOT_CREATE, 17, 8), kernel(12, WORKER_CREATE, 18, 10)]
        self.ci = [ci(100, 0), ci(101, 19), ci(102, 30)]
        self.capture = dict(computer='host', boot=BOOT, start=START, end=END,
                            logger='OSVGPU-browser-abc', events_lost=0, buffers_lost=0,
                            buffers_written=1, size_limited=False)
        self.journal = dict(computer='host', boot=BOOT, start=START, end=END,
                            logger='OSVGPU-browser-abc', session=1,
                            root=dict(pid=10, create_time=ROOT_FILETIME, image=IMAGE),
                            worker=dict(pid=12, create_time=WORKER_FILETIME, image=IMAGE),
                            ci_before=dict(record=100, utc=START),
                            ci_after=dict(record=102, utc=END))

    def replay(self):
        for name, rows in (('kernel', self.kernel), ('ci', self.ci)):
            (self.path / (name + '.xml.txt')).write_text('\n'.join(rows) + '\n')
            self.capture[name + '_sha256'] = hashlib.sha256('\n'.join(rows).encode()).hexdigest()
            self.capture[name + '_records'] = len(rows)
        (self.path / 'capture.json').write_text(json.dumps(self.capture))
        (self.path / 'journal.json').write_text(json.dumps(self.journal))
        return boundary.check(json.loads((self.path / 'capture.json').read_text()),
                              json.loads((self.path / 'journal.json').read_text()),
                              boundary.lines(self.path / 'kernel.xml.txt'),
                              boundary.lines(self.path / 'ci.xml.txt'))

    def test_accepts_serialized_boundary(self):
        self.assertEqual(self.replay()['ci_records'], 3)

    def test_cli_accepts_bom_prefixed_metadata(self):
        self.replay()
        kernel_path = self.path / 'kernel.xml.txt'
        ci_path = self.path / 'ci.xml.txt'
        for name, path in (('kernel', kernel_path), ('ci', ci_path)):
            self.capture[name + '_sha256'] = hashlib.sha256(path.read_bytes()).hexdigest()
        raw_files = {'etl': self.path / 'kernel.etl', 'ci_evtx': self.path / 'ci.evtx'}
        for name, path in raw_files.items():
            path.write_bytes(name.encode())
            self.capture[name + '_sha256'] = hashlib.sha256(path.read_bytes()).hexdigest()
        capture_path = self.path / 'capture.json'
        journal_path = self.path / 'journal.json'
        capture_path.write_text(json.dumps(self.capture), encoding='utf-8-sig')
        journal_path.write_text(json.dumps(self.journal), encoding='utf-8-sig')
        command = [sys.executable, spec.origin, '--capture', str(capture_path),
             '--journal', str(journal_path), '--kernel', str(kernel_path),
             '--ci', str(ci_path)]
        result = subprocess.run(command, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('evidence=launch_boundary', result.stdout)
        incomplete = subprocess.run(command + ['--require-native-receipt'],
                                    capture_output=True, text=True)
        self.assertEqual(incomplete.returncode, 1)
        self.assertIn('independent launch receipt required', incomplete.stderr)
        for path in (*raw_files.values(), kernel_path, ci_path):
            original = path.read_bytes()
            path.write_bytes(original + b'x')
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 1, path.name)
            self.assertIn(f'{path.name} hash mismatch', result.stderr)
            self.assertNotIn('evidence=launch_boundary', result.stdout)
            path.write_bytes(original)

    def test_cli_rejects_inconsistent_native_receipt(self):
        self.replay()
        receipt = dict(source='Win32_Process snapshot before workload',
                       root={**self.journal['root'], 'session': 1},
                       worker={**self.journal['worker'], 'session': 1, 'parent': 99})
        receipt_path = self.path / 'launch-receipt.json'
        receipt_path.write_text(json.dumps(receipt))
        self.journal['receipt_sha256'] = hashlib.sha256(receipt_path.read_bytes()).hexdigest()
        for name in ('kernel', 'ci'):
            self.capture[name + '_sha256'] = hashlib.sha256(
                (self.path / (name + '.xml.txt')).read_bytes()).hexdigest()
        for name, data in (('etl', b'etl'), ('ci_evtx', b'evtx')):
            (self.path / ('kernel.etl' if name == 'etl' else 'ci.evtx')).write_bytes(data)
            self.capture[name + '_sha256'] = hashlib.sha256(data).hexdigest()
        (self.path / 'capture.json').write_text(json.dumps(self.capture))
        (self.path / 'journal.json').write_text(json.dumps(self.journal))
        result = subprocess.run([sys.executable, spec.origin, '--capture', str(self.path / 'capture.json'),
                                 '--journal', str(self.path / 'journal.json'),
                                 '--kernel', str(self.path / 'kernel.xml.txt'),
                                 '--ci', str(self.path / 'ci.xml.txt')], capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn('launch receipt disagrees with journal', result.stderr)

    def test_rejects_foreign_logger_and_boot(self):
        for field, value in (('logger', 'other'), ('boot', '2026-11-18T16:59:00Z')):
            with self.subTest(field=field):
                self.journal[field] = value
                with self.assertRaisesRegex(ValueError, field):
                    self.replay()
                self.journal[field] = self.capture[field]

    def test_rejects_pid_reuse_and_mismatched_birth(self):
        self.journal['worker']['create_time'] = str(int(WORKER_FILETIME) - 1)
        with self.assertRaisesRegex(ValueError, 'birth absent'):
            self.replay()

    def test_rejects_substituted_xml_and_missing_ci_bracket(self):
        self.replay()
        with (self.path / 'kernel.xml.txt').open('a') as stream:
            stream.write('substituted\n')
        with self.assertRaisesRegex(ValueError, 'digest mismatch'):
            boundary.check(self.capture, self.journal, boundary.lines(self.path / 'kernel.xml.txt'), self.ci)
        self.ci.pop()
        with self.assertRaisesRegex(ValueError, 'missing CI brackets'):
            self.replay()

    def test_rejects_matched_ci_bookmark_from_before_boot(self):
        earlier = '2026-11-21T14:58:59Z'
        self.ci[0] = self.ci[0].replace(START, earlier)
        self.journal['ci_before']['utc'] = earlier
        with self.assertRaisesRegex(ValueError, 'invalid CI continuity'):
            self.replay()

    def test_rejects_ci_gap(self):
        self.ci.pop(1)
        with self.assertRaisesRegex(ValueError, 'CI record gap'):
            self.replay()


if __name__ == '__main__':
    unittest.main()
