#!/usr/bin/env python3
"""Create DECserver ARM64 and serialsim DKMS packages from prebuilt artifacts."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import posixpath
import shutil
import struct
import subprocess
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TEMPLATES = ROOT/'packaging/debian'
MODULE_VERSION = '0.0.0+git60c0f40'
DRIVER_VERSION = MODULE_VERSION+'-1'


def copy(source, target, mode=0o644):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)
    target.chmod(mode)


def extract_bundle(archive, destination):
    # Bundles contain relative file symlinks for common licenses. Disallow
    # special files, hard links, duplicate names and symlink ancestors.
    with tarfile.open(archive, 'r:gz') as tar:
        members = tar.getmembers()
        names = set()
        for member in members:
            path = PurePosixPath(member.name)
            if (path.is_absolute() or '..' in path.parts or not path.parts
                    or str(path) != member.name.rstrip('/')
                    or path.parts[0] != 'decserver90tl' or member.name in names
                    or not (member.isfile() or member.isdir() or member.issym())):
                raise ValueError(f'unsupported bundle member: {member.name}')
            names.add(member.name)
            if member.issym():
                target = posixpath.normpath(posixpath.join(posixpath.dirname(member.name), member.linkname))
                if member.linkname.startswith('/') or target.split('/')[0] != 'decserver90tl':
                    raise ValueError(f'unsafe bundle symlink: {member.name}')
        links = {m.name for m in members if m.issym()}
        if any(str(parent) in links for m in members for parent in PurePosixPath(m.name).parents):
            raise ValueError('bundle contains a symlink directory')
        # Validation above also supports Python versions without tar filters.
        options = {'filter': 'data'} if hasattr(tarfile, 'data_filter') else {}
        tar.extractall(destination, members=members, **options)
    return destination/'decserver90tl'


def verify_bundle(bundle):
    base = bundle.resolve()
    checked = set()
    for line in (bundle/'SHA256SUMS').read_text().splitlines():
        digest, relative = line.split('  ', 1)
        path = bundle/relative
        if (relative in checked or not path.resolve().is_relative_to(base) or not path.is_file()
                or hashlib.sha256(path.read_bytes()).hexdigest() != digest):
            raise ValueError(f'bundle checksum/path mismatch: {relative}')
        checked.add(relative)
    required = {'build/mame-ds90tl', 'build/mame-ds90tl.bin', 'firmware/MNENG3.SYS',
                'BUILD-TARGET.json', 'BUILD-PACKAGES.json'}
    if not required <= checked:
        raise ValueError('bundle manifest is missing required runtime files')
    target = json.loads((bundle/'BUILD-TARGET.json').read_text())
    if target.get('architecture') != 'aarch64':
        raise ValueError('an AArch64 nanovax runtime bundle is required')
    data = (bundle/'build/mame-ds90tl.bin').read_bytes()[:64]
    if len(data) < 64 or data[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<H', data, 18)[0] != 183:
        raise ValueError('runtime executable is not little-endian ELF64 AArch64')
    firmware = bundle/'firmware/MNENG3.SYS'
    if hashlib.sha256(firmware.read_bytes()).hexdigest() != 'a3764087d79df64eb7124056824652cf23b558fcae2029f887e4a37a3db49ad3':
        raise ValueError('unexpected MNENG3 firmware')
    for path in bundle.rglob('*'):
        if path.is_symlink() and not path.resolve().is_relative_to(base):
            raise ValueError(f'bundle symlink escapes its root: {path}')


def control(stage, package, version, arch, depends, description):
    directory = stage/'DEBIAN'
    directory.mkdir()
    size = (sum(p.stat().st_size for p in stage.rglob('*') if p.is_file())+1023)//1024
    (directory/'control').write_text(f'''Package: {package}
Version: {version}
Architecture: {arch}
Maintainer: DECserver emulator maintainers <root@localhost>
Section: misc
Priority: optional
Installed-Size: {size}
Depends: {depends}
Description: {description}
''')
    return directory


def stage_driver(stage):
    source = ROOT/'packaging/serialsim/source'
    for line in (source/'SHA256SUMS').read_text().splitlines():
        digest, name = line.split('  ', 1)
        if hashlib.sha256((source/name).read_bytes()).hexdigest() != digest:
            raise ValueError(f'pinned serialsim source changed: {name}')
    for name in ('serialsim.c', 'Makefile', 'include/linux/serialsim.h', 'README.rst'):
        copy(source/name, stage/f'usr/src/serialsim-{MODULE_VERSION}'/name)
    copy(ROOT/'packaging/serialsim/dkms.conf', stage/f'usr/src/serialsim-{MODULE_VERSION}/dkms.conf')
    configs = {
        'serialsim.conf': 'etc/modprobe.d/serialsim.conf',
        'modules-load.conf': 'etc/modules-load.d/serialsim.conf',
        '70-serialsim.rules': 'etc/udev/rules.d/70-serialsim.rules',
    }
    for name, destination in configs.items():
        copy(ROOT/'packaging/serialsim'/name, stage/destination)
    doc = stage/'usr/share/doc/serialsim-dkms'
    copy(source/'UPSTREAM.md', doc/'copyright')
    copy(ROOT/'packaging/serialsim/README.md', doc/'README.md')
    directory = control(stage, 'serialsim-dkms', DRIVER_VERSION, 'all',
                        'dkms (>= 2.8), gcc, make, kmod, udev',
                        'Serialsim virtual UART pairs, built for each kernel using DKMS\n'
                        ' Provides seven pipe TTY pairs and modem-control ioctls.\n'
                        ' Matching kernel headers/build files are required on the target.')
    (directory/'conffiles').write_text(''.join('/'+p+'\n' for p in configs.values()))
    for script in ('postinst', 'prerm'):
        copy(TEMPLATES/('driver-'+script), directory/script, 0o755)


def stage_runtime(stage, bundle, version, seed=None):
    lib = stage/'usr/lib/decserver90tl'
    lib.mkdir(parents=True)
    shutil.copytree(bundle/'build', lib/'build')
    shutil.copytree(bundle/'firmware', lib/'firmware')
    for name in ('runtime.py', 'network.py'):
        copy(TEMPLATES/name, lib/name)
    copy(TEMPLATES/'decserver90tl', stage/'usr/sbin/decserver90tl', 0o755)
    copy(TEMPLATES/'config.ini', stage/'etc/decserver90tl/config.ini')
    for name in ('decserver90tl.service', 'decserver90tl-network.service'):
        copy(TEMPLATES/name, stage/'usr/lib/systemd/system'/name)
    doc = stage/'usr/share/doc/decserver90tl'
    for name in ('BUILD-TARGET.json', 'BUILD-PACKAGES.json'):
        copy(bundle/name, doc/name)
    for name in ('DEBIAN-PACKAGE.md', 'settings-storage.md'):
        copy(ROOT/name, doc/name)
    shutil.copytree(bundle/'licenses', doc/'licenses', symlinks=True)
    (doc/'copyright').write_text('''DECserver simulator and bundled MAME runtime.
See licenses/ for retained upstream license and copyright notices.
MNENG3.SYS is the unchanged Digital Networks firmware supplied by the user.
This private package does not assert additional firmware redistribution rights.
''')
    if seed:
        if seed.stat().st_size != 65536:
            raise ValueError('--nvram-seed must be the 65536-byte ds90tl/configram file')
        copy(seed, stage/'usr/share/decserver90tl/configram.seed', 0o600)
    directory = control(stage, 'decserver90tl', version, 'arm64',
                        f'python3 (>= 3.9), libc6 (>= 2.36), adduser, iproute2, kmod, udev, '
                        f'init-system-helpers, systemd, serialsim-dkms (>= {DRIVER_VERSION})',
                        'DECserver 90TL firmware emulator with TAP and serialsim devices\n'
                        ' Runs prebuilt MNENG3/CPU32 emulation with private runtime libraries.\n'
                        ' Configuration selects an existing bridge and serialsim port mappings.\n'
                        ' Installation does not enable or start the service.')
    (directory/'conffiles').write_text('/etc/decserver90tl/config.ini\n')
    for script in ('postinst', 'prerm', 'postrm'):
        copy(TEMPLATES/('runtime-'+script), directory/script, 0o755)


def main():
    os.umask(0o022)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bundle', type=Path, default=ROOT/'build/aarch64/decserver90tl-nanovax.tar.gz',
                        help='Existing AArch64 archive or extracted bundle directory')
    parser.add_argument('--version', default=None, help='Debian runtime package version')
    parser.add_argument('--output', type=Path, default=ROOT/'build/debian')
    parser.add_argument('--nvram-seed', type=Path, help='Optional initial configram; never overwrites target settings')
    args = parser.parse_args()
    for command in ('dpkg', 'dpkg-deb'):
        if not shutil.which(command):
            raise SystemExit(f'{command} is required (Debian/Ubuntu: dpkg)')
    if not args.bundle.exists():
        raise SystemExit(f'Missing bundle: {args.bundle}\nCreate it with ./buildaarch64.sh, or pass --bundle PATH.')
    version = args.version
    if version is None:
        revision = subprocess.check_output(['git', '-C', str(ROOT), 'show', '-s', '--format=%ct.%h', 'HEAD'], text=True).strip()
        version = '0.1.0+git'+revision
    subprocess.run(['dpkg', '--validate-version', version], check=True)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='deb-stage-', dir=output) as temporary:
        work = Path(temporary)
        bundle = args.bundle.resolve() if args.bundle.is_dir() else extract_bundle(args.bundle, work/'bundle')
        verify_bundle(bundle)
        driver, runtime = work/'driver', work/'runtime'
        driver.mkdir(); runtime.mkdir()
        stage_driver(driver)
        stage_runtime(runtime, bundle, version, args.nvram_seed)
        # Output first goes to staging so a failed run cannot truncate a package.
        generated = []
        for stage, name in ((driver, f'serialsim-dkms_{DRIVER_VERSION}_all.deb'),
                            (runtime, f'decserver90tl_{version}_arm64.deb')):
            for path in stage.rglob('*'):
                if path.is_symlink():
                    continue
                if path.is_dir():
                    path.chmod(0o755)
                elif path.relative_to(stage).as_posix() == 'usr/share/decserver90tl/configram.seed':
                    path.chmod(0o600)
                else:
                    path.chmod(0o755 if path.stat().st_mode & 0o111 else 0o644)
            archive = work/name
            subprocess.run(['dpkg-deb', '--root-owner-group', '-Zgzip', '-z6', '--build', str(stage), str(archive)], check=True)
            generated.append((archive, output/name))
        for source, destination in generated:
            os.replace(source, destination)
            print(destination)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError, tarfile.TarError) as error:
        raise SystemExit(f'Packaging failed: {error}')
