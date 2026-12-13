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
  One exception: with the stop switch open you may push the support (a box or books) under
  the forearm, from the side. No finger between the support and the arm.
- The stop switch is a normally closed switch between GPIO40 and GND. Wire it
  before the first power-on. A jumper is not a stop switch while the servos
  have power. Use a jumper only on a bench with no servo power.
- Servo power comes from the 5 V adapter, never from the ESP32 pins. All grounds are joined.
- After ANY loss of servo power, or if you are in doubt: adapter out, arm on its
  support, press the reset button on the board, then park (step 4). Servo power
  can be lost without the board noticing. The park tool refuses while the board
  still has its old pose, and that is on purpose.
- Never press the reset button of the board while the adapter is plugged in. The servo
  signals stop and the arm falls.
- The arm has no position sensors. If a joint is stuck, slips or stalls, nothing
  tells you. So the jaws can open above the table. Use light blocks only.
  Watch the arm with your own eyes.
- No block until every stop has been tested (step 9). The first movement and all
  the stop tests are without a block.
- `com_bridge.py` and `armlink.py` both need the COM port. Close `com_bridge.py`
  (Ctrl+C) before every `armlink.py` command. Start it again after.
- Measure with a ruler only when the adapter is out.
- The 5 V adapter must be strong enough. Four servos that strain at once can draw more than
  3 A. Read the label: use a 5 V adapter of 4 A or more, before the first park with the
  parts on the servos. If servos twitch or the arm sinks, stop and pull the plug.
- Before the arm moves after a park, the support must go. Never pull it out with the stop switch
  closed. How: "Taking the support away" at the end of step 4.
- Taking a block away: let the arm put it down, wait until it has gone up again, then open the
  stop switch, and push the block out with a ruler from the side. Not with your fingers.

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

The camera comes later, but its markers go up now, while nothing has power. Never reach into the
cell later with the arm powered. Print them and put them where a hand cannot hide both without
hiding the cell:

```
python host/vision/hands.py --markers markers.png
```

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
6. Plug the USB cable in again. Do not flash again, and do not do the board check
   again, unless something changed.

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

Do this after every flash, every USB replug, and after any loss of servo power or any doubt.
The order matters.

1. Unplug the servo adapter.
2. Take every block out of the gripper.
3. Put the arm in the rest pose (base straight ahead, upper arm straight up,
   forearm level, jaws half open). Let it rest on a support: a box or some books
   under the forearm. Nobody holds it.
4. Close `com_bridge.py` if it runs.
5. If the board still has its old pose (after a loss of servo power, or a doubt),
   `park` says "The board already has a pose" and does nothing. Then press the
   reset button on the board. The board now has no pose and is `LATCHED`.
6. Take your hands away.
7. Close the stop switch. If the board says `LATCHED`, run
   `python host/tools/armlink.py resume COM5` first.
8. Run `python host/tools/armlink.py park COM5`. Read what it says. Type `PARK`.
9. The tool brings the four servos up one at a time. Wait until it says
   `Parked`. It then tells you to plug in the adapter.
10. Keep your hands away. Plug in the adapter.

The servos now hold the rest pose. If a part moves a lot, pull the plug. Then the
pose was wrong, or the parts do not match the servos: do step 2.
If `park` says it failed, do not plug in. Read the last section.

### Taking the support away

The arm now rests on the support, with power. Before it moves (calibration in step 5, the first
movement in step 8) the support must go. In this order:

1. Open the stop switch. The arm is held where it is.
2. Pull the support out from the side. No finger between the support and the arm.
3. Take your hand away from the arm.
4. Close the stop switch. The board is `LATCHED` now.
5. For calibration: run `python host/tools/armlink.py resume COM5`. For the first movement:
   nothing now. Step 8 says when to press B.

## 5. Calibrate

Calibration moves the arm, a little at a time and slowly. Before you start:

- No block in the jaws, and no block anywhere near them. Nothing under or beside the arm.
- Close `com_bridge.py` (the COM port).
- Hands out of the way.
- The plug of the servo adapter within reach. Pull it if anything is wrong.
- Shoulder and elbow start high above the table. Keep them high.
- The support is out, as in "Taking the support away" (step 4), and the board is not latched.

```
python host/tools/armlink.py calib COM5
```

The arm must already be parked (step 4). Type `GO` when it asks. It moves one
servo at a time, in a small range of its own, and wiggles it. It asks which joint moved
and which way. It refuses to go on if a joint is not on the servo it expects.
It records an angle only after the board reported that angle back.

