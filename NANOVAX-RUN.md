# Starting DECserver and Courier on nanovax

Verified setup: 2026-11-01. Run the following on **nanovax as kostik**, except
commands explicitly prefixed with sudo. Building is separate from startup.

The connection is:

```text
DEC network -- decbr -- ds90tap -- DECserver
                                  port 1: management PTY
                                  port 2: /dev/ttyPipeA0
                                                |
                                       serialsim kernel driver
                                                |
                                         /dev/ttyPipeB0 -- Courier
```

The DECserver uses 172.20.21.5/24, MAC 02:90:00:00:00:01, and TCP listener
2002 for port 2. Current test settings use 9600 baud, 8 data bits, no parity
and no software flow control. DSR currently means Courier endpoint-ready;
the exact modem ASIC output is not modeled.

## Current running setup

The two transient user units are:

```sh
systemctl --user status decserver90tl-test courier-serialsim-test
```

If those units are still loaded and their directories still exist, restart:

```sh
systemctl --user restart decserver90tl-test
systemctl --user restart courier-serialsim-test
```

To restart only Courier, use only the second command. This interrupts any
current modem session. To stop both cleanly:

```sh
systemctl --user stop courier-serialsim-test decserver90tl-test
```

Current working directories:

```text
DECserver: /dev/shm/ds90-lat-modem.W3F8wp/decserver90tl
Courier:   /dev/shm/courier-serialsim.eeuo7jm0
```

Current logs and state:

```text
DECserver run/supervisor.log           launcher output
DECserver run/interactive.log          emulator notices/errors
DECserver run/validated-server/ds90tl/configram
Courier   run/supervisor.log           modem runtime output
Courier   run/settings.nvram           modem settings
Courier   test.ini                    runtime configuration
```

These units run independently of the SSH command that starts them. They are
transient, are not enabled for boot, and their RAM directories disappear on
reboot. After a stopped transient unit has been unloaded, recreate it using
the commands below rather than relying on systemctl start finding it.

## Kernel driver: serialsim

The installed module is serialsim/0.0.0+git60c0f40 under DKMS. Its persistent
host configuration is:

```text
/etc/modules-load.d/serialsim.conf:
    serialsim

/etc/modprobe.d/serialsim.conf:
    options serialsim nr_echo_ports=0 nr_pipe_ports=7

/etc/udev/rules.d/70-serialsim.rules:
    gives ttyPipeA*/B* ownership root:dialout and mode 0660
```

Check/load the driver before starting either emulator:

```sh
sudo modprobe serialsim
lsmod | grep serialsim
ls -l /dev/ttyPipeA0 /dev/ttyPipeB0
id -nG
```

kostik is already in dialout. The seven available pairs are A0/B0 through
A6/B6; the first pair connects DECserver port 2 to the first Courier. Keep
port 1 available for management. Do not unload the module while either
emulator owns an endpoint.

For kernel upgrades, matching headers/build files are required. Debian's DKMS
hooks normally rebuild the module automatically. For a manually installed
kernel, before booting it:

```sh
sudo dkms autoinstall -k NEW_KERNEL_RELEASE
/usr/sbin/modinfo -k NEW_KERNEL_RELEASE serialsim
```

After booting the new kernel, check sudo dkms status -m serialsim, modprobe
and the device nodes again. Future kernel API compatibility still depends on
the driver. See [driver deployment details](packaging/serialsim/README.md).

## Bridge and TAP

decbr is nanovax's existing bridge to the real DEC network. Verify it, then
create the user-owned TAP if it is missing:

```sh
ip -brief address show decbr
if ! ip link show ds90tap >/dev/null 2>&1; then
    sudo ip tuntap add dev ds90tap mode tap user kostik
fi
sudo ip link set dev ds90tap master decbr
sudo ip link set dev ds90tap up
```

A TAP with UP but NO-CARRIER is normal until DECserver opens it. The TAP setup
above is not installed as a boot service. It does not assign a host IP to the
TAP or start a DHCP server. DECserver's saved settings supply its guest IP.

## Preserve settings before reboot

The current emulated permanent settings are stored in RAM. To keep them across
reboot, stop both units cleanly, then take a deliberate checkpoint to flash:

```sh
systemctl --user stop courier-serialsim-test decserver90tl-test
mkdir -p /home/kostik/work/decserver90tl-state /home/kostik/work/courier-emu-state
cp /dev/shm/ds90-lat-modem.W3F8wp/decserver90tl/run/validated-server/ds90tl/configram \
   /home/kostik/work/decserver90tl-state/configram
cp /dev/shm/courier-serialsim.eeuo7jm0/run/settings.nvram \
   /home/kostik/work/courier-emu-state/settings.nvram
```

Keep the deployment archive outside temporary directories as well, for example:

```sh
cp /tmp/decserver90tl-nanovax.tar.gz /home/kostik/work/decserver90tl-nanovax.tar.gz
```

These copies are explicit persistent writes. Ordinary test execution below
uses RAM for settings and logs. The Courier source checkout and its prebuilt
.build libraries must also remain under /home/kostik/work/courier-emu.

## Prepare a fresh RAM runtime after reboot

Complete the driver and TAP steps above first. Run these commands in the same
shell, so the runtime variables remain available for service creation.

Restore DECserver from the AArch64 bundle and saved settings:

```sh
ds90_parent=$(mktemp -d /dev/shm/ds90-runtime.XXXXXX)
tar --no-same-owner -xzf /home/kostik/work/decserver90tl-nanovax.tar.gz -C "$ds90_parent"
ds90_runtime="$ds90_parent/decserver90tl"
(cd "$ds90_runtime" && sha256sum --check --quiet SHA256SUMS)
mkdir -p "$ds90_runtime/run/validated-server/ds90tl"
cp /home/kostik/work/decserver90tl-state/configram \
   "$ds90_runtime/run/validated-server/ds90tl/configram"
```

