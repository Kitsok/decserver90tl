# SIP modem over serialsim on pool

Build `sip_v90_modem` from v90modem revision `195fb61`. Apply the
[serialsim patch](serialsim.patch) with `git apply /path/to/serialsim.patch`
from the v90modem checkout. It adds a combined AT/data console over a Linux
serialsim pipe endpoint. Build with `make sip_v90_modem`.

The [inbound DSR patch](inbound-dsr.patch) can be applied on top of the
serialsim patch before building. It suppresses unsolicited incoming data-call
messages while retaining AT replies and outgoing call results. With the
current port settings on pool and the base serialsim build, 203→202 and
physical Courier 100→202 reached `Local>` and logged out. The Courier
connected at 21600 bit/s over V.34 after V.90 training failed. The follow-up
patch passed local tests. Pool uses the base serialsim build.

Install the serialsim DKMS driver and udev rules from [the serialsim
packaging directory](../serialsim). The driver creates seven null-modem
pairs. Both service accounts need access to their own endpoints via `dialout`.
On `pool`, install the new modem executable as
`/usr/local/libexec/modem-pool/sip_v90_modem-serialsim`.

| DECserver port | Firmware transport | Modem endpoint | SIP number | Telnet listener | LAT service |
| --- | --- | --- | --- | --- | --- |
| 2 | `/dev/ttyPipeA0` | `/dev/ttyPipeB0` | 202 | `172.20.21.5:2002` | `MODEM-202` |
| 3 | `/dev/ttyPipeA1` | `/dev/ttyPipeB1` | 203 | `172.20.21.5:2003` | `MODEM-203` |
| 4 | `/dev/ttyPipeA2` | `/dev/ttyPipeB2` | 204 | `172.20.21.5:2004` | `MODEM-204` |
| 5 | `/dev/ttyPipeA3` | `/dev/ttyPipeB3` | 205 | `172.20.21.5:2005` | `MODEM-205` |
| 6 | `/dev/ttyPipeA4` | `/dev/ttyPipeB4` | 206 | `172.20.21.5:2006` | `MODEM-206` |
| 7 | `/dev/ttyPipeA5` | `/dev/ttyPipeB5` | 207 | `172.20.21.5:2007` | `MODEM-207` |
| 8 | `/dev/ttyPipeA6` | `/dev/ttyPipeB6` | 208 | `172.20.21.5:2008` | `MODEM-208` |

`decserver90tl.service.d/20-serialsim.conf` appends `--serialsim 2=/dev/ttyPipeA0`
to the existing DECserver launch arguments. The drop-in for
`modem-pool@202.service` uses the new binary and replaces `--pty-link` with
`--serialsim /dev/ttyPipeB0 --serialsim-xonxoff`. Keep the instance's SIP,
RTP, jitter-buffer and profile settings. Load serialsim before starting the
services. The installed DECserver executable and MNENG3 firmware can be used
as-is.

The MNENG3 port uses `ACCESS DYNAMIC`, 57600 baud, 8N1 with `AUTOBAUD DISABLED`,
`FLOW CONTROL XON`, `SIGNAL CONTROL ENABLED`, `DIALUP ENABLED`,
`DTRWAIT DISABLED`, and `DSRLOGOUT ENABLED`. Use
`DEFINE PORT 2 DTRWAIT DISABLED` and `LOGOUT PORT 2` to apply the permanent
setting. With DTRWAIT enabled, MNENG3 waits for ring indication or a solicited
connection. The 90TL modem interface carries DSR and DTR.
Map listener 2002 to port 2 and enable its connections. Keep the port's
preferred service unset so an incoming caller can open `Local>`.

Use a profile with `ATE0&D2&M5S0=1` for the modem. `&D2` makes the modem hang
up when firmware lowers DTR, and serialsim maps the modem's carrier output to
firmware DSR. Incoming calls wake the idle port with DSR and go straight to
the firmware login prompt. Keep `ATQ0` for command replies and outgoing call
results.
The 115200-baud host TTY setting applies to the kernel transport.
The guest UART keeps its configured speed. `--serialsim-xonxoff` enables
software flow control on the modem side. Select `--serialsim` alone when the
peer uses a byte-transparent flow-control mode.

Use the same port characteristics for ports 3–8. After updating the systemd
configuration, run `systemctl daemon-reload` and restart the DECserver and
the affected modem services.

All seven pool lines returned `AT → OK` over Telnet and LAT. The second
physical modem reached `Local>` and logged out through 202, 203, 204 and
208 at V.90 48000 bit/s. Inbound calls to 205–207 and simultaneous calls
across all seven modems lack end-to-end verification.