The shoulder may lean up to 50 degrees forward. Leaning forward lowers the jaws.
Watch them. Mark the limit while the jaws are still at least 3 cm over the table.
The elbow and the base have a smaller range, and the elbow may go down only 23 degrees from level.
The range is measured from the rest pose, not from where the arm stands. Starting `calib` again
does not give more. An arm that stands outside the range can only move back into it.

The gripper: lay the block on the table beside the arm, out of its reach. Open the jaws
and mark it. Then close them until the gap looks a little narrower than the block. You judge
by eye. Mark that as closed. Never put the block in the jaws here.

If the board stops (stop switch, lost link), calibration stops and says so. Nothing is saved.
Pull the plug, find the cause, then do the steps of step 4 again, and start over.

Mark every limit about five degrees before the joint really has to stop. Do not change
the numbers by hand afterwards.
The marked angles are saved in `arm_calib.json` when the gripper is done.
Then the tool asks you to do three things in this order: open the stop switch, put the
support under the forearm, pull the plug of the adapter. Only then type `MEASURE`.
It asks three lengths in mm: table to the shoulder shaft, shoulder shaft to
elbow shaft, elbow shaft to the middle between the jaws. Measure with the adapter out.
The lengths are added to the file.

Leave the arm like this, on its support with the adapter out, until step 7. The board did not see
that power was lost, so the arm is parked again there.

Now turn the angles into numbers. This checks that the pins are in the right order too:

```
python host/tools/armconf.py arm_calib.json
```

It also prints a suggestion for `POINTS`, `PICK` and `CARRY` that fits your lengths and limits.
If nothing fits, it says which limit is in the way.

If it prints no `GRIP` line, the jaws at rest (90 degrees, half open) are not inside the angles
you marked, with 2 degrees to spare. Use a narrower block, so that the closed gap is wider, or fit
the gripper horn again with the jaws half open at rest (step 2), and calibrate again.

## 6. Write arm.conf

Copy `qnx/scripts/arm.conf` to a place you can edit. Replace the first five
lines of numbers with the output of step 5: `SB_LINKS`, `INVERT`, `Q90`, `GRIP`, `SB_LIMITS`.
The limits are joint angles, not servo angles. `armconf.py` has done the conversion. Do not type raw servo angles there.
Then write these four. Distances are in mm from the base axis on the table.
x is forward (where the arm points when straight ahead). y is left, seen from behind the arm.

| Name | What to measure |
|---|---|
| `POINTS` | `x1,y1,x2,y2`: the middle of the two places where the block stands. Measure them, or put the blocks where the suggestion of `armconf.py` says |
| `PICK` | height of the middle between the jaws above the table when it holds the block. Measure it. The suggestion of `armconf.py` is only a height that fits |
| `CARRY` | the same height while carrying. Clearly above the block and everything else |
| `SPEED` | start with 20. The most allowed is 70 |

When you know `PICK`, run `python host/tools/armconf.py arm_calib.json --pick MM` with your
number. The `POINTS` and `CARRY` it suggests then fit that height.

Every number must be in the file. If one is missing, the stack does not start
and says which one. Numbers from your shell do not replace a missing one.

Also check `GRIP`. The second number is the servo angle of the closed jaws. Start with the
`closed` number of `calib`: a gap a little narrower than your block. Run the cycle (step 8
and later) and see if the block slips. If it does, make the second number 3 degrees
further from the first one, and run again. Change it by 3 degrees between runs, never
more. The servo must not strain or hum.
Never move the arm by hand or by stick with a block in the jaws.

You do not need `armlink.py jog` for anything in this guide.

The two block places must be far enough apart for the arm to move between them.

## 7. Start the stack

Close the monitor window first: only one program may use the COM port.
All `armlink.py` commands are done by now. `com_bridge.py` is the only one that keeps the port.
The commands start from the repository folder.
Do step 4 now, all of it: the reset button, `resume`, `park`, the adapter, and taking the support away.

1. In WSL: `ARM_SERIAL=tcp:127.0.0.1:7000,server,nowait host/scripts/vm-start.sh`
   It must say `arm board on the target's second serial port`. If it says `VM already running`, the
   machine runs without the arm: stop it with
   `(source ~/qnx800/qnxsdp-env.sh; cd ~/qnxvm && mkqnximage --stop)` and start it again like this.
2. In Windows, and leave it open: `python host/tools/com_bridge.py COM5`
3. In WSL: `host/scripts/deploy.sh`
4. In WSL, with your edited file: `scp arm.conf root@172.31.1.246:/data/surgbot/arm.conf`
5. In WSL:

