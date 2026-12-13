# Debian runtime and kernel-driver packages

Run the package generator on a Linux machine with Python 3.9+, git and dpkg:

```sh
./build-deb.sh
```

It consumes the existing build/aarch64/decserver90tl-nanovax.tar.gz and
vendored pinned serialsim source. It never downloads, compiles, installs,
uses containers, contacts nanovax, or executes the target binary. Both
native ARM64 and x86_64 build hosts can assemble these packages.

Options:

```sh
./build-deb.sh --bundle /path/to/decserver90tl-nanovax.tar.gz --version 0.1.0
./build-deb.sh --bundle /path/to/extracted/decserver90tl --output /tmp/debs
./build-deb.sh --nvram-seed /path/to/ds90tl/configram
```

The default version is 0.1.0+git plus the commit timestamp and commit ID.
The bundle's manifest, ARM64 ELF identity and unchanged MNENG3 hash are
checked. Its BUILD-TARGET.json and license notices are retained. The driver
source hashes are checked against packaging/serialsim/source/SHA256SUMS.

Outputs in build/debian:

```text
decserver90tl_VERSION_arm64.deb
serialsim-dkms_0.0.0+git60c0f40-1_all.deb
```

The runtime depends on the DKMS package. There is no Courier executable,
configuration, SIP provisioning, service or setup in either package.

## Optional working-settings seed

The seed option accepts the completed 65536-byte configram file, not its
directory. It embeds an initial guest configuration for private deployment.
The service applies the seed at first start only when no target configram exists. Existing
target settings are never overwritten by installation or upgrade.

Without a seed, the guest starts with an erased store and initializes factory
settings. Its IP address and listeners must then be configured through the
firmware console. Setting the host TAP does not assign the guest an IP.

## Install on nanovax

Copy both .deb files to nanovax, then:

```sh
sudo apt install ./serialsim-dkms_0.0.0+git60c0f40-1_all.deb ./decserver90tl_VERSION_arm64.deb
```

DKMS builds serialsim for the target's running kernel when matching
/lib/modules/$(uname -r)/build files are available. Otherwise installation
reports that matching headers/build files and dkms autoinstall are required.
Kernel upgrades use DKMS AUTOINSTALL; custom kernels still need matching build
files and compatible APIs. No precompiled .ko is tied to a particular kernel.
The package recognizes the already registered pinned DKMS version on nanovax;
it does not unload an in-use module during installation.

Kernel configuration and seven A/B pairs use the same files as the manual
deployment: /etc/modprobe.d/serialsim.conf, /etc/modules-load.d/serialsim.conf
and /etc/udev/rules.d/70-serialsim.rules. They are Debian conffiles. Review
dpkg prompts if existing local settings differ; upgrades preserve conffiles.

The runtime creates the decserver90tl service account, with dialout access.
Neither package enables or starts DECserver automatically.

## Configure and start

Edit /etc/decserver90tl/config.ini. Defaults are bridge decbr, TAP ds90tap,
port 1 as a management PTY, and ports 2..8 attached to ttyPipeA0..A6.
Omitting a serialsim entry gives that port a PTY. Duplicate endpoints are
rejected. The worker verifies actual serialsim devices when opening them.
Diagnostic tracing is off by default; enable it explicitly in the config.

The configured bridge must already exist. The root network service loads
serialsim, validates devices and creates the TAP owned by decserver90tl.
It never creates a bridge, changes uplinks/routes or starts DHCP. Existing
TAPs with another owner or bridge are rejected. The unprivileged worker
attaches the TAP and serial devices without networking capabilities.

For migration from the current test setup, stop its DECserver user service
before starting the packaged instance. Its kostik-owned TAP cannot be reused
under the new service account. After the test instance is stopped, remove
that specific TAP so the package can create its own:

```sh
systemctl --user stop decserver90tl-test
sudo ip link delete dev ds90tap
```

Leave the existing decbr bridge in place. Preserve/import the desired
configram before the first packaged start; after installation the target
store is /var/lib/decserver90tl/ds90tl/configram. When copying it manually,
keep the service stopped and set ownership to decserver90tl:decserver90tl.
The packaged instance reads its optional six-byte MAC file at
`/var/lib/decserver90tl/ds90tl/mac.bin`. Keep the file readable by
`decserver90tl` and restart the service after replacing it. The default MAC
and file format are documented with the local launcher.
[Station address configuration](network.md#set-the-station-address)

```sh
/usr/sbin/decserver90tl --check-config
sudo systemctl enable --now decserver90tl.service
sudo systemctl status decserver90tl.service decserver90tl-network.service
```

The main service depends on the root setup service. Stopping or restarting
the main service also stops/restarts network setup. Cleanup deletes only a
TAP created by that setup invocation, with matching owner and bridge. It
does not delete a pre-existing TAP or the bridge. Failure to prepare network
or devices prevents the emulator from starting.

## State, logs and upgrades

```text
/usr/lib/decserver90tl/           immutable emulator, firmware, private libraries
/usr/src/serialsim-VERSION/      DKMS source
/etc/decserver90tl/config.ini    host bridge/TAP/serialsim mappings
/var/lib/decserver90tl/          persistent emulated settings
/run/decserver90tl/              PTY control socket, ROM links and temporary cfg
```

Use journalctl -u decserver90tl.service for errors and announced PTY paths.
The emulator runs at normal paced speed with tracing off. No serial client
or other emulator is started on the B endpoints. Runtime libraries come
from the verified ARM64 bundle, including its private loader and libc.

```sh
sudo systemctl restart decserver90tl.service
sudo systemctl stop decserver90tl.service
```

Package upgrades replace code but do not automatically start or restart the
service. Restart it explicitly to use upgraded code. State and the service
account are retained even on package purge; remove the state deliberately
only if a factory reset is intended. Removing only decserver90tl leaves the
separate serialsim-dkms package available for other users. Removing the
driver package unregisters its DKMS builds but does not force-unload a module
that is already in use.

The package installs a persistent service, unlike the transient RAM test units.
Live target installation remains a separate
operator action; running the package generator does not change any service.
