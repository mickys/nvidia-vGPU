#!/usr/bin/env python3
"""Build and authenticate the final bytes of one signed WDDM release."""
import argparse
import ctypes
import hashlib
import os
from pathlib import Path
import re
import shlex
import subprocess
import tarfile
from tempfile import TemporaryDirectory

from stage_shader_compiler import add_input_arguments


def clean_revision():
    revision = subprocess.check_output(
        ['git', 'rev-parse', '--verify', 'HEAD^{commit}'], text=True).strip()
    if subprocess.check_output(['git', 'status', '--porcelain', '--untracked-files=no']):
        raise ValueError('a release requires a clean tracked Git checkout')
    return revision


def export_source(revision, source):
    root = Path(subprocess.check_output(
        ['git', 'rev-parse', '--show-toplevel'], text=True).rstrip('\n'))
    subtree = Path.cwd().relative_to(root).as_posix()
    # Archive the pinned subtree, independent of the checkout and index.
    source.mkdir()
    with subprocess.Popen(
            ['git', 'archive', '--format=tar', f'{revision}:{subtree}'],
            cwd=root, stdout=subprocess.PIPE) as archive:
        with tarfile.open(fileobj=archive.stdout, mode='r|') as tar:
            for entry in tar:
                if not (entry.isfile() or entry.isdir()):
                    raise ValueError(f'unsupported source archive entry: {entry.name}')
                tar.extract(entry, source, filter='data')
        if archive.wait():
            raise ValueError('could not export the pinned source revision')


def publish(archive, destination):
    # Linux renameat2 performs the existence check and publication atomically,
    # including when another process creates an empty destination directory.
    renameat2 = ctypes.CDLL(None, use_errno=True).renameat2
    renameat2.argtypes = (ctypes.c_int, ctypes.c_char_p, ctypes.c_int,
                          ctypes.c_char_p, ctypes.c_uint)
    renameat2.restype = ctypes.c_int
    at_fdcwd = -100
    rename_noreplace = 1
    if renameat2(at_fdcwd, os.fsencode(archive), at_fdcwd,
                 os.fsencode(destination), rename_noreplace):
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error), destination)


def release_build_option(option):
    name, _, arguments = option.partition('=')
    if name != 'OSVGPU_COMPILER_STAGE_ARGS':
        return option
    parser = argparse.ArgumentParser(add_help=False, exit_on_error=False)
    add_input_arguments(parser)
    parser.set_defaults(objdump=None)
    try:
        inputs = parser.parse_args(shlex.split(arguments))
    except argparse.ArgumentError as error:
        raise ValueError(f'invalid compiler staging arguments: {error}') from error
    options = []
    if inputs.objdump is not None:
        objdump = inputs.objdump
        if os.sep in objdump:
            objdump = os.path.join(os.getcwd(), objdump)
        options.append(f'--objdump={objdump}')
    if inputs.standalone:
        options.extend(['--standalone', *(str(path.resolve()) for path in inputs.standalone)])
    # The submake expands dollars once before the recipe shell sees these words.
    return name + '=' + shlex.join(options).replace('$', '$$')


def encode_flag_tokens(tokens):
    """Encode compiler argv tokens losslessly as UTF-8 byte lengths and hex."""
    lines = ['[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n']
    for token in tokens:
        data = token.encode('utf-8', errors='strict')
        lines.append(f'{len(data)}:{data.hex()}\n')
    return ''.join(lines).encode('ascii')


def read_flag_tokens(path):
    raw = path.read_bytes()
    prefix = b'[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n'
    if not raw.startswith(prefix) or not raw.endswith(b'\n'):
        raise ValueError('invalid Vulkan driver flag record header')
    tokens = []
    for line in raw[len(prefix):].splitlines():
        length, separator, encoded = line.partition(b':')
        if not separator or not length.isdigit() or len(encoded) % 2:
            raise ValueError('invalid Vulkan driver flag record')
        try:
            data = bytes.fromhex(encoded.decode('ascii'))
            token = data.decode('utf-8', errors='strict')
        except (ValueError, UnicodeDecodeError) as error:
            raise ValueError('invalid Vulkan driver flag record encoding') from error
        if len(data) != int(length):
            raise ValueError('invalid Vulkan driver flag record length')
        tokens.append(token)
    return tokens


def write_build_flags(build, output):
    sections = []
    recorded = {}
    for component, stamp in [('SYS', 'kmd-symbols.config'), ('UMD', 'umd-trace.config')]:
        flags = {}
        for line in (build / stamp).read_text().splitlines():
            name, _, value = line.partition('=')
            if not re.fullmatch(r'OSVGPU_[A-Z0-9_]+', name) or name in flags:
                raise ValueError(f'invalid {component} build flag name')
            if name == 'OSVGPU_D3D_UMD_INTERFACE_VERSION':
                if not re.fullmatch(r'0[xX][0-9a-fA-F]{1,8}|0|[1-9][0-9]{0,9}', value):
                    raise ValueError('expected a numeric UMD interface version')
                interface = int(value, 0)
                if interface > 0xffffffff:
                    raise ValueError('UMD interface version exceeds 32 bits')
                value = f'0x{interface:X}'
            elif value not in ('0', '1'):
                raise ValueError(f'{component} {name} must be 0 or 1 for release provenance')
            flags[name] = value
        names = (build / f'{component.lower()}-release-switches').read_text().split()
        if set(names) != flags.keys() or len(names) != len(flags):
            raise ValueError(f'{component} stamp differs from its declared release switches')
        for name, value in flags.items():
            if name in recorded and recorded[name] != value:
                raise ValueError(f'inconsistent SYS and UMD values for {name}')
        recorded.update(flags)
        sections.append(f'[{component}]\n' + ''.join(
            f'{name}={value}\n' for name, value in sorted(flags.items())))
    output.write_text(''.join(sections), encoding='ascii')
    output.with_name('VULKAN-ICD-ARGV').write_bytes(encode_flag_tokens(
        read_flag_tokens(build / 'vulkan-icd-argv.record')))