```
ssh root@172.31.1.246 'DEVARM_ARGS="-s /dev/ser2" SAFETY_ARGS="-w 40000 -m 64" CELL_ARGS="-N" /data/surgbot/surgbot-start.sh'
```

`SAFETY_ARGS` is the setting for the virtual machine. `CELL_ARGS="-N"` means no camera is asked.
The first movement and the stop tests stay without the camera. Nobody but you is in the room,
and your hand is at the plug. Nobody watches for hands then, so keep everybody else away from
the arm. The camera comes in step 10.
The job is the cycle of `arm.conf`. The script runs `armctl -K` on it first. An
`ARMCTL_ARGS` of your own is accepted only with `-C` and only if that check passes.

What must happen: the script prints the process list and the people list.
A missing `arm.conf`, a missing number or a bad number stops the script at once
with a plain sentence and **nothing is started**.
Fix the file, copy it again, and run item 5 of this list again.
The script also checks the first path from the rest pose: straight up, across at
carry height or higher, then down. It never goes diagonally down. If that path does not fit
your limits, it refuses.

The first time, the keeper does not know who is inside. If the cell is empty:

```
ssh root@172.31.1.246 'echo override unknown > /dev/cell'
```

Now look at the driver:

```
ssh root@172.31.1.246 'cat /dev/surgarm'
```

You must see `backend serial`, a `board link` line that counts status frames, and `hold` with
`REARM`. `ESTOP` beside it is right as long as the board is still latched from the stop switch. The joint angles must be near the rest pose. If you see `board pose unknown` do step 4.
If you see `outside joint or grip limits`, the rest pose is outside your `SB_LIMITS`. Check
`Q90`, `INVERT` and `SB_LIMITS`.

## 8. The first movement

The support is out (step 4) and the stop switch is closed. The arm stands still until you press
joystick B's button. Stand clear. Keep a hand at the adapter plug, but not in the arm's path.
Press the button once. If the board was latched, that press only resets it: wait a little and press
again.

The software forgets any old step whenever the controller starts or the board lost its pose.
It then never closes the jaws first. What must happen, slowly:

1. The jaws are not fully open, so the controller keeps them as they are.
   (If they are fully open, it starts a normal cycle instead.)
2. The arm lifts straight up to the `CARRY` height. If it stands higher than that already, it stays
   at its height. From the rest pose it is higher: the rest pose is the shoulder height plus the
   upper arm, far above `CARRY`.
3. It moves across, at the height it has, or at the `CARRY` height if that is higher, to the nearer
   block place, and goes down.
4. It opens the jaws there. With one block and two places, the nearer place is right for both ways
   the block may be going.
5. Then it picks and carries the block between the two places, again and again.

Do this with no block. The jaws close on nothing, on the gap you marked.
If the arm cannot take that way from where it stands (the way up, across and down),
it does not move at all. It writes a plain sentence to the log:
`ssh root@172.31.1.246 slog2info | grep armctl`. Cut the power as in step 12 (stop switch open,
support under the arm, then the plug), park the arm (step 4), then press B again.

Nothing may jump. The jaws open only at the bottom, over a block place.
Pull the plug (step 12) if anything is wrong. Watch one whole round at `SPEED` 20.
Only then raise it a little at a time.

## 9. Test every stop

Do each one with the arm moving, at `SPEED` 20, with no block in the jaws.
Do all of them before the first block. After each test the arm must
stay exactly where it was, jaws as they were.

1. **Stop switch.** Open it. The arm stops. Close it. Press B once: nothing moves
   (the first press only resets the board). Wait a little. Press B again: it goes on.
2. **A person.** Sign in: `ssh root@172.31.1.246 'echo "in me 1234" > /dev/cell'`. The arm stops.
   Press B: nothing moves. Sign out: `ssh root@172.31.1.246 'echo "out me 1234" > /dev/cell'`. Still stopped.
   Press B: it goes on.
3. **B held down.** Hold B while the person signs out. The arm must not start.
   Let go, wait, press again. Only a new press starts it.
4. **The link.** Close the `com_bridge.py` window with Ctrl+C. The arm stops.
   Start the bridge again. The arm stays stopped until B is pressed. After that press
   it does not simply go on: it goes up first, then across to the nearer place, and so on, as in step 8.
5. **Controller.** `ssh root@172.31.1.246 'slay -f armctl'`. It stops, restarts by itself,
   and stays stopped until B is pressed. It forgets its step and goes up first (step 8).

The reset button of the board is not a stop, and there is nothing to test: the servos lose their
signal and the arm falls.

`cat /dev/surgarm` always says why the arm is stopped and how many presses of B were refused.

## 10. Turn the camera on

