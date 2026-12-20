# DSU Bridge for Android

`dsu_bridge` is a native arm64 Android executable that receives DSU/Cemuhook UDP packets from `DSUController` on an iPhone, then creates real Linux input devices through `/dev/uinput`:

- `DSU Virtual Gamepad`: an Xbox 360-compatible gamepad with buttons, analog sticks, D-pad, and analog triggers.
- `DSU Virtual Motion`: a separate DS4-compatible accelerometer/gyroscope device.

It runs inside Shizuku's `uid=2000(shell)` context, so it needs neither root nor Android Studio/Kotlin/Rust. You can run it from Termux through `rish`, or install the included small APK, which stages and starts the same native binary through a Shizuku user service.

## Android APK

The APK is built by GitHub Actions on every push to `main` (artifact `dsu-bridge-debug`), and every `v*` tag publishes a GitHub Release with `dsu-bridge-debug.apk`. The APK bundles the arm64 `dsu_bridge` executable and starts it through Shizuku after staging it to `/data/local/tmp/dsu_bridge`.

1. Install and start Shizuku (already required for `rish`).
2. Install `dsu-bridge-debug.apk` (debug-signed; arm64 only).
3. Open **DSU Bridge**, tap **Grant Shizuku Permission**, and allow it.
4. Enter the iPhone IP for active polling, or leave it blank for passive mode (default port `26760`).
5. Tap **Start Bridge**. The app shows the live `/data/local/tmp/dsu-bridge.log` output; a foreground notification keeps the service alive. Tap **Stop Bridge** to release the virtual devices.

The APK does not pass `--slot`, so slot auto-detect picks the first slot that sends controller data (for `DSUController` this is usually `slot=1`).

## Why Shizuku works

On this Huawei `DBY-W09` tablet (Android 12), `/dev/uinput` is owned by `uhid:uhid` with mode `0660`. The Shizuku shell identity is:

```text
uid=2000(shell) gid=2000(shell) groups=...,1004(input),...,3011(uhid)
```

That gives Shizuku write access to `/dev/uinput` as long as SELinux allows the `shell` domain to open/ioctl the `uhid_device` node. The existing probe confirmed that `UI_DEV_SETUP`, `UI_DEV_CREATE`, `UI_ABS_SETUP`, and `UI_DEV_DESTROY` all succeed and that Android enumerates the result as an external input device.

The bridge does not modify system files. It relies on key layout files that already exist on the tablet:

- Xbox gamepad: `/system/usr/keylayout/Vendor_045e_Product_028e.kl`
- DS4 motion: `/system/usr/keylayout/Vendor_054c_Product_09cc.kl` and the matching `.idc`

## Build and run

All commands below are run from Termux in `~/dsu-bridge`.

### 1. Build

```sh
scripts/build
```

The compiler is `aarch64-linux-android-clang`; the output is `build/dsu_bridge`, an arm64 Android PIE executable linked against Bionic `libc`, `libm`, and `libdl`.

### 2. Stage and start through Shizuku

```sh
scripts/stage
scripts/start
scripts/status
```

`scripts/start` stages the latest binary, then launches it detached through `rish` and `/system/bin/nohup`. Standard output and errors go to:

```text
/data/local/tmp/dsu-bridge.log
```

The process ID is stored in `/data/local/tmp/dsu-bridge.pid`. Stop and inspect with:

```sh
scripts/stop
scripts/status
```

`scripts/start` stages automatically unless `DSU_NO_STAGE=1` is set. All arguments after `scripts/start` are forwarded to `dsu_bridge`:

```sh
scripts/start --target 192.168.1.50
scripts/start --slot 0 --face-layout canonical
scripts/start --no-motion
```

For a foreground debug run that prints directly in the terminal:

```sh
scripts/foreground --dump
```

The scripts use the repo-local `rish/rish` and `rish/lib/arm64-v8a` by default. Override them if needed:

```sh
RISH=/path/to/rish RISH_LIB_DIR=/path/to/lib/arm64-v8a scripts/start
```

`RISH_APPLICATION_ID` defaults to `com.termux`; override it if Shizuku was authorized to a different terminal package.

### 3. Shizuku timeout fix

If `rish` reports:

```text
Request timeout. The connection between the current app (com.termux) and Shizuku app may be blocked...
```

the request to the Shizuku service timed out before any bridge code ran. Fix Shizuku first:

1. Open the Shizuku app and confirm the service is running. Restart it if necessary.
2. Disable battery optimization for both Shizuku and Termux.
3. Keep Termux and Shizuku from being killed by the system battery manager.
4. Re-check the shell identity with the existing rish wrapper:

