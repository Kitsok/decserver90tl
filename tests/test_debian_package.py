"""One offline package-assembly check; never execute/install target contents."""
import hashlib
import io
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(shutil.which('dpkg-deb') and shutil.which('dpkg'), 'dpkg tools required')
class PackageAssemblyTest(unittest.TestCase):
    def test_runtime_and_dkms_archives_without_installing(self):
        with tempfile.TemporaryDirectory(prefix='ds90-deb-check-', dir='/tmp') as temporary:
            work = Path(temporary)
            bundle = work/'decserver90tl'
            (bundle/'build/lib').mkdir(parents=True)
            (bundle/'firmware').mkdir()
            (bundle/'licenses').mkdir()
            # A non-executable ELF header fixture, not a compiled emulator.
            elf = bytearray(64)
            elf[:6] = b'\x7fELF\x02\x01'
            struct.pack_into('<H', elf, 18, 183)
            (bundle/'build/mame-ds90tl.bin').write_bytes(elf)
            (bundle/'build/mame-ds90tl').write_text('#!/bin/sh\nexit 99\n')
            (bundle/'build/mame-ds90tl').chmod(0o755)
            shutil.copyfile(ROOT/'firmware/MNENG3.SYS', bundle/'firmware/MNENG3.SYS')
            (bundle/'BUILD-TARGET.json').write_text(json.dumps({'architecture': 'aarch64'}))
            (bundle/'BUILD-PACKAGES.json').write_text('{}')
            (bundle/'licenses/fixture').write_text('Package-assembly fixture only.\n')
            files = sorted(p for p in bundle.rglob('*') if p.is_file())
            (bundle/'SHA256SUMS').write_text(''.join(
                hashlib.sha256(p.read_bytes()).hexdigest()+'  '+str(p.relative_to(bundle))+'\n' for p in files))
            source = work/'bundle.tar.gz'
            with tarfile.open(source, 'w:gz') as tar:
                tar.add(bundle, arcname='decserver90tl')
            seed = work/'configram'
            seed.write_bytes(b'\xff'*65536)
            output = work/'debs'
            result = subprocess.run([sys.executable, str(ROOT/'tools/package_deb.py'),
                                     '--bundle', str(source), '--version', '0.1.0',
                                     '--output', str(output), '--nvram-seed', str(seed)],
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
            runtime = output/'decserver90tl_0.1.0_arm64.deb'
            driver = output/'serialsim-dkms_0.0.0+git60c0f40-1_all.deb'
            for package, architecture in ((runtime, 'arm64'), (driver, 'all')):
                actual = subprocess.check_output(['dpkg-deb', '--field', str(package), 'Architecture'], text=True)
                self.assertEqual(actual.strip(), architecture)
                data = subprocess.check_output(['dpkg-deb', '--fsys-tarfile', str(package)])
                with tarfile.open(fileobj=io.BytesIO(data)) as tar:
                    members = {p.name.removeprefix('./'): p for p in tar.getmembers()}
                    self.assertTrue(all(p.uid == 0 and p.gid == 0 for p in members.values()))
                    self.assertFalse(any('courier' in name.lower() for name in members))
                    if package == runtime:
                        self.assertIn('usr/lib/systemd/system/decserver90tl.service', members)
                        self.assertIn('usr/lib/systemd/system/decserver90tl-network.service', members)
                        self.assertEqual(members['usr/share/decserver90tl/configram.seed'].mode, 0o600)
                    else:
                        self.assertIn('usr/src/serialsim-0.0.0+git60c0f40/serialsim.c', members)
                        self.assertIn('usr/src/serialsim-0.0.0+git60c0f40/dkms.conf', members)
                # Parse maintainer scripts as data; do not run any hook.
                control = subprocess.check_output(['dpkg-deb', '--ctrl-tarfile', str(package)])
                with tarfile.open(fileobj=io.BytesIO(control)) as tar:
                    for member in tar.getmembers():
                        if member.name.removeprefix('./') in ('postinst', 'prerm', 'postrm'):
                            subprocess.run(['sh', '-n'], input=tar.extractfile(member).read(), check=True)


if __name__ == '__main__':
    unittest.main()
