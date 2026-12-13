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
| `H` or `H,<seq>` | hold: freeze the servos where they are. Also the host's acknowledgement after a stop, see below. A number comes back in `jseq`, so the host can tell which status lines were made after it |
| `R` | resume after an E-stop or a reset; only accepted once the switch is closed |
| `P*HH` | the empty arm stands at the rest pose (`HOME` in `sbproto.h`): bring the servos up, one at a time. Only with a checksum, only with the switch closed and not latched, and only from a board with no pose |
| `L` | local jog, bring-up only. It starts only right after an `H`; an `L` without one does nothing. The host must keep sending `L`. The sticks move nothing until all stick buttons were seen released, then a button must be held, and the servos stay within a window around HOME (the rest pose), the same for every session. A servo outside the window may only move back towards it. When the `L` lines stop, the jog ends and the board is in LINK. It does not start again until the host sends `H` |
| `?` | print the I line |

`J` always needs a checksum. The single-letter commands may also be typed by
hand without one.

### Board → host

`S,<seq>,<ms>,<a1>,<a2>,<a3>,<a4>,<ax>,<ay>,<bx>,<by>,<btn>,<flags>,<jseq>,<bad>*HH`, every 10 ms:

- `a1..a4`: the angles the servos are being driven to right now, in tenths of a degree, after the slew limit
- `ax ay bx by`: joysticks, -1000..1000, with the centre calibrated at boot (keep hands off the sticks while the board starts)
- `btn`: bit 0 = joystick A button (clutch), bit 1 = joystick B button
- `jseq`: the sequence number of the last J line, or numbered H line, accepted
- `bad`: count of lines dropped for a bad checksum or bad format

`flags` bits:

| Bit | Name | Meaning |
|---|---|---|
| 0x01 | ESTOP | E-stop switch is open right now |
| 0x02 | LATCHED | E-stop latched, waiting for `R` |
| 0x04 | LINK | J and H lines stopped for 100 ms; stays set until `H` |
| 0x08 | LOCAL | local jog mode |
| 0x10 | CLAMPED | the last target hit a servo limit |
| 0x20 | HOLD | the host sent `H` |
| 0x40 | WAITING | no `H` since boot |
| 0x80 | UNKNOWN | no pose: after any reset, and after a failed PWM call. No PWM on at least one servo. Only `P` ends it |

`I,surgbot_arm,<proto>,<lo1>,<hi1>,...,<lo4>,<hi4>*HH` is sent at boot and
on `?`. It reports the protocol version and each servo's limits.

## Safety rules on the board

1. **E-stop.** A normally-closed switch from GPIO40 to GND. If the switch is
   pressed or a wire is cut, the pin reads HIGH and the servos freeze at once.
   This latches. The arm only moves again after the switch has been closed for
   50 ms, the host sends `R`, and then `H` before its next `J`.
2. **Link watchdog.** If no valid J or H line arrives for 100 ms, the servos
   freeze, and stay frozen when J lines return.
3. **No restart by itself.** After a boot, a lost link, an E-stop or local
   jog, J lines are ignored until the host has sent `H`. QNX sends `H` only
   while it is holding the arm, so it has noticed the stop and asks the
   surgeon to re-arm before it sends the next J.
4. **Hard limits.** Every target is clamped to each servo's limits, which
   are reported in the I line.
5. **Slew limit.** A servo moves at most 2.5° per 10 ms (250°/s), so no
   target can make the arm jump.
6. **Resets.** After any reset the board knows nothing about the arm (these
   servos do not report their position), so all four outputs stay off. A reset
   also latches, so `R` is needed too. Then `P` brings the servos up one at a
   time at the rest pose. Park only with the arm standing there, empty and
   supported, and with the servo adapter unplugged until the park has been
   confirmed: a servo jumps to its first angle. A failed PWM call counts as a
   reset, and the board takes the signal off all four servo pins. The board cannot see servo power and cannot see a stalled servo.
7. **Local jog** ends by itself when the host stops sending `L`. A new one starts only after an
   `H`, so a jog that lost the link never resumes by itself. The travel window is around HOME, so sessions do not add up.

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

# the real firmware against a fake board: 32 safety checks
g++ -std=gnu++17 -o fw_sim firmware/test/fw_sim.cpp && ./fw_sim

