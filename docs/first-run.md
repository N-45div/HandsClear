# First run with the real arm

For the owner, with the arm on the table. Work top to bottom. Do not skip a step.
Each step says what must happen. If it does not, stop and read the last section.

Until now the arm cycle ran only on the simulated board. Today it runs on the
real servos. The software cannot see where the arm is. It only knows what it
told the servos to do. So you measure, and the software refuses numbers that
do not fit.

## Rules for the whole day

- One hand stays near the plug of the 5 V servo adapter.
- Keep your hands and the cables out of the arm's path. Never reach in while it is powered.
- The stop switch must be wired from the start. It is a normally closed switch
  between GPIO40 and GND. A jumper is no stop. Use a jumper only while you hold the arm by hand.
- Servo power comes from the 5 V adapter, never from the ESP32 pins. All grounds are joined.
- The stop switch holds the arm where it is. It does not let it fall.
  Only the adapter plug lets it fall.

## 1. Wire the joysticks

The pins are in `docs/wiring.svg` and in `firmware/surgbot_arm/surgbot_arm.ino`.
Power the sticks from 3V3, never 5 V.

| Part | Pin |
|---|---|
| Joystick A left/right (VRx) | GPIO1 |
| Joystick A up/down (VRy) | GPIO2 |
| Joystick A button | GPIO38 |
| Joystick B left/right (VRx) | GPIO14 |
| Joystick B up/down (VRy) | GPIO3 |
| Joystick B button | GPIO39 |
| Stop switch | GPIO40 and GND |
| Servo signals: base, shoulder, elbow, gripper | GPIO42, GPIO41, GPIO47, GPIO21 |

Joystick B's button is the start button. Nothing else starts the arm.

## 2. Flash the board

Servo power off. USB cable in the board's native USB port. On Windows:

```
python host/tools/armlink.py ports
arduino-cli compile --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M -u -p COM5 firmware/surgbot_arm
```

Use your own COM number. The board must print no error.

## 3. Look at the board without arm power

```
python host/tools/armlink.py monitor COM5
```

Servo power is still off. You must see a line of angles and the flags `NO-POSE`
and `WAITING`, and after a flash also `LATCHED`. `NO-POSE` is right: the board does not know where the arm is,
so it sends no signal to any servo. Move each stick. The numbers must change.
Open the stop switch: the flag `ESTOP` must appear. Close it again. Press Ctrl+C.

## 4. Park the arm

The board forgets where the arm is whenever it loses power. After that it keeps
all servos off until you tell it the arm is empty and at rest.

1. Take every block out of the gripper.
2. Put the arm by hand in the rest pose: upper arm vertical, forearm level, base straight ahead.
3. Close the stop switch. Switch the servo adapter on. Keep holding the arm.
4. If the board says `LATCHED`, run `python host/tools/armlink.py resume COM5` first.
5. Run `python host/tools/armlink.py park COM5` and type `PARK`.

The servos now hold the rest pose. The gripper goes to the 90 degree position.
If an arm part moves a lot, pull the adapter plug and fix the pose first.

Do this again every time the board lost power, was flashed, or the USB cable was out.

## 5. Calibrate

```
python host/tools/armlink.py calib COM5
```

Follow what it asks. It moves one servo at a time. It asks you which joint
moved, and which way. Mark the limits with a margin. Pull every limit about
five degrees inward afterwards.
It also asks three lengths in mm: table to the shoulder shaft, shoulder shaft to
elbow shaft, elbow shaft to the middle between the jaws. It saves `arm_calib.json`.

Then turn it into numbers:

```
python host/tools/armconf.py arm_calib.json
```

## 6. Write arm.conf

Copy `qnx/scripts/arm.conf` to a place you can edit. Replace the first five
lines of numbers with the output of step 5: `SB_LINKS`, `INVERT`, `Q90`, `GRIP`, `SB_LIMITS`.
Then measure and write these four. Distances are in mm from the base axis on the table.
x is forward (where the arm points when straight ahead). y is left, seen from behind the arm.

| Name | What to measure |
|---|---|
| `POINTS` | `x1,y1,x2,y2`: the middle of the two places where the block stands |
| `PICK` | height of the middle between the jaws above the table when it holds the block |
| `CARRY` | the same height while carrying. Clearly above the block and everything else |
| `SPEED` | start with 20. The most allowed is 70 |

Also check `GRIP`. The second number must be the servo angle where the jaws hold
your block firmly and the servo does not strain or hum. Find it with
`python host/tools/armlink.py jog COM5` and the block in the jaws. Ctrl+C when done.

The two block places must be far enough apart for the arm to move between them.

## 7. Start the stack

Close the monitor and `jog` windows first: only one program may use the COM port.
The commands start from the repository folder.

1. In WSL: `ARM_SERIAL=tcp:127.0.0.1:7000,server,nowait host/scripts/vm-start.sh`
2. In Windows, and leave it open: `python host/tools/com_bridge.py COM5`
3. In WSL: `host/scripts/deploy.sh`
4. In WSL, with your edited file: `scp arm.conf root@172.31.1.246:/data/surgbot/arm.conf`
5. In WSL:

```
ssh root@172.31.1.246 'DEVARM_ARGS="-s /dev/ser2" SAFETY_ARGS="-w 40000 -m 64" CELL_ARGS="-N" /data/surgbot/surgbot-start.sh'
```

`SAFETY_ARGS` is the setting for the virtual machine. `CELL_ARGS="-N"` means no camera is asked. Nobody watches for hands then, so
keep everybody away from the arm. With the camera running, write `CELL_ARGS=" "` (one space between the quotes). Do not just
leave it out: no camera is the default. The arm then also waits for the camera to say the cell is clear.

What must happen: the script prints the process list and the people list.
A bad number stops the script at once with a plain sentence and **nothing is started**.
Fix the number in `arm.conf`, copy it again, and rerun step 5.

The first time, the keeper does not know who is inside. If the cell is empty:

```
ssh root@172.31.1.246 'echo override unknown > /dev/cell'
```

Now look at the driver:

```
ssh root@172.31.1.246 'cat /dev/surgarm'
```

You must see `backend serial`, a `board link` line that counts status frames, and `hold` with only
`REARM`. The joint angles must be near the rest pose. If you see `board pose unknown` do step 4.
If you see `outside joint or grip limits`, the rest pose is outside your `SB_LIMITS`. Check
`Q90`, `INVERT` and `SB_LIMITS`.

## 8. The first movement

The arm stands still until you press joystick B's button. Stand clear. Keep a hand at the adapter plug.
Press the button once.

What must happen, slowly:

1. The jaws are at 90 degrees. If that is not your open angle, they are not fully open, so the controller assumes
   they hold a block. It closes them fully. This is the only way it begins: it never opens first.
2. The arm lifts straight up to the `CARRY` height.
3. It moves over the nearer block place, goes down, and opens the jaws there.
4. Then it picks and carries the block between the two places, again and again.

Nothing may jump. The jaws open only at the bottom, over a block place.
Pull the plug (step 10) if anything is wrong. Watch one whole round at `SPEED` 20.
Only then raise it a little at a time.

## 9. Test every stop

Do each one with the arm moving, at the bottom of a `SPEED` 20 run. After each test the arm must
stay exactly where it was, jaws as they were.

1. **Stop switch.** Open it. The arm stops. Close it. Press B once: nothing moves
   (the first press only resets the board). Wait a little. Press B again: it goes on.
2. **A person.** `ssh root@172.31.1.246 'echo "in me 1234" > /dev/cell'`. The arm stops.
   Press B: nothing moves. Sign out with `echo "out me 1234" > /dev/cell`: still stopped.
   Press B: it goes on.
3. **The link.** Close the `com_bridge.py` window with Ctrl+C. The arm stops.
   Start the bridge again. The arm stays stopped until B is pressed.
4. **Controller.** `ssh root@172.31.1.246 'slay -f armctl'`. It stops, restarts by itself,
   and stays stopped until B is pressed.

`cat /dev/surgarm` always says why the arm is stopped and how many presses of B were refused.

## When it does not work

| What you see | What to do |
|---|---|
| A sentence about a point out of reach, or a limit | A number in `arm.conf` does not fit the arm. Fix the number. Check `SB_LINKS`, `POINTS`, `PICK`, `CARRY`. |
| `board pose unknown` | Step 4. |
| `outside joint or grip limits` | The pose of the board does not fit `SB_LIMITS`. Check `Q90`, `INVERT`, `SB_LIMITS`. |
| `board link  no status frame yet` | Is `com_bridge.py` running? Is the VM started with `ARM_SERIAL=tcp:...`? Is the COM port free? |
| B does nothing | `cat /dev/surgarm`. Read `hold`. People inside: sign them out. Stop switch open: close it. Wait one second with the stick centred, then press. |
| A joint moves the wrong way | Pull the plug. Flip its bit in `INVERT` (1 base, 2 shoulder, 4 elbow). Check `Q90`. |
| The arm goes to the wrong place | Pull the plug. `SB_LINKS`, `Q90` or `POINTS` is wrong. Measure again. |
| A servo hums or the arm presses on something | Pull the plug. If it presses on the table, raise `PICK`. Otherwise narrow `SB_LIMITS`. |
| The gripper does not hold the block | Change the second number of `GRIP`. |
| It stops by itself and will not go on | Normal after any stop. Clear the cause, then press B. |

## 10. Pulling the plug

1. First, open the stop switch. The arm keeps its pose.
2. If it must not stay powered, pull the plug of the 5 V servo adapter. The arm goes limp
   and falls. Catch it, or keep it away from people before you do this.
3. Never pull only the USB cable. The board then sends no signal and the servos may twitch.

## The numbers you measure

The three lengths, the servo angles of the rest pose and the limits (all from `calib`),
the open and closed angle of the gripper, the two block places, `PICK` and `CARRY`.
Everything else in `arm.conf` is a choice: the speed, and the sign of each joint.