Only after every stop test passed. The markers are up already (step 1).

1. Stop the stack. In WSL: `ssh root@172.31.1.246 /data/surgbot/surgbot-stop.sh`
2. Start the cell screen, in WSL, and leave it open: `python3 host/dashboard/server.py`
3. Start the stack again, now without `CELL_ARGS`. With the real arm, needing the camera is then the default:

```
ssh root@172.31.1.246 'DEVARM_ARGS="-s /dev/ser2" SAFETY_ARGS="-w 40000 -m 64" /data/surgbot/surgbot-start.sh'
```

4. In Windows, and leave it open: `pip install opencv-contrib-python`, then `python host/vision/hands.py`.
   It uses the first camera and the cell screen on this laptop.

The arm is held until the camera says the cell is clear. If it says that somebody may be inside,
give the `override unknown` command of step 7 again. Press B (twice, if the board says it was
latched). Hold a sheet of paper in front of the lens, with your hands away from the arm: the arm must stop.

## 11. The first block

A light block only. A stall is not noticed, so the jaws can open above the table.

1. Let the arm run without a block. Wait until the jaws have opened at a place and the arm has gone up again
   over that place. Then open the stop switch. The jaws now hang open above the place.
2. Push the block to that place with a ruler, from the side. Not with your fingers: the arm has power.
3. Take the ruler out. Close the stop switch. Press B, wait a little, press B again. The arm goes down
   with open jaws and picks the block up.
4. Watch one whole round at `SPEED` 20. Then you may repeat the stop tests with the block, one by one.

Before you stop the stack, start it again or park, take the block away: let the arm put it down,
wait until the arm has gone up again, open the stop switch, and push the block out with a ruler from
the side. After a fresh start the arm first goes down with half closed jaws, and a block standing
there would be hit.

## When it does not work

| What you see | What to do |
|---|---|
| A sentence about a point out of reach, or a limit | A number in `arm.conf` does not fit the arm. Fix the number. Check `SB_LINKS`, `POINTS`, `PICK`, `CARRY`. |
| Start refused, naming `arm.conf` or a number | Put the file in `/data/surgbot/` and fill in every number (step 6). |
| `board pose unknown` | Step 4. |
| `park` says the board already has a pose | Adapter out, arm on its support, press the reset button on the board, `resume`, then `park` (step 4). |
| `park` fails | Do not plug in the adapter. Check the stop switch, `resume`, and the link. Try again. |
| The arm does not move after B, and the log says it cannot take the way | Step 12 first (stop switch open, support under, plug out), then park (step 4), then press B again. |
| Servos twitch, or the arm sinks, when all four are powered | Pull the plug. The adapter is too weak. Use a 5 V one of 4 A or more. |
| `outside joint or grip limits` | The pose of the board does not fit `SB_LIMITS`. Check `Q90`, `INVERT`, `SB_LIMITS`. |
| `board link  no status frame yet` | Is `com_bridge.py` running? Is the VM started with `ARM_SERIAL=tcp:...`? Is the COM port free? |
| B does nothing | `cat /dev/surgarm`. Read `hold`. People inside: sign them out. Stop switch open: close it. Wait one second with the stick centred, then press. |
| A joint moves the wrong way | Pull the plug. Flip its bit in `INVERT` (1 base, 2 shoulder, 4 elbow). Check `Q90`. |
| The arm goes to the wrong place | Pull the plug. `SB_LINKS`, `Q90` or `POINTS` is wrong. Measure again. |
| A servo hums or the arm presses on something | Pull the plug. If it presses on the table, raise `PICK`. Otherwise narrow `SB_LIMITS`. |
| The gripper does not hold the block | Make the second number of `GRIP` 3 degrees further from the first. Run again. |
| It stops by itself and will not go on | Normal after any stop. Clear the cause, then press B. |

## 12. Cutting power

1. First, open the stop switch. The arm keeps its pose.
2. If it must not stay powered, push the support under the forearm. Hands away from the arm. Then pull the plug of
   the 5 V servo adapter. The arm goes limp and rests on the support. Do not catch it.
3. Never pull only the USB cable. The board then sends no signal and the servos may twitch.
4. After any power cut, or any doubt: adapter out, arm on its support, reset button on the board, then park (step 4).

## The numbers you measure

The three lengths, the servo angles of the rest pose and the limits (all from `calib`),
the open and closed angle of the gripper, the two block places, `PICK` and `CARRY`.
`armconf.py` suggests places and a `CARRY`. `PICK` you measure: it is the grip height of your block.
Everything else in `arm.conf` is a choice: the speed, and the sign of each joint.