# laptop tool against the fake board on a pseudo-terminal (Linux/WSL)
./fw_sim --pty            # prints e.g. /dev/pts/6
python3 host/tools/armlink.py monitor /dev/pts/6
```

## Bring-up with the board

1. Flash the firmware:
   `arduino-cli compile --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M -u -p COM5 firmware/surgbot_arm`
   (board connected through its native USB port).
   To find the port, run `python host/tools/armlink.py ports`.
2. Wire the stop switch before the first power-on: GPIO40 and GND, normally
   closed. A jumper is not a stop switch while the servos are powered.
   Without the switch closed the board stays latched, which is the safe default.
3. `python host/tools/armlink.py monitor COM5` shows the joystick values;
   check each stick's direction.
4. After any reset, flash, USB replug or loss of servo power the board has no
   pose and keeps every servo off. Run `python host/tools/armlink.py park COM5`
   with the servo adapter unplugged and the empty arm at rest on a support. Plug
   the adapter in only after `park` says so. The whole first run is in
   [first-run.md](first-run.md).
5. Find the real joint limits with `python host/tools/armlink.py calib COM5`.
   It moves slowly, in a small range, and records only angles the board reported
   back. `armconf.py` turns the result into `SB_LINKS`, `INVERT`, `Q90`, `GRIP`
   and `SB_LIMITS` for `qnx/scripts/arm.conf`. Do not copy raw servo angles into
   `SB_LIMITS`: those are joint angles, servo = 90 + sign * (joint - q90). The
   board's own travel is `LIM_LO` / `LIM_HI` in `firmware/surgbot_arm/sbproto.h`.
6. `python host/tools/armlink.py wave COM5 --servo 2` tests follow mode:
   one servo sways ±10° around 90°.

## The QNX side: devarm's serial backend

`devarm -s /dev/ser2` drives the board instead of the simulator:

- **Status lines:** a reader thread at priority 55, just below the 1 kHz controller, parses the board's status lines.
- **Measured joints:** the servo angles converted back to joint angles. The servos have no position feedback, so this is the angle each one is being driven to.
- **Surgeon's hand:** the joysticks are rate inputs, integrated into a hand position (A up/down = forward/back, A left/right = left/right, B up/down = up/down, B left/right = gripper). armctl's motion scaling, tremor filter, no-go zone and clutch then work on that, exactly as with the simulator. Joystick A's button is the clutch.
- **Board state → QNX holds:**
  - E-stop pressed or latched → `SB_HOLD_ESTOP`
  - no status line for 100 ms → `SB_HOLD_LINK`
  - after an E-stop, the surgeon releases the switch and presses joystick B; devarm then sends `R`
- **Who keeps the board alive:** only the controller's exchange sends J/H lines, every 10 ms. If armctl dies, the board freezes itself 100 ms later, even before the safety monitor acts.

Options for the real arm, once its directions are checked:

| Option | Meaning |
|---|---|
| `-i mask` | reverse a joint (1 base, 2 shoulder, 4 elbow) |
| `-o b,s,e` | joint angle in degrees when that servo is at 90 (default `0,90,-90`; `arm.conf` sets it) |
| `-g open,closed` | gripper servo angles |
| `-J mask` | reverse a joystick axis |
| `-T mm` | add a 9 Hz synthetic tremor, to show the filter working |

### Connecting the board to the QNX VM

The board goes on the VM's second serial port, which QNX already serves as
`/dev/ser2`:

```sh
ARM_SERIAL=/dev/ttyACM0 host/scripts/vm-start.sh    # ESP32 passed into WSL with usbipd
ssh root@172.31.1.246 'DEVARM_ARGS="-s /dev/ser2" /data/surgbot/surgbot-start.sh'
```

With no hardware, use the simulated board instead. `fw_sim --pty` prints a
`/dev/pts/N` path; pass that as `ARM_SERIAL`, then run
`python3 host/tests/serial_e2e.py` (see its header). It checks the whole chain:

- the board's B button starts the work cycle, and nothing else does
- a person signing in, the stop switch, a cut link, a rebooting board, a killed
  controller and a killed cell keeper each hold the arm and the gripper exactly
- B is refused while a cause remains, and is counted as refused
- after the cause is gone it takes a fresh B, and the cycle goes on from the same place
- a board reset leaves the board with no pose; it is parked again by the test
  fixture, the hold needs a fresh B, and the jaws never close first
- a new controller (killed and restarted) and a restarted driver forget the old
  step, keep the pose and keep the jaws as they were
- every sample is checked, at both places, against the rule below
- start without arm.conf, or with a number missing, is refused in words
- the gripper opens only low over the table, at a placement
