# Arm board serial protocol

The QNX controller and the ESP32-S3 arm board talk over USB serial at
115200 baud (the fastest the QEMU target's emulated UART supports; a status line every 10 ms uses about 70% of it). The protocol lives in one header-only C file,
[firmware/surgbot_arm/sbproto.h](../firmware/surgbot_arm/sbproto.h). The
firmware and the QNX driver both include it, so the two sides cannot drift
apart.

## Who does what

| QNX 8.0 (devarm / armctl) | ESP32-S3 (surgbot_arm.ino) |
|---|---|
| 1 kHz control loop, kinematics, tremor filter, motion scaling, no-go zone | drives 4 servos at the angles it is sent |
| safety monitor, dashboard | reads 2 joysticks, 2 buttons, E-stop |
| sends a J (move) or H (hold) line every 10 ms | sends an S (status) line every 10 ms |

The board knows nothing about the arm's geometry. It only keeps its own
safety rules, and those hold even if the host misbehaves or the cable is
pulled.

## Line format

Every message is one ASCII line: `<body>*HH\n`. `HH` is the XOR of all body
bytes, written as two upper-case hex digits. Text keeps the link readable in
any serial monitor. The checksum means a corrupted line is dropped and
counted; it never moves a servo.

### Host → board

| Line | Meaning |
|---|---|
| `J,<seq>,<s1>,<s2>,<s3>,<s4>*HH` | servo targets in tenths of a degree (900 = 90°); servos are base, shoulder, elbow, gripper |
| `H` | hold: freeze the servos where they are |
| `R` | resume after an E-stop; only accepted once the switch is closed |
| `L` | local jog mode: the joysticks drive the servos directly (bring-up only) |
| `?` | print the I line |

`J` always needs a checksum. The single-letter commands may also be typed by
hand without one.

### Board → host

`S,<seq>,<ms>,<a1>,<a2>,<a3>,<a4>,<ax>,<ay>,<bx>,<by>,<btn>,<flags>,<jseq>,<bad>*HH`, every 10 ms:

- `a1..a4`: the angles the servos are being driven to right now, in tenths of a degree, after the slew limit
- `ax ay bx by`: joysticks, -1000..1000, with the centre calibrated at boot (keep hands off the sticks while the board starts)
- `btn`: bit 0 = joystick A button (clutch), bit 1 = joystick B button
- `jseq`: the sequence number of the last J line accepted
- `bad`: count of lines dropped for a bad checksum or bad format

`flags` bits:

| Bit | Name | Meaning |
|---|---|---|
| 0x01 | ESTOP | E-stop switch is open right now |
| 0x02 | LATCHED | E-stop latched, waiting for `R` |
| 0x04 | LINK | no valid J/H line for 100 ms |
| 0x08 | LOCAL | local jog mode |
| 0x10 | CLAMPED | the last target hit a servo limit |
| 0x20 | HOLD | the host sent `H` |
| 0x40 | WAITING | no J line since boot |

`I,surgbot_arm,<proto>,<lo1>,<hi1>,...,<lo4>,<hi4>*HH` is sent at boot and
on `?`. It reports the protocol version and each servo's limits.

## Safety rules on the board

1. **E-stop.** A normally-closed switch from GPIO40 to GND. If the switch is
   pressed or a wire is cut, the pin reads HIGH and the servos freeze at once.
   This latches. The arm only moves again after the switch has been closed for
   50 ms and the host sends `R`.
2. **Link watchdog.** If no valid J or H line arrives for 100 ms, the servos
   freeze. They move again when J lines return, still under the slew limit.
3. **Hard limits.** Every target is clamped to each servo's limits, which
   are reported in the I line.
4. **Slew limit.** A servo moves at most 2.5° per 10 ms (250°/s), so no
   target can make the arm jump.

"Freeze" keeps the PWM on at the current angle, so the servos hold the arm
up instead of letting it drop. The RGB LED shows the state:

- green: following
- blue: waiting / hold
- yellow: local jog
- red: E-stop
- blinking red: link lost

## Testing without hardware

```sh
# protocol, on the QNX target or with any gcc
make -C qnx && ./qnx/build/x86_64/proto_test

# the real firmware against a fake board: 22 safety checks
g++ -std=gnu++17 -o fw_sim firmware/test/fw_sim.cpp && ./fw_sim

# laptop tool against the fake board on a pseudo-terminal (Linux/WSL)
./fw_sim --pty            # prints e.g. /dev/pts/6
python3 host/tools/armlink.py monitor /dev/pts/6
```

## Bring-up with the board

1. Flash the firmware:
   `arduino-cli compile --fqbn esp32:esp32:esp32s3 -u -p COM5 firmware/surgbot_arm`.
   To find the port, run `python host/tools/armlink.py ports`.
2. If the E-stop is not wired yet, connect GPIO40 to GND with a jumper.
   Otherwise the board stays latched, which is the safe default.
3. `python host/tools/armlink.py monitor COM5` shows the joystick values;
   check each stick's direction.
4. Find the real joint limits with `python host/tools/armlink.py jog COM5`.
   Move each joint slowly until it is about to touch something and note the
   angle. Put the results in `LIM_LO` / `LIM_HI` in the firmware and in
   `sb_geom_default()` in [qnx/common/kin.c](../qnx/common/kin.c).
5. `python host/tools/armlink.py wave COM5 --servo 2` tests follow mode:
   one servo sways ±10° around 90°.