```sh
RISH_APPLICATION_ID=com.termux \
  LD_LIBRARY_PATH="$PWD/rish/lib/arm64-v8a" \
  sh "$PWD/rish/rish" -c 'id'
```

You should see `uid=2000(shell)` with group `1004(input)` and group `3011(uhid)`.

## Connect DSUController over Wi-Fi

Both devices must be on the same reachable LAN. Find the tablet's IPv4 address in Termux or through rish:

```sh
ip -4 addr
```

On this tablet it was previously `192.168.1.109/24`; DHCP can change it.

In `DSUController` on the iPhone, set the receiver/host address to the tablet IP and the port to `26760`.

### Passive mode (default)

```sh
scripts/start
```

The bridge binds `0.0.0.0:26760` and waits for packets sent by `DSUController`. This is the simplest mode if the app already sends controller data to the configured receiver.

### Active polling mode

```sh
scripts/start --target <iphone-ip>
```

In active mode the bridge sends `VersionRequest`, `ListPorts`, and `PadDataRequest` from its bound UDP socket every second, and the iPhone server responds with controller data. Find the iPhone IP in iOS Wi-Fi settings.

If packets do not arrive:

- Disable Wi-Fi client/AP isolation on the router. Guest networks commonly isolate clients.
- Make sure the iPhone is not on cellular or a different SSID/VLAN.
- Disable VPNs or firewall apps that block UDP.
- Check that another process is not already bound to UDP `26760`.
- Example prior tablet address: `192.168.1.109/24`. Because both hosts use port `26760` in normal use, there is no conflict: the bridge listens on the tablet and `DSUController` listens/sends on the iPhone.

## Mapping

### Xbox 360 gamepad identity

The gamepad advertises vendor `0x045e`, product `0x028e`, bus `BUS_USB`, so Android uses the built-in Xbox 360 key layout.

| DSU input | Bit / field | Linux code | Android name |
|---|---|---|---|
| Cross / A | `btn2 & 0x40` (`ds4`) | `BTN_SOUTH` (304) | `BUTTON_A` |
| Circle / B | `btn2 & 0x20` (`ds4`) | `BTN_EAST` (305) | `BUTTON_B` |
| Square / X | `btn2 & 0x80` (`ds4`) | `BTN_NORTH` (307) | `BUTTON_X` |
| Triangle / Y | `btn2 & 0x10` (`ds4`) | `BTN_WEST` (308) | `BUTTON_Y` |
| L1 | `btn2 & 0x04` | `BTN_TL` (310) | `BUTTON_L1` |
| R1 | `btn2 & 0x08` | `BTN_TR` (311) | `BUTTON_R1` |
| Share / Back | `btn1 & 0x01` | `BTN_SELECT` (314) | `BUTTON_SELECT` |
| Options / Start | `btn1 & 0x08` | `BTN_START` (315) | `BUTTON_START` |
| HOME / Guide | byte 38 non-zero | `BTN_MODE` (316) | `BUTTON_MODE` |
| L3 | `btn1 & 0x02` | `BTN_THUMBL` (317) | `BUTTON_THUMBL` |
| R3 | `btn1 & 0x04` | `BTN_THUMBR` (318) | `BUTTON_THUMBR` |
| Left stick X/Y | bytes 40, 41 | `ABS_X`, `ABS_Y` | left joystick |
| L2 trigger | byte 55 | `ABS_Z` | left trigger |
| Right stick X/Y | bytes 42, 43 | `ABS_RX`, `ABS_RY` | right joystick |
| R2 trigger | byte 54 | `ABS_RZ` | right trigger |
| D-pad X/Y | `btn1` bits and analog fallback | `ABS_HAT0X`, `ABS_HAT0Y` | hat switch |

Sticks are 8-bit with center `128`. `DSUController` sends X right-positive and Y down-positive (`0` = up, `255` = down); the bridge maps both directly to Linux/Android `ABS_X/ABS_Y` where up is negative and down is positive, and maps every axis explicitly through `UI_ABS_SETUP`.

D-pad, face, shoulder, and trigger logic accepts the digital bit first and falls back to the analog byte when it is `>= 128`. If a trigger's digital bit is set while the analog byte is low, the bridge sends full scale (`255`).

### Face-button layout

Cemuhook implementations disagree on the meaning of the four face bits:

- `--face-layout ds4` (default): follows Dolphin/DS4Windows semantics (`0x80`=X/square, `0x40`=A/cross, `0x20`=B/circle, `0x10`=Y/triangle). The same order applies to analog face bytes 48..51.
- `--face-layout canonical`: follows the protocol document's labels (`0x80`=Y, `0x40`=B, `0x20`=A, `0x10`=X), with analog bytes 48..51 as Y/B/A/X.

