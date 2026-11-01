#!/usr/bin/python3
"""Prepare only the configured TAP on an existing bridge; never change uplinks."""
import json
from pathlib import Path
import pwd
import stat
import subprocess
import sys

from runtime import read_config


MARKER = Path('/run/decserver90tl-network/created.json')


def run(*args):
    subprocess.run(args, check=True)


def owned_tap(name, uid):
    path = Path('/sys/class/net')/name
    return ((path/'tun_flags').is_file()
            and int((path/'tun_flags').read_text().strip(), 0) & 2
            and (path/'tun_owner').read_text().strip() == str(uid))


def main():
    if sys.argv[1:] == ['stop']:
        if MARKER.exists():
            record = json.loads(MARKER.read_text())
            path = Path('/sys/class/net')/record['tap']
            if (path.exists() and owned_tap(record['tap'], record['uid'])
                    and (path/'master').resolve().name == record['bridge']):
                run('/sbin/ip', 'link', 'delete', 'dev', record['tap'])
            MARKER.unlink()
        return
    if sys.argv[1:] != ['start']:
        raise ValueError('expected start or stop')
    bridge, tap, ports, _ = read_config()
    uid = pwd.getpwnam('decserver90tl').pw_uid
    if not (Path('/sys/class/net')/bridge/'bridge').is_dir():
        raise ValueError(f'configured bridge {bridge} does not exist')
    run('/sbin/modprobe', 'serialsim')
    run('/bin/udevadm', 'trigger', '--subsystem-match=tty', '--sysname-match=ttyPipe*', '--action=change')
    run('/bin/udevadm', 'settle')
    for device in ports.values():
        if not stat.S_ISCHR(Path(device).stat().st_mode):
            raise ValueError(f'{device} is not a character device')
    path = Path('/sys/class/net')/tap
    created = False
    try:
        if path.exists():
            if not owned_tap(tap, uid):
                raise ValueError(f'{tap} must be a TAP owned by decserver90tl; stop its other owner first')
            master = path/'master'
            if master.exists() and master.resolve().name != bridge:
                raise ValueError(f'{tap} belongs to another bridge')
        else:
            run('/sbin/ip', 'tuntap', 'add', 'dev', tap, 'mode', 'tap', 'user', str(uid))
            created = True
        run('/sbin/ip', 'link', 'set', 'dev', tap, 'master', bridge)
        run('/sbin/ip', 'link', 'set', 'dev', tap, 'up')
        if created:
            MARKER.write_text(json.dumps({'tap': tap, 'bridge': bridge, 'uid': uid})+'\n')
    except Exception:
        if created:
            run('/sbin/ip', 'link', 'delete', 'dev', tap)
        raise


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(f'decserver90tl network: {error}')
