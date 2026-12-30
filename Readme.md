# liquidrust

Read telemetry and control the pump, fans and lighting on a Corsair H115i RGB PRO XT.

### Installation

```bash
cargo install --path . --locked
```

On Linux, read-only commands use the [liquidrust_hid module](module/README.md)
when it is bound. The app reads one CRC-checked snapshot, cached by the driver
for up to one second. Without the module, the app reads directly over HID.
Control commands always require HID access. Close other hidraw clients if
the module reports that the device is busy.

### Upgrading from 0.2

In version 0.3.0, `pump_speed.value` is the measured speed in RPM.
For the former percentage reading, use `pump_duty.value`. RPM values are
integers. Temperature and duty use the module's three-decimal precision.
The Rust API now returns `Result` for device access, readings and control
operations. Use `liquidrust::info::read_measurements()` for automatic
transport selection and `PumpMode::try_from(byte)` to check a mode.

## Usage

```bash
liquidrust --info # display information about the device, also default output

liquidrust --json # display information about the device in json format

liquidrust --json | jq '{pump_speed, pump_duty, pump_mode}'

liquidrust --test --info # query the cooler directly over HID

liquidrust --json | jq -r '"\(.liquid_temperature.value)\(.liquid_temperature.units)"' # display liquid temperature

liquidrust --color 00FF00 # set green color for all leds

liquidrust -a FF0000 -b 00FF00 # gradient from red to green

liquidrust --rainbow # rainbow effect

liquidrust --pump balanced # set pump mode (possible modes: quiet, balanced, extreme)

liquidrust --fan 25 # set fan speed to 25% (20-100%)

```

### Bugs?

Report them here: https://github.com/EriksRemess/liquidrust/issues

### Related

How leds are mapped on the device:

```rust
{
    { NA,  11,  12,  13,  NA },
    { 10,  NA,  1,   NA,  14 },
    { 9,   0,   NA,  2,   15 },
    { 8,   NA,  3,   NA,   4 },
    { NA,  7,   6,   5,   NA }
}
```

https://github.com/liquidctl/liquidctl/blob/main/liquidctl/driver/hydro_platinum.py

https://gitlab.com/CalcProgrammer1/OpenRGB/-/tree/master/Controllers/CorsairHydroPlatinumController