To verify your `DSUController` build, run locally without `/dev/uinput`:

```sh
./build/dsu_bridge --dry-run --dump-all --timeout-ms 0
```

Then press each face button in the iPhone app. Look for:

```text
[dump] buttons=0x00,0x40
```

If pressing A produces `0x40`, keep the default `ds4` layout. If pressing A produces `0x20`, start the bridge with `--face-layout canonical`.

### Motion device

The motion sensor is a separate uinput device with vendor `0x054c`, product `0x09cc`, `INPUT_PROP_ACCELEROMETER`, and six absolute axes:

| DSU field | Linux axis | Raw range | Resolution |
|---|---|---|---|
| Accelerometer X/Y/Z (g) | `ABS_X/Y/Z` | `-32768..32768` | `8192` units/g |
| Gyro pitch/yaw/roll (deg/s) | `ABS_RX/RY/RZ` | `-2097152..2097152` | `1024` units/(deg/s) |

The raw values are `round(value * scale)`, clamped to the axis range. Android's `SensorInputMapper` divides by the axis resolution and converts the result to m/s² and rad/s using the framework's normal formulas. Non-finite floats are rejected.

Calibrate sign orientation with:

```sh
scripts/start --invert-accel x,z --invert-gyro pitch
scripts/start --invert-gyro x,y,z
```

Gyro aliases `pitch`, `yaw`, and `roll` are equivalent to `x`, `y`, and `z`. Use `--no-motion` to skip creating the motion device entirely.

### Important motion limitation on Android 12

On API 31+, controller motion sensors are exposed through the input device, not merged into the tablet's global `SensorManager`. Apps must explicitly use `InputDevice.getSensorManager()` and request the gamepad's sensors. A game or emulator that only reads the global sensor manager will not see these values automatically. Emulator support varies by app and must be tested; if the emulator has no controller-motion option, motion will not work in that emulator even though the device is present.

## Test without the iPhone

The Python sender can generate valid and malformed packets. It uses only the Python standard library.

### Local dry-run integration tests

```sh
make test
```

These tests cover valid/invalid packets, CRC and length rules, dump formatting, stick/trigger/button translation, both face layouts, motion conversion and inversion, timeout release, and active polling.

### Manual passive-mode test

In one terminal:

```sh
./build/dsu_bridge --dry-run --listen-port 26760 --timeout-ms 1000
```

In another:

```sh
python3 tools/dsu_test_sender.py --port 26760 --scenario all --duration 5
```

### Manual active-mode test with mock server

```sh
./build/dsu_bridge --dry-run --listen-port 26760 \
  --target 127.0.0.1 --target-port 26761
```

```sh
python3 tools/dsu_test_sender.py --serve --port 26761 \
  --scenario buttons --rate 30
```

The local mock server uses `26761` so it does not collide with the bridge's `26760` listener. On the real network, the bridge and iPhone are different hosts and both use `26760`.

Available scenarios:

```text
neutral  buttons  dpad  sticks  triggers  motion  disconnect  malformed  all
```

The mock server validates incoming `VersionRequest`, `ListPorts`, and `PadDataRequest` packets, replies with `VersionResponse` and `PortInfo`, and streams periodic `PadDataResponse` packets. Use `--face-layout canonical` on both commands when testing the canonical layout.

## Inspecting real iPhone packets

Run the bridge in local dry-run mode while `DSUController` sends to the tablet:

```sh
./build/dsu_bridge --dry-run --dump --dump-all --timeout-ms 0
```

`--dump` prints raw header information, pad state, sticks, analog values, touch fields, and parsed motion floats before strict validation and translation. `--dump-all` prints every identical datagram; without it, repeated identical datagrams are rate-limited to avoid flooding the terminal.

Example output:

```text
[dump] from=192.168.1.50:26760 len=100 declared=84 magic=DSUS ver=1001 crc=0x... uid=0x... type=0x100002
[dump] buttons=0x00,0x40 sticks=(128,128,128,128)
[dump] accel_g=(0.001000,-0.002000,1.000000) gyro_dps=(0.000000,0.000000,0.000000)
```

Use this to confirm the iPhone is reaching the tablet, identify the face layout, and verify motion axis signs before running under Shizuku.

## On-device verification

After starting the bridge through Shizuku, inspect the log:

```sh
RISH_APPLICATION_ID=com.termux \
  LD_LIBRARY_PATH="$PWD/rish/lib/arm64-v8a" \
  sh "$PWD/rish/rish" -c 'tail -n 80 /data/local/tmp/dsu-bridge.log'
```

