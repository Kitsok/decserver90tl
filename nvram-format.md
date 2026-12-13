# DECserver 90TL MNENG3 NVRAM format

This describes the permanent database produced by MNENG3, DNAS V2.4 BL50
for DS90TL, with the emulator's 4 MiB RAM profile. The sources are the
original firmware, the record table read from live guest RAM, and offline
console captures on copies of an initialized store. The DECserver owner's
manual identifies the permanent database and its commands. See
[DSRVE-OM-001, pp. 3-21 and 3-24](https://manx-docs.org/collections/mds-199909/cd2/network/dsrveom1.pdf#page=47).

## Image and offsets

The emulator saves a 64 KiB raw `ds90tl/configram` image of the mapping at
CPU addresses `0x100000–0x10ffff`. The shared memory is serialized as native
16-bit words. On the tested little-endian host the adjacent bytes of each
word are swapped relative to CPU order. For example, CPU-order offsets
`0x1170–0x1171` holding the server number 12345 contain `30 39`. The
same pair in the raw little-endian host file is `39 30`. All offsets
below use CPU order. For a CPU-order byte offset `p`, the absolute guest
address is `0x100000 + p` and the little-endian file byte index is
`p ^ 1`.

| CPU-order offsets (inclusive) | Contents |
|---|---|
| `0000–0bff` | Before the firmware's record base. All `ff` in the controlled samples. |
| `0c00–0fff` | Reserved metadata and other firmware allocations. The provisioned groups begin at `0c08`, `0c1e` and `0c32`. The second begins with the boot-image label length and ASCII data, for example `06 4d 4e 45 4e 47 31` for `MNENG1`. |
| `1000–116d` | Allocations for record IDs 0–4. |
| `116e–1237` | Record 5, server settings. |
| `1238–1af7` | Record 6, 16 slots of `0x8c` bytes. Ports 1–8 occupy slots 0–7. Slots 8–15 were erased in the controlled samples. |
| `1af8–7245` | Further allocations up to record 47, with gaps. |
| `7ff8–7fff` | Record 59, purpose undetermined. |
| `8000–ffff` | Upper half of the 64 KiB emulator mapping. The captured table has no allocations here. This half was erased in the controlled samples. |

The CPU table starts at `0x079ac16c` in RAM. The firmware initializes 60
16-byte entries in big-endian order at `0x07940c36`. Entry fields are
stride (+0, word), primary count (+2, word), primary base (+4, long),
secondary base (+8, long), secondary count (+12, word), and checksum
boundary (+14, word). Counts and bases for secondary allocations are zero
in the recovered profile. Records 42 and 48 have zero primary count.
An entry's reported logical offset is twice its byte displacement from
`0x100c00`:

```text
slot_offset = 0x0c00 + (logical_base + slot_index * logical_stride) / 2
checksum_offset = slot_offset + logical_checksum_boundary / 2
```

The checksum comparison at `0x07872146–0x07872162` adds payload bytes from
the start of the slot up to the checksum offset, modulo 256, and compares
the result with the byte at that offset. Record 5 uses logical boundary
`0x192` (201 bytes), and record 6 uses `0x116` (139 bytes). The observed
changes affected only the indicated payload fields and the corresponding
checksum. The parser reports an all-`ff` slot as erased. For a populated
slot, `0xffff` means there is no checksum boundary, and a boundary beyond
the nominal slot (record 57) is reported without a checksum verdict.
Some slots cover more than the checksummed bytes. Record 20, for example,
checks the first 5 bytes of each 192-byte slot.

Applying the additive check mechanically to the emulator's synthetic
metadata in records 53 and 54 gives mismatches in the controlled dumps.
Both groups were provisioned by the emulator from MNENG3 constants.
This result alone does not establish a firmware rejection. No separate
on-disk format version or physical hardware dump was identified.

## Confirmed fields

Record 5 stores the server number at slot offsets `+0x02..+0x03` as a
big-endian 16-bit value. The name starts at `+0x06` with a length byte
followed by up to 16 ASCII characters. `DEFINE SERVER NAME NVRAM123`
produced `08 4e 56 52 41 4d 31 32 33` at file offset `0x1174` in CPU order.

Each emulated port number `n` maps to the record 6 slot starting
at `0x1238 + (n - 1) * 0x8c`. Port 2 starts at `0x12c4`, port 7 at
`0x1580` and port 8 at `0x160c`.

| Slot offset | Field and observed encoding |
|---|---|
| `+0x00` | Input speed in the high nibble, output speed in the low nibble. Codes tested were `8` = 2400, `9` = 4800, `b` = 9600, `c` = 19200. |
| `+0x01` | Bit `0x10` set for 8-bit characters, clear for 7-bit. Mask `0x0c` gives parity codes `0` none, `4` mark, `8` odd, `c` even. Space parity used code 0 with bit `0x10` set at `+0x82`. |
| `+0x02` | Flow-control code. `00` disabled, `01` XON, `07` DSR. |
| `+0x07` | Bit `0x08` enables `AUTOBAUD`. |
| `+0x3a` | Access code. `00` local, `01` remote, `03` dynamic. A change to remote also cleared bit `0x80` at `+0x06`; its independent meaning was not established. |
| `+0x3e` | High nibble stores the name length modulo 16. The length wraps to zero for a 16-character name. The low nibble stayed `4` in the tests. |
| `+0x3f..+0x4e` | ASCII port name. Shortening a name updated its length without erasing the old suffix. |
| `+0x8b` | Additive checksum for the preceding 139 bytes. |

The JSON reader returns null for unrecognized speed, flow and access
codes while retaining their numeric values. It decodes server and port
settings only for slots with matching checksums. The remaining fields
and most record types still have unknown semantics.

## Ethernet address

MNENG3's reader at `0x079409e8` copies six bytes from CPU addresses
`0x200000–0x200005`. The emulator maps that window to `identity_r`.
The captures used the default address `02:90:00:00:00:01`. The configuration
backing image ends at `0x10ffff`. The live identity-window read and `LIST SERVER`
agreed, and the six-byte address was absent from the controlled and 14
historical images in both CPU and little-endian file order. The tested
emulator's MAC is supplied by the separate identity window. The physical
device behind that window was outside this investigation. See
[the identity-window analysis](mac-window.md).

## Reproduce the captures

Run from the repository root with a local emulator build and a known
initialized seed using the default values for the tested settings. The
original seed for this run was `run/nvram-local-repro-20261031/ds90tl/configram`,
SHA-256 `0741d8b5c418d06c6652f35f29b89ce5f33694abb355c06050cb02302455af93`.
The harness uses the same offline serial console and privilege setup as
`tools/verify_settings.py`. Use a new output directory. It contains the
copied store and full console diagnostics.

```sh
python3 tools/verify_nvram_format.py \
  --nvram-seed run/nvram-local-repro-20261031 \
  --output /tmp/ds90-nvram-captures
python3 tools/inspect_nvram.py /tmp/ds90-nvram-captures/10-restart --layout
```

Use `--byte-order cpu` for an already normalized image. The reader also
accepts the first 32 KiB of a captured window, which contain all allocations
observed in this layout. A compatible layout on a physical board has not
been verified. JSON offsets are integer byte offsets.

The record table can be re-read with the full Lua-enabled frontend. The
probe boots offline and prints guest RAM entries and the identity window.

```sh
work=$(mktemp -d)
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy DS90_TRACE=0 \
DS90_ROM_ALIGNMENT_ASSIST=1 DS90_RAM_WAIT_CYCLES=1 DS90_SERIAL_PTY=0 \
  build/mame-ds90tl ds90tl -noreadconfig -rompath run/roms -bench 2 \
  -networkprovider none -cfg_directory "$work/cfg" -nvram_directory "$work/nvram" \
  -snapshot_directory "$work/snap" -nonvram_save \
  -autoboot_delay 1 -autoboot_script tests/nvram-layout.lua
```

## Differential evidence

Each row shows CPU-order changes after one `DEFINE` and checkpoint
relative to the preceding snapshot. Unlisted bytes were identical.
The name changes also write the ASCII bytes following the shown length.

| Command arguments after `DEFINE` | Payload changes at file offsets | Checksum change |
|---|---|---|
| `SERVER NAME NVRAM123` | `1174: 00 → 08`, ASCII at `1175–117c` | `1237: b7 → d9` |
| `SERVER NUMBER 12345` | `1170–1171: 0000 → 3039` | `1237: d9 → 42` |
| `PORT 2 ACCESS REMOTE` | `12ca: f6 → 76`, `12fe: 00 → 01` | `134f: 10 → 91` |
| `PORT 8 ACCESS REMOTE` | `1612: f6 → 76`, `1646: 00 → 01` | `1697: 16 → 97` |
| `PORT 8 FLOW CONTROL DSR` | `160e: 01 → 07` | `1697: 97 → 9d` |
| `PORT 8 SPEED 19200` | `160c: bb → cc` | `1697: 9d → ae` |
| `PORT 7 NAME NVRAMPORT7` | `15be: 64 → a4`, ASCII at `15bf–15c8` | `160b: 15 → fa` |
| `PORT 8 PARITY EVEN` | `160d: d2 → de` | `1697: ae → ba` |
| `PORT 8 CHARACTER SIZE 7` | `160d: de → ce` | `1697: ba → aa` |

A second run from the same baseline set port 8's `INPUT SPEED 4800` then
`OUTPUT SPEED 2400` (`bb → 9b → 98`). It saved `FLOW CONTROL DISABLED`
(`01 → 00`), and set access to `DYNAMIC`, `LOCAL`, then `REMOTE`
(`00 → 03 → 00 → 01`). The 5- and 6-bit character-size commands were
rejected. Setting `PARITY ODD`, then `MARK`, then `SPACE` changed
`+0x01` from `d2 → da → d6 → d2`, with the last step also setting
`+0x82` to `10`. Naming the port `ABCDEFGHIJKLMNO`, then
`ABCDEFGHIJKLMNOP`, then `A` changed the length byte `64 → f4 → 04 → 14`.
The command readbacks displayed the expected values, including the
16-character name and the shortened name despite its retained suffix.

A third run verified that a 16-character server name stores an explicit
length of `0x10`. It also confirmed that `NAME NONE` stores the literal
name and that switching port 8 from space to even parity clears the space
flag, which remains clear when switching to no parity.

The decoder was checked against 28 captured files representing 25 distinct
images. All snapshots had matching record 5 and port 1–8 checksums. The
first run's last checkpoint and post-restart image were identical
(SHA-256 `0393d2d89194a6dc885f79d1f5e1837faf207d47a42046c80e6142efeeaaf81c`).
After restart, `LIST PORT 8` still reported remote access, DSR, 19200 in
both directions, even parity and 7-bit characters. `SHOW PORT 8` reported
remote access, DSR and 19200 output, but 9600 input, no parity and 8-bit
characters. The startup path below accounts for this difference.

## Port initialization with AUTOBAUD

MNENG3 reads the validated permanent record into the operational port
structure at `0x0787a548`, with the record starting at structure offset
`+0x0e`. At `0x0787a606` it tests bit 3 at structure offset `+0x15`.
This is the saved slot's `AUTOBAUD` bit at `+0x07`. During initialization
of the tested idle ports with this bit set, the path at `0x0787a618` calls
`0x078756b2`. That routine obtains the initial receive speed code `0xb`
from the upper nibble of the first longword at `0x07941564` (9600 baud).
The helper at `0x07875640` replaces only the input-speed nibble, clears
parity, and selects eight-bit characters in the operational structure.
The output-speed nibble and the NVRAM record keep their saved values.
DNAS documents detection at login and directs operators to disable it for
ports with `ACCESS REMOTE` or `ACCESS DYNAMIC`.
[DNAS V2.4 Command Reference, PORT AUTOBAUD](https://www.glaver.org/DECserver/DNAS%20%28DECserver%20Network%20Access%20Software%29/V2.4/Documentation/DNAS-V2.4-Command-Reference-Guide%20CG-DNAS0-00.pdf#page=115)

An offline restart on a private copy compared ports with matching serial
settings in each access mode. Only the management console on port 1
received input before the readbacks. All four ports retained their
permanent settings in `LIST PORT`.

| Port | Access | AUTOBAUD | LIST input/output, framing | SHOW input/output, framing |
|---|---|---|---|---|
| 5 | Local | Enabled | 4800/19200, 7E | 9600/19200, 8N |
| 6 | Local | Disabled | 4800/19200, 7E | 4800/19200, 7E |
| 7 | Remote | Enabled | 19200/19200, 7E | 9600/19200, 8N |
| 8 | Remote | Disabled | 19200/19200, 7E | 19200/19200, 7E |

On port 8, `DEFINE PORT 8 AUTOBAUD DISABLED` changed only the `08` byte
at CPU-order file offset `0x1613` to `00` and its checksum at `0x1697`
from `aa` to `a2`. The restart left the complete image byte-for-byte
identical. In the running instance, `SET PORT 7 AUTOBAUD DISABLED`
cleared the operational flag while keeping the current 9600 input and
8N framing. The permanent values still had `AUTOBAUD` enabled.
To reproduce the port 8 comparison on a private copy, apply the same
`DEFINE`, restart normally and read `LIST PORT 8` and `SHOW PORT 8`.
