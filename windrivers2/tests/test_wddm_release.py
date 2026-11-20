#!/usr/bin/env python3
"""Verify release compiler argument forwarding without running signing tools."""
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
from package_wddm_release import release_build_option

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


if __name__ == '__main__':
    unittest.main()
