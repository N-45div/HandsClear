# First run with the real arm

For the owner, with the arm on the table. Work top to bottom. Do not skip a step.
Each step says what must happen. If it does not, stop and read the last section.

Until now the arm cycle ran only on the simulated board. Today it runs on the
real servos. The arm has no position sensors. The software does not see where
the arm is. It only knows what it told the servos to do. A servo that stalls or
slips is not noticed. So you measure, you go slowly, and the software refuses
numbers that do not fit.

## Rules for the whole day

- Nobody holds the arm while power comes on. A servo jumps to its first angle
  when it gets power. A hand in the arm can be hurt.
- The servo adapter has a plug. Keep the plug within reach. Pulling it is the
  only way to cut servo power.
- A stopped arm is held where it is. It is not limp. Do not push it.
- Keep your hands and the cables out of the arm's path. Never reach in while it is powered.
- The stop switch is a normally closed switch between GPIO40 and GND. Wire it
  before the first power-on. A jumper is not a stop switch while the servos
  have power. Use a jumper only on a bench with no servo power.
- Servo power comes from the 5 V adapter, never from the ESP32 pins. All grounds are joined.
- Park again after every reset, flash, USB replug, or loss of servo power
  (step 4). Servo power can be lost without the board noticing. If you
  are not sure, park again.
- The arm has no position sensors. If a joint is stuck or slips, nothing tells you.
  Watch the arm with your own eyes.
- Test the stops without a block, and slowly, first.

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

## 2. Line the arm up with its servos (first time only)

Do this also when the arm is already built. Nobody knows yet at which angles the
parts were fitted. If they do not match, the arm jumps when it gets power.
So the servos turn once with nothing on them.

The **rest pose** is: base straight ahead, upper arm straight up, forearm level
and pointing forward, jaws half open.

1. Everything unplugged. Take the arm parts off the servos, so that every servo
   can turn without moving anything: undo the small screw in the middle of each
   horn and pull the horn off.
2. Do step 3 and step 4 like this, with the parts off. When you plug in the
   adapter, the servos turn to their rest angles. Wait until they are still.
3. Unplug the adapter, then the USB cable. From now on do not turn a servo by hand.
4. Put each part back on its servo in the rest pose. The teeth allow only some
   positions: take the nearest one. Put the screws back.
5. Check by eye that no part touches the table, a cable or another part.

Then do step 4 again, now with the arm on it. It should hardly move.

## 3. Flash the board

Servo adapter unplugged. USB cable in the board's native USB port. On Windows:

```
python host/tools/armlink.py ports
arduino-cli compile --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M -u -p COM5 firmware/surgbot_arm
```

Use your own COM number. The board must print no error.

Now look at the board. The adapter is still unplugged.

```
python host/tools/armlink.py monitor COM5
```

You must see a line of angles and the flags `NO-POSE` and `WAITING`, and after
a flash also `LATCHED`. `NO-POSE` is right: the board does not know where the
arm is, so it sends no signal to any servo. Move each stick. The numbers must
change. Open the stop switch: the flag `ESTOP` must appear. Close it again.
Press Ctrl+C.

## 4. Park the arm

Do this after every reset, flash, USB replug, or loss of servo power.
The order matters.

1. Unplug the servo adapter.
2. Take every block out of the gripper.
3. Put the arm in the rest pose (base straight ahead, upper arm straight up,
   forearm level, jaws half open). Let it rest on a support: a box or some books
   under the forearm. Nobody holds it.
4. Take your hands away.
5. Close the stop switch. If the board says `LATCHED`, run
   `python host/tools/armlink.py resume COM5` first.
6. Run `python host/tools/armlink.py park COM5`. Read what it says. Type `PARK`.
7. The tool brings the four servos up one at a time. Wait until it says
   `Parked`. It then tells you to plug in the adapter.
8. Keep your hands away. Plug in the adapter.

The servos now hold the rest pose. If a part moves a lot, pull the plug. Then the
pose was wrong, or the parts do not match the servos: do step 2.
If `park` says it failed, do not plug in. Read the last section.

## 5. Calibrate

