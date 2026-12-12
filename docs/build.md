# Build, run and test

The short way, with a simulated arm, is in the [README](../README.md#try-it).
This page has the rest. Commands run from the repository folder, in Linux or
WSL2, unless it says Windows.

## What you need

- **QNX SDP 8.0**, installed with QNX Software Center. The scripts look in
  `~/qnx800`; set `QNX_SDP` if it is somewhere else. It is not part of this
  repository, and you need your own licence.
- `qemu-system-x86_64` with KVM, `dnsmasq`, `make`, `ssh`, Python 3.
- `g++` for the tests of the arm board's firmware.
- For the camera: Python 3 with `opencv-contrib-python`.
- For the real arm: `arduino-cli` with the `esp32:esp32` core, and Python 3 with
  `pyserial`.

The target is `172.31.1.246` and the laptop is `172.31.1.1`, on a network that
exists only on the laptop.

## Build without starting anything

```sh
source ~/qnx800/qnxsdp-env.sh
make -C qnx          # qcc, output in qnx/build/x86_64
make -C qnx check    # unit tests, with the laptop's own compiler
```

## Start and stop

```sh
ssh root@172.31.1.246 /data/surgbot/surgbot-start.sh
ssh root@172.31.1.246 /data/surgbot/surgbot-stop.sh
```

`surgbot-start.sh` explains its settings at the top. `CELL_ARGS` is the one to
know. With the simulated arm, no camera is the default, and only the list and the
start button count. With the real arm, the camera is needed unless you say
`CELL_ARGS="-N"`.

## The camera AI

1. Start the cell so that it needs the camera:

   ```sh
   ssh root@172.31.1.246 'CELL_ARGS=" " /data/surgbot/surgbot-start.sh'
   ```

   The arm is held now, because nobody has said "clear" yet.
2. Print the two markers, cut them out with their white border, and put them
   where a hand cannot hide both without hiding the cell:

   ```sh
   python host/vision/hands.py --markers markers.png
   ```
3. Run the detector next to the cell screen's server. On Windows, run it in
   Windows: that is where the camera is.

   ```sh
   pip install opencv-contrib-python
   python host/vision/hands.py                    # the first camera
   python host/vision/hands.py --source clip.mp4  # or a recording
   ```

Cover the camera, turn it away or stop the program: each of them holds the arm.

To see what a wrong camera AI can do, run `python host/tools/lying_ai.py` in place of
the detector. It never looks and always says "clear". Sign in and press START: refused.

The model is an off-the-shelf one, see [MODEL.md](../host/vision/MODEL.md).

## Phones

The sign-in page is at <http://localhost:8091> on the laptop. To open it on a
phone in the same network, when the server runs in WSL:

```sh
python host/tools/phone_relay.py --qr q.png     # in Windows
```

It passes on the sign-in page and nothing that stops or starts the arm. The page
is plain HTTP, so use your own hotspot and not a public network.

## Look at it with QNX's own tools

```sh
ssh root@172.31.1.246 cat /dev/cell                    # who is signed in
ssh root@172.31.1.246 cat /dev/surgarm                 # why the arm is held
ssh root@172.31.1.246 /data/surgbot/surgbot-status.sh  # that, plus pidin and slog2info
host/scripts/trace.sh 5                                # kernel event trace, 5 seconds
```

`trace.sh` leaves `trace/surgbot.kev`, which opens in the Momentics System
Profiler, and the same trace as text.

## The secure image

A second virtual machine, where the programs are in the boot image, SLM starts
them, and the kernel enforces what each of them may open:

```sh
SECURE=1 host/scripts/vm-create.sh
```

When it is built, the script prints how to start it, where to read its address
and how to run the access check. It is a machine of its own, with its own
address; the default one is not touched. Only root with the SSH key can log in.
[security-policy.md](security-policy.md) says what is enforced, what is only our
own code, and what nothing enforces.

## Tests

| Test | Where | What it tries |
|---|---|---|
| `make -C qnx check` | laptop | The list, the hold rules, kinematics, the serial protocol |
| `surgbot-cell-test.sh` | target, simulated arm | To lose the person who is signed in |
| `surgbot-faults.sh` | target, simulated arm | Programs killed and stopped: the arm stays still until a start |
| `surgbot-diary-test.sh` | target, simulated arm | The diary: nothing lost, nothing twice, a damaged file, a write that fails |
| `surgbot-check.sh` | secure image | Accesses that must be refused, and ones that must work |
| `host/tests/pull_plug.sh` | laptop, secure image | The virtual machine killed right after a sign-in; the diary's saved entries survive |
| `fw_sim` | laptop | The arm board's own rules, with its real firmware |
| `host/tests/serial_e2e.py` | laptop and target | The whole chain with a simulated arm board |

```sh
ssh root@172.31.1.246 /data/surgbot/surgbot-cell-test.sh
ssh root@172.31.1.246 /data/surgbot/surgbot-faults.sh
ssh root@172.31.1.246 /data/surgbot/surgbot-diary-test.sh
g++ -std=gnu++17 -o fw_sim firmware/test/fw_sim.cpp && ./fw_sim
```

The steps for `serial_e2e.py` are at the top of that file.

## The real arm

Read [first-run.md](first-run.md) first, from top to bottom. It goes from the
wiring to the first movement and to the test of every stop. The wiring is in
[wiring.svg](wiring.svg), the messages between QNX and the board are in
[protocol.md](protocol.md).

The board has rules of its own, whatever QNX does: an open stop switch and a
lost connection freeze the servos where they are, every target is kept inside
the limits, and a servo never jumps.

## What is where

| Path | What it is |
|---|---|
| `qnx/cell` | `/dev/cell`: the list of people, its record, the camera's word |
| `qnx/devarm` | `/dev/surgarm`: the lock, the arm simulator and the link to the real arm |
| `qnx/armctl` | The job: the movements |
| `qnx/safetymon` | Watches the job and starts it again |
| `qnx/vision` | Takes the camera reports from the network |
| `qnx/telemetry` | State out to the screens, sign-ins in |
| `qnx/aiload`, `qnx/vcpuspin` | A compute load for tests; keeps virtual CPUs awake |
| `qnx/image` | The secure image: policy, start order, access check |
| `qnx/common`, `qnx/tests`, `qnx/scripts` | Shared code, unit tests, scripts for the target |
| `firmware` | The arm board: firmware, its test, a sketch to centre the servos |
| `host/dashboard` | The cell screen and the phone page |
| `host/vision` | The hand detector |
| `host/scripts`, `host/tools`, `host/tests` | Scripts for the virtual machine, tools for the arm board and phones, tests |
