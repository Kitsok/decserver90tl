#!/usr/bin/python3
"""Read package configuration and execute the prebuilt DECserver runtime."""
import argparse
import configparser
import os
from pathlib import Path
import re
import tempfile


CONFIG = '/etc/decserver90tl/config.ini'


def read_config(path=CONFIG):
    config = configparser.ConfigParser(interpolation=None)
    with open(path) as source:
        config.read_file(source)
    if config.defaults() or set(config.sections()) != {'network', 'emulator', 'serialsim'}:
        raise ValueError('configuration requires exactly [network], [emulator], [serialsim]')
    if set(config['network']) != {'bridge', 'tap'} or set(config['emulator']) != {'trace'}:
        raise ValueError('unknown or missing network/emulator setting')
    bridge, tap = (config['network'][key].strip() for key in ('bridge', 'tap'))
    for name in (bridge, tap):
        if not re.fullmatch(r'[A-Za-z0-9_.-]{1,15}', name) or name in ('.', '..'):
            raise ValueError('invalid interface name')
    if bridge == tap:
        raise ValueError('bridge and TAP names must differ')
    ports = {}
    for port, device in config['serialsim'].items():
        if port not in tuple(map(str, range(2, 9))) or not re.fullmatch(r'/dev/ttyPipeA[0-6]', device.strip()):
            raise ValueError('serialsim entries must map ports 2..8 to /dev/ttyPipeA0..A6')
        ports[int(port)] = device.strip()
    if len(set(ports.values())) != len(ports):
        raise ValueError('serialsim devices must be distinct')
    return bridge, tap, ports, config.getboolean('emulator', 'trace')


def seed_state(state):
    # Run as the service user, never write into a user-writable tree as root.
    seed = Path('/usr/share/decserver90tl/configram.seed')
    if not seed.is_file():
        return
    directory = state/'ds90tl'
    directory.mkdir(mode=0o750, parents=True, exist_ok=True)
    target = directory/'configram'
    if target.exists() or target.is_symlink():
        return
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=directory, prefix='.seed-', delete=False) as output:
            temporary = Path(output.name)
            output.write(seed.read_bytes())
            output.flush()
            os.fsync(output.fileno())
        try:
            os.link(temporary, target)  # atomic; never replace existing state
        except FileExistsError:
            pass
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', default=CONFIG)
    parser.add_argument('--check-config', action='store_true')
    args = parser.parse_args()
    bridge, tap, ports, trace = read_config(args.config)
    if args.check_config:
        print(f'Configuration OK: bridge={bridge} tap={tap} serialsim_ports={sorted(ports)} trace={trace}')
        return
    if os.geteuid() == 0:
        raise ValueError('start decserver90tl.service; the emulator runs as its dedicated unprivileged user')
    root = Path(__file__).resolve().parent
    runtime = Path(os.environ.get('RUNTIME_DIRECTORY', '/run/decserver90tl'))
    state = Path(os.environ.get('STATE_DIRECTORY', '/var/lib/decserver90tl'))
    seed_state(state)
    roms = runtime/'roms/ds90tl'
    roms.mkdir(parents=True, exist_ok=True)
    image = roms/'mneng3.sys'
    if not image.exists():
        image.symlink_to(root/'firmware/MNENG3.SYS')
    cfg = tempfile.mkdtemp(prefix='cfg-', dir=runtime)
    env = os.environ.copy()
    for port in range(1, 9):
        env.pop(f'DS90_SERIALSIM_{port}', None)
    env.pop('DS90_TAP_PCAP', None)
    env.update(DS90_ROM_ALIGNMENT_ASSIST='1', DS90_RAM_WAIT_CYCLES='1',
               DS90_DELAY_ACCEL='1', DS90_DUART_LAZY='1', DS90_UART_PROBE_PORT='0',
               DS90_SERIAL_PTY='1', DS90_SERIAL_CONTROL=str(runtime/'serial-control.sock'),
               DS90_TAP_NAME=tap, DS90_TRACE='1' if trace else '0',
               SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy')
    for port, device in ports.items():
        env[f'DS90_SERIALSIM_{port}'] = device
    binary = root/'build/mame-ds90tl'
    command = [str(binary), 'ds90tl', '-noreadconfig', '-video', 'none', '-sound', 'none',
               '-throttle', '-seconds_to_run', '0', '-skip_gameinfo', '-networkprovider', 'taptun',
               '-rompath', str(roms.parent), '-cfg_directory', cfg, '-nvram_directory', str(state)]
    print(f'Starting DECserver: bridge={bridge} tap={tap} state={state}', flush=True)
    os.execve(binary, command, env)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, configparser.Error) as error:
        raise SystemExit(f'decserver90tl: {error}')
