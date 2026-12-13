#!/usr/bin/env python3
"""Capture one MNENG3 NVRAM snapshot per command on a private offline copy."""

import argparse
from contextlib import contextmanager
import hashlib
from pathlib import Path
import re
import shutil

from inspect_nvram import inspect_image
from verify_settings import Session


# name, DEFINE arguments, LIST target, expected console text, decoded fields
CHANGES = (
    ('server-name', 'SERVER NAME NVRAM123', 'SERVER', r'Name:\s+NVRAM123', {'name': 'NVRAM123'}),
    ('server-number', 'SERVER NUMBER 12345', 'SERVER', r'Number:\s+12345', {'number': 12345}),
    ('port2-access', 'PORT 2 ACCESS REMOTE', 'PORT 2', r'Access:\s+Remote', {'access': 'remote'}),
    ('port8-access', 'PORT 8 ACCESS REMOTE', 'PORT 8', r'Access:\s+Remote', {'access': 'remote'}),
    ('port8-flow', 'PORT 8 FLOW CONTROL DSR', 'PORT 8', r'Flow Control:\s+DSR', {'flow_control': 'dsr'}),
    ('port8-speed', 'PORT 8 SPEED 19200', 'PORT 8', r'Input Speed:\s+19200',
     {'input_speed_bps': 19200, 'output_speed_bps': 19200}),
    ('port7-name', 'PORT 7 NAME NVRAMPORT7', 'PORT 7', r'Name:\s+NVRAMPORT7', {'name': 'NVRAMPORT7'}),
    ('port8-parity', 'PORT 8 PARITY EVEN', 'PORT 8', r'Parity:\s+Even', {'parity': 'even'}),
    ('port8-character-size', 'PORT 8 CHARACTER SIZE 7', 'PORT 8', r'Character Size:\s+7', {'character_size': 7}),
)


@contextmanager
def boot(destination, stage):
    instance = destination / 'instance'
    session = Session(instance, stage, ('--log-file', str(destination / f'{stage}.log')))
    try:
        session.login()
        session.privilege()
        yield session
    finally:
        session.stop()


def save_snapshot(destination, name, data):
    (destination / name).write_bytes(data)
    print(f'{name} {hashlib.sha256(data).hexdigest()}', flush=True)


def check_response(session, command, expected):
    response = session.command(command)
    if 'Local -' in response or not re.search(expected, response):
        raise RuntimeError(f'{command} did not match {expected!r}: {response!r}')


def verify(destination, seed):
    original = seed.read_bytes()
    store = destination / 'instance/nvram/ds90tl/configram'
    store.parent.mkdir(parents=True)
    shutil.copyfile(seed, store)
    with boot(destination, 'write') as session:
        raw = store.read_bytes()
        save_snapshot(destination, '00-baseline', raw)
        for step, (name, change, target, expected, fields) in enumerate(CHANGES, 1):
            command = f'DEFINE {change}'
            check_response(session, command, r'(?:^|[\r\n])Local> ')
            check_response(session, f'LIST {target}', expected)
            session.wait(lambda: store.read_bytes() != raw, 25)
            raw = store.read_bytes()
            save_snapshot(destination, f'{step:02d}-{name}', raw)
            parsed = inspect_image(raw)
            record = parsed['server'] if target == 'SERVER' else parsed['ports'][int(target.split()[1])]
            settings = record['settings']
            if settings is None or any(settings[key] != value for key, value in fields.items()):
                raise RuntimeError(f'{command}: decoded record does not match {fields}: {record}')
    with boot(destination, 'restart') as session:
        for _, _, target, expected, _ in CHANGES:
            check_response(session, f'LIST {target}', expected)
        for target in ('SERVER', 'PORT 2', 'PORT 7', 'PORT 8'):
            print(repr(session.command(f'SHOW {target}')))
    final = store.read_bytes()
    save_snapshot(destination, '10-restart', final)
    if final != raw:
        raise RuntimeError('The persistent image changed during restart')
    if seed.read_bytes() != original:
        raise RuntimeError('The seed changed during the experiment')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--nvram-seed', required=True, type=Path, help='initialized store with default tested settings')
    parser.add_argument('--output', required=True, type=Path, help='new directory for private copies and logs')
    args = parser.parse_args()
    seed = args.nvram_seed / 'ds90tl/configram'
    if not seed.is_file():
        parser.error(f'no seed at {seed}')
    destination = args.output.resolve()
    try:
        destination.mkdir(mode=0o700)
    except OSError as error:
        parser.error(str(error))
    verify(destination, seed)


if __name__ == '__main__':
    main()