def package_release(destination, openssl, make, key, cert, ca, ca_key, cert_der, ca_der,
                    build_options):
    build_options = [release_build_option(option) for option in build_options]
    revision = clean_revision()
    destination = destination.absolute()
    if os.path.lexists(destination):
        raise FileExistsError(f'File exists: {destination}')
    destination.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix='.wddm-release-', dir=destination.parent) as scratch:
        scratch = Path(scratch)
        source = scratch / 'source'
        archive = scratch / 'archive'
        package = archive / 'wddm'
        build = scratch / 'build'
        build.mkdir()
        export_source(revision, source)
        expected_inf = (source / 'src/kmd/osvgpu-wddm.inf').read_bytes()

        cert = cert or build / 'osvgpu-test-leaf.pem'
        ca = ca or build / 'osvgpu-test-ca.pem'
        ca_key = ca_key or build / 'osvgpu-test-ca-key.pem'
        cert_der = cert_der or build / 'osvgpu-test-leaf.cer'
        ca_der = ca_der or build / 'osvgpu-test-ca.cer'
        options = [
            f'BUILD={build}', f'OSVGPU_PACKAGE_DIR={package}', f'OPENSSL={openssl}',
            f'OSVGPU_CERT={cert}', f'OSVGPU_KEY={key}', f'OSVGPU_CA_CERT={ca}',
            f'OSVGPU_CA_KEY={ca_key}', f'OSVGPU_CERT_DER={cert_der}',
            f'OSVGPU_CA_DER={ca_der}', *build_options,
            f'OSVGPU_CA_SERIAL_ARGS=-CAserial "{build / "ca.srl"}" -CAcreateserial']
        subprocess.run([make, 'release-build-flags', *options], cwd=source,
                       check=True, close_fds=False)
        archive.mkdir()
        flags = archive / 'BUILD-FLAGS'
        write_build_flags(build, flags)
        validated_flags = flags.read_bytes()
        argv_record = archive / 'VULKAN-ICD-ARGV'
        validated_argv = argv_record.read_bytes()
        subprocess.run([make, 'wddm-package', *options], cwd=source,
                       check=True, close_fds=False)
        write_build_flags(build, flags)
        if flags.read_bytes() != validated_flags:
            raise ValueError('build flags changed during packaging')
        if argv_record.read_bytes() != validated_argv:
            raise ValueError('Vulkan compiler arguments changed during packaging')

        inf = package / 'osvgpu-wddm.inf'
        if inf.read_bytes() != expected_inf:
            raise ValueError('packaged INF differs from the recorded source revision')
        versions = re.findall(r'^DriverVer[ \t]*=[ \t]*([^\r\n]+)',
                              inf.read_text(), re.MULTILINE | re.IGNORECASE)
        if len(versions) != 1:
            raise ValueError('packaged INF must have exactly one DriverVer')
        (archive / 'SOURCE-REVISION').write_text(revision + '\n')
        (archive / 'DRIVER-VER').write_text(versions[0].strip() + '\n')
        manifest = archive / 'SHA256SUMS'
        files = sorted([*package.iterdir(), archive / 'SOURCE-REVISION',
                        archive / 'DRIVER-VER', flags, argv_record])
        with manifest.open('w') as output:
            for path in files:
                if path.is_symlink() or not path.is_file():
                    raise ValueError(f'expected a regular release file: {path.name}')
                data = path.read_bytes()
                if re.search(rb'-----BEGIN [A-Z0-9 ]*PRIVATE KEY(?: BLOCK)?-----', data):
                    raise ValueError(f'private key material in release file: {path.name}')
                digest = hashlib.sha256(data).hexdigest()
                output.write(f'{digest}  {path.relative_to(archive).as_posix()}\n')

        signature = archive / 'SHA256SUMS.p7s'
        subprocess.run(
            [openssl, 'cms', '-sign', '-binary', '-md', 'sha256', '-in', manifest,
             '-signer', cert, '-inkey', key, '-outform', 'DER', '-out', signature],
            check=True)
        subprocess.run(
            [openssl, 'cms', '-verify', '-binary', '-inform', 'DER', '-in', signature,
             '-content', manifest, '-nointern', '-certfile', cert, '-CAfile', ca,
             '-purpose', 'any', '-out', '/dev/null'], check=True)
        subprocess.run(['sha256sum', '--strict', '--check', manifest.name],
                       cwd=archive, check=True)
        publish(archive, destination)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('destination', type=Path)
    parser.add_argument('openssl')
    parser.add_argument('make')
    for name in ('key', 'cert', 'ca', 'ca_key', 'cert_der', 'ca_der'):
        parser.add_argument(name, type=lambda path: Path(path) if path else None)
    parser.add_argument('build_options', nargs='*')
    args = parser.parse_args()
    try:
        package_release(**vars(args))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f'{parser.prog}: {error}\n')