Calibration moves the arm, a little at a time and slowly. Before you start:

- No block in the jaws. Nothing under or beside the arm.
- Hands out of the way.
- The plug of the servo adapter within reach. Pull it if anything is wrong.
- Shoulder and elbow start high above the table. Keep them high.

```
python host/tools/armlink.py calib COM5
```

The arm must already be parked (step 4). Type `GO` when it asks. It moves one
servo at a time, in a small range of its own, and wiggles it. It asks which joint moved
and which way. It refuses to go on if a joint is not on the servo it expects.
It records an angle only after the board reported that angle back.

If the board stops (stop switch, lost link), calibration stops and says so. Nothing is saved.
Pull the plug, find the cause, then resume and park again, and start over.

Mark the limits with a margin. Pull every limit about five degrees inward afterwards.
It also asks three lengths in mm: table to the shoulder shaft, shoulder shaft to
elbow shaft, elbow shaft to the middle between the jaws. It saves `arm_calib.json`.

Then turn it into numbers. This checks that the pins are in the right order too:

```
python host/tools/armconf.py arm_calib.json
```

## 6. Write arm.conf

Copy `qnx/scripts/arm.conf` to a place you can edit. Replace the first five
lines of numbers with the output of step 5: `SB_LINKS`, `INVERT`, `Q90`, `GRIP`, `SB_LIMITS`.
The limits are joint angles, not servo angles. `armconf.py` has done the conversion. Do not type raw servo angles there.
Then measure and write these four. Distances are in mm from the base axis on the table.
x is forward (where the arm points when straight ahead). y is left, seen from behind the arm.

| Name | What to measure |
|---|---|
| `POINTS` | `x1,y1,x2,y2`: the middle of the two places where the block stands |
| `PICK` | height of the middle between the jaws above the table when it holds the block |
| `CARRY` | the same height while carrying. Clearly above the block and everything else |
| `SPEED` | start with 20. The most allowed is 70 |

Every number must be in the file. If one is missing, the stack does not start
and says which one.

Also check `GRIP`. The second number must be the servo angle where the jaws hold
your block firmly and the servo does not strain or hum. Find it with
`python host/tools/armlink.py jog COM5` and the block in the jaws. Jog moves only
while you hold a stick button and only a short way from where it began. It
stops when the program stops. Ctrl+C when done.

The two block places must be far enough apart for the arm to move between them.

## 7. Start the stack

Close the monitor and `jog` windows first: only one program may use the COM port.
The commands start from the repository folder.
The board must be parked and the adapter plugged in (step 4).

1. In WSL: `ARM_SERIAL=tcp:127.0.0.1:7000,server,nowait host/scripts/vm-start.sh`
2. In Windows, and leave it open: `python host/tools/com_bridge.py COM5`
3. In WSL: `host/scripts/deploy.sh`
4. In WSL, with your edited file: `scp arm.conf root@172.31.1.246:/data/surgbot/arm.conf`
5. In WSL:

```
ssh root@172.31.1.246 'DEVARM_ARGS="-s /dev/ser2" SAFETY_ARGS="-w 40000 -m 64" CELL_ARGS="-N" /data/surgbot/surgbot-start.sh'
```

`SAFETY_ARGS` is the setting for the virtual machine. `CELL_ARGS="-N"` means no camera is asked. Nobody watches for hands then, so
keep everybody away from the arm. Leave it out when the camera runs: with the real arm, needing the camera is the default.
The arm then also waits for the camera to say the cell is clear.

What must happen: the script prints the process list and the people list.
A missing `arm.conf`, a missing number or a bad number stops the script at once
with a plain sentence and **nothing is started**.
Fix the file, copy it again, and rerun step 5.
The script also checks the first path from the rest pose: straight up, across at
carry height, then down. It never goes diagonally down. If that path does not fit
your limits, it refuses.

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

The arm stands still until you press joystick B's button. Stand clear. Keep a hand at the adapter plug,
but not in the arm's path. Press the button once.

The software forgets any old step whenever the controller starts or the board lost its pose.
It then never closes the jaws first. What must happen, slowly:

1. The jaws are not fully open, so the controller keeps them as they are.
   (If they are fully open, it starts a normal cycle instead.)
2. The arm lifts straight up to the `CARRY` height.
3. It moves across at that height to the nearer block place, and goes down.
4. It opens the jaws there. With one block and two places, the nearer place is right for both ways
   the block may be going.
5. Then it picks and carries the block between the two places, again and again.

Nothing may jump. The jaws open only at the bottom, over a block place.
Pull the plug (step 10) if anything is wrong. Watch one whole round at `SPEED` 20.
Only then raise it a little at a time.

## 9. Test every stop

Do each one with the arm moving, at `SPEED` 20, first with no block in the jaws.
Then do it with a block. After each test the arm must
stay exactly where it was, jaws as they were.

1. **Stop switch.** Open it. The arm stops. Close it. Press B once: nothing moves
   (the first press only resets the board). Wait a little. Press B again: it goes on.
2. **A person.** Sign in: `ssh root@172.31.1.246 'echo "in me 1234" > /dev/cell'`. The arm stops.
   Press B: nothing moves. Sign out: `ssh root@172.31.1.246 'echo "out me 1234" > /dev/cell'`. Still stopped.
   Press B: it goes on.
3. **B held down.** Hold B while the person signs out. The arm must not start.
   Let go, wait, press again. Only a new press starts it.
4. **The link.** Close the `com_bridge.py` window with Ctrl+C. The arm stops.
   Start the bridge again. The arm stays stopped until B is pressed.
5. **Controller.** `ssh root@172.31.1.246 'slay -f armctl'`. It stops, restarts by itself,
   and stays stopped until B is pressed. It forgets its step and goes up first (step 8).
6. **A board reset.** Press the reset button on the board. All servo signals stop, and the arm may sag.
   This is the reason for the rules above.
   Park again (step 4) before you go on.

`cat /dev/surgarm` always says why the arm is stopped and how many presses of B were refused.

## When it does not work

| What you see | What to do |
|---|---|
| A sentence about a point out of reach, or a limit | A number in `arm.conf` does not fit the arm. Fix the number. Check `SB_LINKS`, `POINTS`, `PICK`, `CARRY`. |
| Start refused, naming `arm.conf` or a number | Put the file in `/data/surgbot/` and fill in every number (step 6). |
| `board pose unknown` | Step 4. |
| `park` fails | Do not plug in the adapter. Check the stop switch, `resume`, and the link. Try again. |
| `outside joint or grip limits` | The pose of the board does not fit `SB_LIMITS`. Check `Q90`, `INVERT`, `SB_LIMITS`. |
| `board link  no status frame yet` | Is `com_bridge.py` running? Is the VM started with `ARM_SERIAL=tcp:...`? Is the COM port free? |
| B does nothing | `cat /dev/surgarm`. Read `hold`. People inside: sign them out. Stop switch open: close it. Wait one second with the stick centred, then press. |
| A joint moves the wrong way | Pull the plug. Flip its bit in `INVERT` (1 base, 2 shoulder, 4 elbow). Check `Q90`. |
| The arm goes to the wrong place | Pull the plug. `SB_LINKS`, `Q90` or `POINTS` is wrong. Measure again. |
| A servo hums or the arm presses on something | Pull the plug. If it presses on the table, raise `PICK`. Otherwise narrow `SB_LIMITS`. |
| The gripper does not hold the block | Change the second number of `GRIP`. |
| It stops by itself and will not go on | Normal after any stop. Clear the cause, then press B. |

## 10. Cutting power

1. First, open the stop switch. The arm keeps its pose.
2. If it must not stay powered, make sure the arm rests on a support. Hands away from the arm. Then pull the plug of
   the 5 V servo adapter. The arm goes limp and falls onto the support. Do not catch it.
3. Never pull only the USB cable. The board then sends no signal and the servos may twitch.
4. After any power cut, park again before the next run (step 4).

## The numbers you measure

The three lengths, the servo angles of the rest pose and the limits (all from `calib`),
the open and closed angle of the gripper, the two block places, `PICK` and `CARRY`.
Everything else in `arm.conf` is a choice: the speed, and the sign of each joint.
