# liquidrust kernel module

Read-only HID telemetry for the Corsair H115i RGB PRO XT (`1b1c:0c21`),
tested on Linux 7.4 x86-64. The driver exposes temperature, RPM and duty
through hwmon and detailed readings through the HID device's sysfs directory.
The Rust application can still control the cooler through hidraw.

## Build and test

From the repository root, with the running kernel's headers installed:

```bash
make -C module test
make -C module W=1
```

The optional integration test boots an isolated guest with a simulated cooler.
It builds a fresh module and tests concurrency, malformed packets, timeouts,
hot-unplug and unload. It needs QEMU x86-64, cpio, static libc and a built
kernel tree containing `arch/x86/boot/bzImage` and `drivers/hid/uhid.ko`.
The guest needs HID, HIDRAW, hwmon and serial console built in, UHID as a
module, and must permit unsigned test modules.

```bash
make -C module test-vm KDIR=/path/to/built/linux-stable
```

## DKMS install or upgrade

Use a root shell in the repository root for installation. Review the four
source files before installing. DKMS runs build commands from this directory
during future kernel updates. Use a fresh root-owned directory and do not
copy local build products or preserve checkout ownership.

If upgrading from 0.2.3 installed with the old copy instructions, first
verify the old source is trusted, especially `dkms.conf` and `Makefile`.
DKMS may read that configuration even during removal. Secure the old copy
before invoking DKMS:

```bash
old=/usr/src/liquidrust_hid-0.2.3
chown -hR root:root "$old"
chmod -R go-w "$old"
```

Install DKMS and matching headers, then stage and build 0.3.0. Stop on any
error. If the destination already exists, inspect it and check DKMS status
before proceeding.

```bash
src=/usr/src/liquidrust_hid-0.3.0
mkdir -m 0755 "$src" &&
    install -o root -g root -m 0644 module/Makefile module/dkms.conf \
        module/liquidrust_hid.c module/liquidrust_protocol.h "$src/" &&
    dkms add liquidrust_hid/0.3.0 &&
    dkms build liquidrust_hid/0.3.0 &&
    dkms install liquidrust_hid/0.3.0
```

DKMS uses its system-wide signing configuration. For Secure Boot, check
that the signer is trusted by the target kernel before reloading. A local
`make` build is separate from the installed DKMS module.

```bash
dkms status liquidrust_hid
modinfo liquidrust_hid | grep -E '^(filename|version|vermagic|signer|sig_hashalgo):'
```

Close cooler clients first. For a live upgrade, unload the old driver before
loading the new one. Rebooting is also an option.

```bash
if test -d /sys/module/liquidrust_hid; then
    modprobe -r liquidrust_hid
fi
modprobe liquidrust_hid
cat /sys/module/liquidrust_hid/version
```

The loaded version should be `0.3.0`. Linux 7.4 normally switches the
device from hid-generic automatically. Check the driver symlink before
attempting any manual binding.

After verifying the upgrade, retire the old DKMS entry if it is no longer
needed on **any** installed kernel:

```bash
dkms remove liquidrust_hid/0.2.3 --all
```

## Read measurements

These commands need no elevated privileges:

```bash
for dev in /sys/bus/hid/devices/0003:1B1C:0C21.*; do
    readlink "$dev/driver"
    cat "$dev/measurements"
    cat "$dev/pump_speed_rpm" "$dev/pump_duty_millipercent" "$dev/pump_mode"
done
sensors 'liquidrust-*'
```

| HID attribute | hwmon attribute | Unit |
| --- | --- | --- |
| `liquid_temperature_millicelsius` | `temp1_input` | millidegrees Celsius |
| `fan1_speed_rpm`, `fan2_speed_rpm` | `fan1_input`, `fan2_input` | RPM |
| `pump_speed_rpm` | `fan3_input` (Pump) | RPM |
| `fan1_duty_millipercent`, `fan2_duty_millipercent` | `pwm1`, `pwm2` | HID 0..100000, PWM 0..255 |
| `pump_duty_millipercent` | `pwm3` | HID 0..100000, PWM 0..255 |
| `pump_mode`, `pump_mode_raw` | same | name and numeric code |

The HID device also has `firmware`, `raw_report` and `measurements`.
In 0.3.0 the summary reports pump speed in RPM and pump duty separately.
Both devices expose `pump_duty_millipercent` and the compatibility alias
`pump_speed_millipercent` (74901 means 74.901%). Unknown modes display
`Unknown`. The driver omits `pwm*_enable` because it cannot determine
the control method reliably.

One sample is cached for one second. The device does not echo the host
sequence number. To avoid mixing responses with another client, a cache
miss returns `EBUSY` while hidraw is open. Close long-running hidraw
clients to resume polling. A missing reply times out after one second
and an invalid CRC returns `EBADMSG`.

## lm-sensors

Version 0.3.0 uses the Linux hwmon PWM scale (255 means 100%). Some
lm-sensors 3.6.2 builds divide PWM by two. With such a build, compare
the default output with the supplied correction after the upgrade:

```bash
sensors -c /dev/null 'liquidrust-*'
sensors -c module/liquidrust.conf 'liquidrust-*'
```

Only install the correction when needed. From a root shell:

```bash
install -o root -g root -m 0644 module/liquidrust.conf /etc/sensors.d/liquidrust.conf
```

Check existing `liquidrust-*` sections in `/etc/sensors.d/` for conflicting
labels or hidden fans. Remove any old `label pwm3 "Pump speed"` directive.
Keep the `ignore` lines for unused headers if desired.

## Uninstall

From a root shell, remove the optional sensors configuration if installed,
then unload and unregister the module:

```bash
modprobe -r liquidrust_hid
dkms remove liquidrust_hid/0.3.0 --all
```

The root-owned sources in `/usr/src/liquidrust_hid-0.3.0` can be archived
or removed after unregistering.