The startup lines report the created device names and sysnames:

```text
[uinput] created DSU Virtual Gamepad (sysname=input/eventN)
[uinput] created DSU Virtual Motion (sysname=input/eventM)
```

Run diagnostic commands through rish (use the correct event node):

```sh
RISH_APPLICATION_ID=com.termux \
  LD_LIBRARY_PATH="$PWD/rish/lib/arm64-v8a" \
  sh "$PWD/rish/rish" -c '/system/bin/getevent -pl /dev/input/eventN'
```

```sh
RISH_APPLICATION_ID=com.termux \
  LD_LIBRARY_PATH="$PWD/rish/lib/arm64-v8a" \
  sh "$PWD/rish/rish" -c '/system/bin/getevent'
```

```sh
RISH_APPLICATION_ID=com.termux \
  LD_LIBRARY_PATH="$PWD/rish/lib/arm64-v8a" \
  sh "$PWD/rish/rish" -c '/system/bin/dumpsys input'
```

```sh
RISH_APPLICATION_ID=com.termux \
  LD_LIBRARY_PATH="$PWD/rish/lib/arm64-v8a" \
  sh "$PWD/rish/rish" -c '/system/bin/dumpsys sensorservice'
```

Look for `DSU Virtual Gamepad`, `DSU Virtual Motion`, and an external gamepad class in `dumpsys input`. `dumpsys input` should also show the gamepad `Joystick Input Mapper` and the motion device `Sensor Input Mapper`.

## CLI reference

```text
--listen-port N       UDP receive port (default 26760)
--target IPV4         Enable active polling toward this DSU server
--target-port N       Active polling destination port (default 26760)
--slot N              Controller slot 0..3 (default auto: locks to first slot seen)
--timeout-ms N        Release gamepad after inactivity; 0 disables (default 1000)
--face-layout MODE    ds4 or canonical (default ds4)
--no-motion           Do not create or update the motion device
--invert-accel LIST   Comma-separated accelerometer axes: x,y,z
--invert-gyro LIST    Comma-separated gyro axes: x,y,z or pitch,yaw,roll
--dump                Dump decoded packets and per-event logs, rate-limiting identical datagrams
--dump-all            Dump every packet and per-event log
--dry-run             Parse, translate, and log without opening /dev/uinput
-h, --help            Show help
```

Per-event `[key]`, `[abs]`, and `[motion]` logs are only written with `--dump`, `--dump-all`, or `--dry-run`. Normal runs keep the hot path quiet (startup, connect/disconnect, and timeout messages only) to avoid input latency from slow log consumers.

Protocol notes:

- Header is 16 bytes; CRC-32 uses the IEEE polynomial over the received frame with bytes 8..11 zeroed.
- Protocol versions greater than `1001` are rejected. Truncated datagrams are dropped; trailing bytes beyond the declared length are truncated.
- Controller data packets must be exactly 100 bytes with declared length 84.
- Active requests are standard 28-byte packets with declared length 12 (`VersionRequest` is 20 bytes with declared length 4). They are sent from the same UDP socket bound to `--listen-port`.
- Known version, port-info, and rumble message types are ignored when received in the server direction. Rumble output is not injected in this version.

## Limitations and troubleshooting

- Termux alone cannot open `/dev/uinput`; use `scripts/start`/`scripts/foreground` through Shizuku, or add `--dry-run` for Termux-only diagnostics.
- If the log says `cannot open /dev/uinput`, confirm Shizuku is running under `uid=2000`, not an app UID, and confirm groups `1004(input)` and `3011(uhid)`.
- If the log says `UI_SET_PROPBIT(INPUT_PROP_ACCELEROMETER) failed` or motion creation fails, the bridge continues with gamepad only. Check the kernel/SELinux log and try `--no-motion`.
- If Android does not show the virtual gamepad, connect it before launching the game or restart the game after `scripts/start`; many games enumerate controllers only at startup.
- Some games only implement touchscreen controls and ignore external gamepads. Those games need an in-game or emulator controller mapping.
- If motion appears on the wrong axes or has the wrong sign, try the inversion flags; if an app does not support controller sensors, no bridge setting can make the values appear in the global `SensorManager`.
- The bridge does not inject touch/touchpad input, rumble, or LED feedback.
- By default the bridge locks onto the first controller slot that sends packets (`slot=1` for DSUController). Use `--slot 0` if you need to force another slot.
- The bridge keeps the uinput devices alive across controller disconnects and releases all inputs to neutral after timeout or shutdown.
