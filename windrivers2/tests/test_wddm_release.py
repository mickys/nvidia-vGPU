#!/usr/bin/env python3
"""Verify release compiler argument forwarding without running signing tools."""
import configparser
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from package_wddm_release import (encode_flag_tokens, read_flag_tokens, release_build_option, write_build_flags)

STAGE = 'OSVGPU_COMPILER_STAGE_ARGS'


class ReleaseCompilerArguments(unittest.TestCase):
    def test_caller_relative_paths_and_executable(self):
        paths = ["compiler build", "frontend's source", "frontend.dll", "gcc$runtime.dll"]
        words = ['--objdump=./bin/obj dump', '--standalone', *paths]
        normalized = release_build_option(f'{STAGE}={shlex.join(words)}')
        self.assertEqual(shlex.split(normalized.split('=', 1)[1].replace('$$', '$')),
                         [f'--objdump={Path.cwd()}/./bin/obj dump', '--standalone',
                          *(str(Path(path).resolve()) for path in paths)])

    def test_tool_lookup_through_directory_symlink(self):
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
            root = Path(directory)
            (root / 'real' / 'sub').mkdir(parents=True)
            (root / 'alias').symlink_to('real/sub')
            tool = root / 'real' / 'objdump'
            tool.touch()
            relative = f'{root.name}/alias/../objdump'
            forwarded = release_build_option(f'{STAGE}=--objdump={relative}')
            option, = shlex.split(forwarded.split('=', 1)[1])
            self.assertTrue(tool.samefile(option.removeprefix('--objdump=')))

    def test_defaults_and_unrelated_option(self):
        for argument in [f'{STAGE}=', 'SDK_SHARED=/sdk shared', f'{STAGE}=--objdump=tool-name']:
            with self.subTest(argument=argument):
                self.assertEqual(release_build_option(argument), argument)

    def test_bad_staging_input(self):
        for words in ["--standalone one two three", "--destination elsewhere", "'unterminated"]:
            with self.subTest(words=words), self.assertRaises(ValueError):
                release_build_option(f'{STAGE}={words}')

    def test_make_preserves_staging_words(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            capture = root / 'python3'
            capture.write_text(f'#!{sys.executable}\n'
                               'import json, sys\n'
                               'print(json.dumps(sys.argv[1:]))\n')
            capture.chmod(0o700)
            paths = ["a space", "b'quote", 'c"dquote', 'd$(literal)#sign']
            words = shlex.join(['--standalone', *paths])
            env = os.environ.copy()
            for name in ('MAKEFLAGS', 'MFLAGS', 'MAKEOVERRIDES'):
                env.pop(name, None)
            env['PATH'] = os.pathsep.join([str(root), env['PATH']])
            result = subprocess.check_output(
                ['make', '-s', 'wddm-release', f'{STAGE}={words.replace("$", "$$")}'],
                cwd=ROOT, env=env, text=True)
            args = json.loads(result)
            self.assertEqual(args[0], 'tools/package_wddm_release.py')
            self.assertIn(f'{STAGE}={words}', args)


class ReleaseBuildFlags(unittest.TestCase):
    def test_named_stamps_and_normalized_interface(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(['make', '-s', 'release-build-flags', f'BUILD={root}',
                            'OSVGPU_D3D_UMD_INTERFACE_VERSION=45059',
                            'OSVGPU_EXPERIMENTAL_D3D10_1=1', 'OSVGPU_DDI_TRACE=1',
                            'OSVGPU_KMD_SYMBOLS=0', 'OSVGPU_INTERNAL_ALPHA_COVERAGE_1X=0'],
                           cwd=ROOT, check=True)
            umd = (root / 'umd-trace.config').read_text()
            output = root / 'BUILD-FLAGS'
            write_build_flags(root, output)
            flags = configparser.ConfigParser()
            flags.read(output)
            self.assertEqual(flags['SYS']['OSVGPU_KMD_SYMBOLS'], '0')
            self.assertEqual(flags['UMD']['OSVGPU_D3D_UMD_INTERFACE_VERSION'], '0xB003')
            self.assertEqual(flags['UMD']['OSVGPU_EXPERIMENTAL_D3D10_1'], '1')
            for invalid in (umd + 'OSVGPU_DDI_TRACE=1\n',
                            umd.replace('TRACE=1', 'TRACE=secret'),
                            umd.replace('45059', '4294967296'),
                            umd.replace('OSVGPU_DDI_TRACE=1\n', ''),
                            umd.replace('OSVGPU_INTERNAL_ALPHA_COVERAGE_1X=0\n', ''),
                            umd.replace('ALPHA_COVERAGE_1X=0', 'ALPHA_COVERAGE_1X=1'),
                            umd + 'OSVGPU_UNKNOWN=0\n'):
                (root / 'umd-trace.config').write_text(invalid)
                with self.assertRaises(ValueError):
                    write_build_flags(root, output)


class VulkanArgvRecord(unittest.TestCase):
    def test_round_trip_repeated_whitespace_and_utf8_path(self):
        tokens = ['-DOSVGPU_REVIEW_PROBE=one  two   three', '-I/tmp/路径 with spaces', '']
        encoded = encode_flag_tokens(tokens)
        with tempfile.TemporaryDirectory() as directory:
            record = Path(directory) / 'record'
            record.write_bytes(encoded)
            self.assertEqual(read_flag_tokens(record), tokens)

    def test_actual_make_producer_round_trip(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            record = root / 'vulkan-icd-argv.record'
            spaced = '-DOSVGPU_REVIEW_PROBE=one  two   three'
            unicode = '-I/tmp/路径 with spaces'
            compiler = root / 'capture-compiler.py'
            capture = root / 'compiler-argv.json'
            compiler.write_text(
                'import json, sys\n'
                'from pathlib import Path\n'
                'Path(sys.argv[1]).write_text(json.dumps(sys.argv[2:]))\n'
            )
            dll = root / 'osvgpu-vulkan-icd.dll'
            subprocess.run(
                ['make', '-s', f'BUILD={root}',
                 f'WINCXX={shlex.join([sys.executable, str(compiler), str(capture)])}',
                 str(dll), str(record)],
                cwd=ROOT, check=True, env={
                    **os.environ,
                    'VULKAN_ICD_TRIAL_FLAGS': shlex.quote(spaced),
                    'VULKAN_ICD_SUBGROUP_FLAGS': shlex.quote(unicode),
                },
            )
            actual = json.loads(capture.read_text())
            self.assertIn(spaced, actual)
            self.assertIn(unicode, actual)
            self.assertEqual(read_flag_tokens(record), actual)

    def test_release_stamp_includes_actual_tokens(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(['make', '-s', 'release-build-flags', f'BUILD={root}',
                            'OSVGPU_KMD_SYMBOLS=0',
                            'VULKAN_ICD_TRIAL_FLAGS=' + shlex.quote('-DNAME=a  b'),
                            'VULKAN_ICD_SUBGROUP_FLAGS=' + shlex.quote('-I/tmp/路径')],
                           cwd=ROOT, check=True)
            output = root / 'BUILD-FLAGS'
            write_build_flags(root, output)
            self.assertIn(b'[UMD]', output.read_bytes())
            argv = root / 'VULKAN-ICD-ARGV'
            self.assertEqual(argv.read_bytes(), (root / 'vulkan-icd-argv.record').read_bytes())
            self.assertIn(b'-DNAME=a  b'.hex().encode(), argv.read_bytes())
            self.assertIn('-DNAME=a  b', read_flag_tokens(root / 'vulkan-icd-argv.record'))
            self.assertIn('-I/tmp/路径', read_flag_tokens(root / 'vulkan-icd-argv.record'))


if __name__ == '__main__':
    unittest.main()