Without a saved configram, the factory store must first be initialized and
configured through the console: it will not automatically have 172.20.21.5
or listener 2002. See [the working configuration milestone](analysis/nanovax-mop-console-2026-11-01.md)
and [port-2 setup](analysis/courier-serialsim-first-at-2026-11-01.md).

Courier can read its Python files, firmware and already built native libraries
from its persistent checkout while keeping all writable state in RAM. This
avoids needing to recreate the earlier fully copied RAM Courier runtime.
Create its RAM configuration:

```sh
courier_source=/home/kostik/work/courier-emu
courier_runtime=$(mktemp -d /dev/shm/courier-runtime.XXXXXX)
mkdir -p "$courier_runtime/run"
cp /home/kostik/work/courier-emu-state/settings.nvram "$courier_runtime/run/settings.nvram"
PYTHONDONTWRITEBYTECODE=1 python3 - "$courier_source" "$courier_runtime" <<'PY'
import configparser
from pathlib import Path
import sys
source, runtime = map(Path, sys.argv[1:])
config = configparser.ConfigParser(interpolation=None)
with (source / 'courier-emu.ini').open() as stream:
    config.read_file(stream)
config['modem']['serialsim'] = '/dev/ttyPipeB0'
config['modem']['tty'] = str(runtime / 'run/tty')
config['modem']['nvram'] = str(runtime / 'run/settings.nvram')
for section in ('audio', 'logging'):
    if not config.has_section(section):
        config.add_section(section)
config['audio']['enabled'] = 'false'
config['logging']['level'] = 'normal'
config['logging']['report'] = ''
config['sip']['bind'] = '127.0.0.1'
config['sip']['advertise'] = '127.0.0.1'
config['sip']['server'] = '127.0.0.1:5060'
config['sip']['target'] = 'sip:{number}@127.0.0.1:5060'
with (runtime / 'test.ini').open('w') as stream:
    config.write(stream)
PY
```

This reproduces the current AT-test configuration: audio is off, SIP/RTP bind
to loopback and SIP registration is disabled. It is not a completed incoming
telephone-call setup. Do not add --sip-register without the intended PBX,
network and authentication configuration.

## Start the user services

Use the variables from the previous section. To recreate the **current** RAM
setup instead, set these first and skip the fresh preparation above:

```sh
ds90_runtime=/dev/shm/ds90-lat-modem.W3F8wp/decserver90tl
courier_source=/dev/shm/courier-serialsim.eeuo7jm0
courier_runtime="$courier_source"
```

Create the units when they are not already running:

```sh
systemd-run --user --unit=decserver90tl-test \
  --property=Type=exec \
  --property="WorkingDirectory=$ds90_runtime" \
  --property="StandardOutput=append:$ds90_runtime/run/supervisor.log" \
  --property=StandardError=inherit --property=KillSignal=SIGINT \
  --setenv=PYTHONDONTWRITEBYTECODE=1 --setenv=TMPDIR=/dev/shm \
  /usr/bin/python3 tools/run_mneng3.py \
  --interactive --tap ds90tap --serialsim 2=/dev/ttyPipeA0 \
  --rom-alignment-assist --ram-wait-cycles 1 \
  --nvram-directory run/validated-server --log-file run/interactive.log

systemd-run --user --unit=courier-serialsim-test \
  --property=Type=exec \
  --property="WorkingDirectory=$courier_source" \
  --property="StandardOutput=append:$courier_runtime/run/supervisor.log" \
  --property=StandardError=inherit --property=KillSignal=SIGINT \
  --setenv=COURIER_EMU_NO_BUILD=1 \
  --setenv=PYTHONDONTWRITEBYTECODE=1 --setenv=TMPDIR=/dev/shm \
  /usr/bin/python3 -m courier_emu.runtime --config "$courier_runtime/test.ini"

systemctl --user is-active decserver90tl-test courier-serialsim-test
```

Compilation is disabled for Courier. Missing/stale native libraries must be
built explicitly before startup. These test units have no restart loop and
no boot enablement; a persistent deployment is separate work. User services
also depend on the user manager remaining available; system-wide boot service
installation/lingering has not been configured by this procedure.

## Connect and inspect

Connect to Courier through DECserver from the notebook or nanovax:

```sh
telnet -8 172.20.21.5 2002
```

AT returned OK on this path. Close the Telnet client's connection before
another user connects to the same port. No call was validated by that check.

From an authenticated OpenVMS SIMVAX session, open DECserver management:

```text
MCR NCP CONNECT VIA QNA-0 PHYSICAL ADDRESS 02-90-00-00-00-01
```

After remote-console authentication, use:

```text
SHOW SERVER
SHOW INTERNET
SHOW PORT ALL STATUS
SHOW PORT 2 CHARACTERISTICS
SHOW PORT 2 SESSIONS
SHOW TELNET LISTENER 2002
```

The logical remote console has no current physical port, so SHOW PORTS alone
can return Local -734-. Ctrl+D releases the MOP console back to VMS.
Management uses MOP or Telnet; LAT serial services are distinct. Outgoing
CONNECT LAT SIMVAX currently fails with Local -722- and remains unresolved.

For errors, inspect the RAM logs and service status first. A stopped simulator
leaves ds90tap without carrier and can make port 2002 unreachable. Do not
start another instance on the same TAP, serialsim endpoints or settings store.
