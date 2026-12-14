# DECserver 90TL emulator investigation

Investigation started 2026-10-31. Original MNENG3 reaches `Local>` in an
experimental CPU32 simulator with 4 MiB RAM and provisional ROM/timing
substitutions. All eight serial ports have host backends. Optional TAP
networking supports ARP, ICMP, Telnet management and serial listeners.
Completed permanent settings checkpoint while running and restore on restart.

Native and AArch64 startup/login checks passed. On pool, seven SIP modems
answered AT over Telnet and LAT, and selected physical-modem calls reached
`Local>`. The outgoing LAT startup fix was verified against `MODEM-205` and
`NANOVAX`. The later boot-status byte initialization was verified offline.
See [implementation status](implementation-status.md) for the recorded coverage.
No firmware has been loaded onto physical hardware.

## Contents

- `firmware/`: original downloaded images, unchanged.
- `analysis/`: hashes, statistical inventory, printable strings (with file offsets), and selected disassembly.
- `tools/inspect_firmware.py`: reproducible inspection script; needs Python 3 and Capstone (`capstone` was already available in the environment).
- `reference/DS90TL-Top.jpg`: user-supplied board photograph.
- [First-look findings](first-look.md).
- [Proposed internal structure and register-level evidence](internal-structure.md).
- [Ethernet controller identification and DMA interface](ethernet-controller.md).
- [Firmware organization and runtime map](firmware-organization.md).
- [Simulator implementation concept](simulator-concept.md).
- [MAC-window access findings](mac-window.md).
- [Boot-ROM requirements and search results](boot-rom-search.md).
- [Build instructions](BUILD.md).
- [Nanovax startup, serialsim kernel driver and shutdown](NANOVAX-RUN.md).
- [Debian packages and persistent systemd services](DEBIAN-PACKAGE.md).
- [Implementation status](implementation-status.md).
- [Ethernet setup and protocol verification](network.md).
- [Modem lines and flow control](modem-lines.md).
- [Serialsim backend and Courier transport](serialsim.md).
- [Permanent settings and checkpoint policy](settings-storage.md).
- [Performance investigation](performance.md).

## Build and run locally

Builds default to a standalone headless frontend without MAME's Lua/menu
frontend. Use `./build.sh --full-frontend` for Lua diagnostics; see
[build instructions](BUILD.md) for the remaining shared core dependencies.

```sh
./build.sh                 # fetch pinned MAME if needed, then build
./build.sh --check         # check prerequisites without building
./run.sh --interactive
```

The build targets the local host. Missing system dependencies are reported with
an installation command; they are not installed automatically. Use `-j N` to
set parallelism or `--offline` to prohibit fetching. See [BUILD.md](BUILD.md).

For nanovax, use `./buildaarch64.sh`: a container-free AArch64 cross-build with
a separate Debian 12 sysroot and deployable runtime bundle. See
[AARCH64-BUILD.md](AARCH64-BUILD.md) for prerequisites and output paths.

Run the analysis tool from any working directory:

```sh
python3 /home/kostik/work/decnet/decserver90tl/tools/inspect_firmware.py
```

## Firmware provenance

Retrieved 2026-10-31 from Terri Kennedy's DECserver archive. Local filenames normalized to uppercase for consistency; bytes retained unchanged.

| Local file | Source |
|---|---|
| `firmware/MNENG1.SYS` | https://www.glaver.org/DECserver/Pre-DNAS%20DECserver%20Models%20and%20Firmware/DECserver%2090TL/MNENG1.SYS |
| `firmware/MNENG2.SYS` | https://www.glaver.org/DECserver/DNAS%20(DECserver%20Network%20Access%20Software)/V2.4/Firmware%20Images/mneng2.sys |
| `firmware/MNENG3.SYS` | https://www.glaver.org/DECserver/DNAS%20(DECserver%20Network%20Access%20Software)/V2.4/Firmware%20Images/mneng3.sys |

Sizes and SHA-256 values are in `analysis/inventory.json`. Download hashes establish local identity, not independent authentication against vendor checksums. Firmware remains subject to its original copyright and terms.

Interactive serial: run `./run.sh --interactive` to expose all eight ports as
local PTYs. Connect a terminal to the printed path, e.g.
`screen /dev/pts/7 9600`. See [BUILD.md](BUILD.md#interactive-serial-ports)
for startup, login and transport limitations.

DTR/DSR modem signaling and firmware XON/XOFF flow control are now supported.
Use `python3 tools/serial_control.py get all` to inspect lines, or
`python3 tools/serial_control.py set 1 dsr 0` to lower port 1 DSR.
See [modem-lines.md](modem-lines.md) for the host API and hardware evidence.

Ethernet: `./run.sh --interactive --tap ds90tap` uses the existing LANCE
model and a prepared, user-owned TAP on a bridge. See [network.md](network.md)
for lab setup, guest IP commands, packet captures and verified ARP/ping/Telnet
login and serial listeners. Without `--tap`, networking stays offline.
Tracing and packet capture are off by default; add `--trace` to enable them.

Configuration command semantics, NVRAM file paths, host save timing and the
corrected startup handoff are documented in
[settings-storage.md](settings-storage.md).

Permanent settings now checkpoint atomically during execution, after firmware
writes finish. The console reports each completed checkpoint; a normal shutdown
is no longer required to preserve it. See [settings-storage.md](settings-storage.md).
