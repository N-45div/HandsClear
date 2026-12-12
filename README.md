# SurgBot

A teleoperated surgical instrument arm whose control software runs on **QNX 8.0**.
The surgeon's joysticks drive a small servo arm through a 1 kHz real-time control
loop with tremor filtering, motion scaling and a no-go zone. An independent
safety monitor freezes the arm if the controller crashes, hangs or stops meeting
its deadlines, and the arm driver freezes it if the safety monitor itself goes
away.

> **Demonstrator only, not a medical device.**

| | |
|---|---|
| Hackathon category | Robotics & Medical (QNX Global Hackathon) |
| Operating system | QNX OS 8.0 (QNX SDP 8.0) |
| Target | x86_64 virtual machine on QEMU, built with `mkqnximage` |
| Toolchain | `qcc` from SDP 8.0 (GCC 12), `-Vgcc_ntox86_64` |
| Arm hardware (optional) | ESP32-S3 board, 4 hobby servos, 2 joysticks, E-stop switch |

Everything can be built and run with no hardware: the arm driver has a
simulator, and the firmware can run on a simulated board.

## Architecture

```mermaid
flowchart LR
    subgraph HOST["Laptop: Windows with WSL2, or Linux"]
        DASH["dashboard<br/>host/dashboard"]
    end

    subgraph QNX["QNX 8.0 target: x86_64 on QEMU"]
        SM["safetymon<br/>priority 70"]
        CTL["armctl<br/>priority 60, 1 kHz loop"]
        DEV["devarm<br/>resource manager /dev/surgarm"]
        TEL["telemetry<br/>priority 15"]
        AI["aiload<br/>priority 10"]
        SHM[("shared memory<br/>/surgbot")]
    end

    subgraph BOARD["Arm board: ESP32-S3"]
        FW["surgbot_arm firmware<br/>servos, joysticks, E-stop"]
    end

    SM -- "starts and restarts" --> CTL
    CTL -- "heartbeat pulse, every cycle" --> SM
    CTL -- "devctl: joint command in, state out" --> DEV
    SM -- "devctl: hold / release" --> DEV
    TEL -- "devctl: E-stop / resume" --> DEV
    DEV <-->|"serial: text lines with a checksum"| FW
    CTL --> SHM
    SM --> SHM
    AI --> SHM
    SHM --> TEL
    TEL -- "UDP 5005: state" --> DASH
    DASH -- "UDP 5006: demo commands" --> TEL
```

| Process | Priority | What it does |
|---|---|---|
| `safetymon` | 70 | Starts the controller and watches it: heartbeat watchdog, missed-deadline window, crash detection, restart. Holds and releases the arm. |
| `armctl` | 60 | The control loop. A timer pulse wakes it every period; it exchanges with the driver, applies motion scaling, the tremor filter, the no-go zone and inverse kinematics, then sends a heartbeat. |
| `devarm` | its client's | Resource manager for `/dev/surgarm`. Owns the arm: a simulator, or the ESP32-S3 board on a serial port (its reader thread runs at 55). Keeps the hold reasons. |
| `telemetry` | 15 | Sends state to the dashboard and takes the dashboard's demo commands. |
| `aiload` | 10 | A small convolutional network on synthetic frames, standing in for scene analysis. It uses whatever CPU time is left over. |
| `vcpu_spin` | 1 | Virtual machines only: keeps the virtual CPUs from idling. Not for real hardware. |

The arm board keeps its own safety rules (E-stop, link watchdog, hard limits,
slew limit) whatever the host sends. The serial protocol is in
[docs/protocol.md](docs/protocol.md).

## Where QNX is used, and why

| QNX feature | Where | Why it matters here |
|---|---|---|
| Resource manager (`resmgr_attach` family, `iofunc` layer) | `qnx/devarm` | The arm is a device, `/dev/surgarm`. Clients use `open()` and `devctl()`, and `cat /dev/surgarm` prints its state. |
| Message passing with priority inheritance | `armctl` → `devarm` | The driver's thread runs at the priority of the client it is serving, and inherits the controller's priority as soon as the controller is waiting for it. A low-priority client of the driver cannot keep the controller waiting behind unrelated work. |
| Connection close reported to the resource manager (`close_ocb`) | `qnx/devarm`, `qnx/common/lease.c` | The right to move the arm and the right to release the safety hold belong to an open connection. If the process holding one dies, the kernel closes the connection and the driver takes the right back. |
| Timer that delivers a pulse (`timer_create`, `TIMER_PRECISE`) | `qnx/armctl` | The loop sleeps in `MsgReceivePulse()` and is woken by the kernel at each period. |
| Fixed-priority preemptive scheduling (`SCHED_FIFO`, `SCHED_RR`) | all processes | Safety monitor above controller above everything else. The AI workload can use all the spare CPU time without delaying the loop. |
| Pulses, `name_attach()`, `TimerTimeout()` | `armctl` → `safetymon` | A heartbeat is a non-blocking pulse. The monitor waits for it with a kernel timeout, which is the hang watchdog. |
| `_PULSE_CODE_DISCONNECT` | `qnx/safetymon` | The kernel tells the monitor when the controller's connection is gone, so a crash is noticed without polling. |
| Separate processes, `posix_spawn()` | `safetymon` → `armctl` | A controller crash cannot damage the monitor or the driver. The monitor starts a fresh controller. |
| slogger2 (`slog2_register`, `slog2c`) | `qnx/common/log.c` | Every process logs its events to the system log; `slog2info` shows them from all processes in time order. |
| Kernel event trace (`trace_logf`, `tracelogger`) | `qnx/common/log.c`, `host/scripts/trace.sh` | SurgBot's events appear as user events inside a kernel trace, next to the scheduling events around them. |
| Thread names (`pthread_setname_np`), `pidin` | all processes | `pidin` shows each thread by name with its priority and state. |
| `secpol_resmgr_attach()`, `set_ids_from_arg()` | `qnx/devarm` | The device path can be governed by a QNX security policy, and `-U uid:gid` lets the driver give up root once it is attached. |
| Runmasks (`ThreadCtl`) | `qnx/vcpuspin` | One spinner thread per virtual CPU (virtual machines only). |
| POSIX shared memory (`shm_open`) | all processes | Statistics reach the dashboard without any message on the control path. |
| `mkqnximage` | `host/scripts/vm-create.sh` | Builds the QNX 8.0 QEMU target image. |

## Repository layout

| Path | What it is |
|---|---|
| `qnx/devarm` | Resource manager `/dev/surgarm`: simulator and serial backend |
| `qnx/armctl` | 1 kHz controller |
| `qnx/safetymon` | Safety monitor |
| `qnx/telemetry` | State to the dashboard, demo commands from it |
| `qnx/aiload` | Low-priority compute workload |
| `qnx/vcpuspin` | Keeps virtual CPUs awake (VM targets only) |
| `qnx/common` | Shared header, kinematics, logging, shared memory, the connection lease |
| `qnx/tests` | Unit tests for kinematics, the serial protocol and the lease |
| `qnx/scripts` | Start, stop, status and trace scripts that run on the target |
| `firmware/surgbot_arm` | ESP32-S3 firmware and `sbproto.h`, the protocol shared with `devarm` |
| `firmware/test` | `fw_sim`: the real firmware on a simulated board |
| `host/scripts` | Network, VM, deploy and trace scripts (WSL/Linux) |
| `host/dashboard` | Web dashboard (Python standard library and one HTML page) |
| `host/tools` | `armlink.py`: talk to the arm board from a laptop |
| `host/tests` | Whole-chain test against the simulated board |
| `docs` | Serial protocol, wiring diagram, codelab draft |

## Build and run

### What you need

- **QNX SDP 8.0**, installed with QNX Software Center on Linux or in WSL2
  (Ubuntu). The scripts expect it in `~/qnx800`; set `QNX_SDP` if it is
  somewhere else. The SDP is not part of this repository.
- On the same Linux/WSL machine: `qemu-system-x86_64` with KVM, `dnsmasq`,
  `make`, `ssh`, Python 3.
- For the tests without hardware: `g++`.
- For the real arm only: `arduino-cli` with the `esp32:esp32` core, Python 3
  with `pyserial`.

### 1. Simulator (no hardware)

Run these from the repository root, in WSL or Linux:

```sh
sudo host/scripts/net-setup.sh      # host-only network for the target (again after a WSL restart)
host/scripts/vm-create.sh           # once: build the QNX 8.0 x86_64 QEMU image with mkqnximage
host/scripts/vm-start.sh            # boot the target and wait for SSH
host/scripts/deploy.sh              # build with qcc, copy to /data/surgbot on the target, start
python3 host/dashboard/server.py    # then open http://localhost:8080
```

The target is `172.31.1.246` and the host is `172.31.1.1`. `deploy.sh` starts
`devarm` with its simulator: a simulated surgeon moves a simulated arm, and the
dashboard shows the loop, the arm and the safety state.

To build without deploying:

```sh
source ~/qnx800/qnxsdp-env.sh
make -C qnx           # qcc -Vgcc_ntox86_64, output in qnx/build/x86_64
make -C qnx check     # unit tests on the build machine, with the host compiler
```

To restart or stop the stack on the target:

```sh
ssh root@172.31.1.246 /data/surgbot/surgbot-start.sh
ssh root@172.31.1.246 /data/surgbot/surgbot-stop.sh
```

### 2. Looking at it with QNX's own tools

```sh
ssh root@172.31.1.246 cat /dev/surgarm                 # the driver's state as text
ssh root@172.31.1.246 /data/surgbot/surgbot-status.sh  # that, plus pidin and slog2info
ssh root@172.31.1.246 'slog2info -b safetymon,devarm'  # events from the system log
host/scripts/trace.sh 5                                # kernel event trace, 5 seconds
```

`trace.sh` leaves `trace/surgbot.kev`, which opens in the Momentics System
Profiler, and `trace/surgbot.txt`, the same trace as text. Press a fault button
on the dashboard while it captures.

### 3. Tests without hardware

```sh
make -C qnx check                                              # kinematics, protocol, lease
g++ -std=gnu++17 -o fw_sim firmware/test/fw_sim.cpp && ./fw_sim   # the firmware's safety rules
```

The whole chain (simulated board, QEMU serial port, `devarm`, `armctl`,
`safetymon`) is tested by `host/tests/serial_e2e.py`; the steps are at the top
of that file.

### 4. The real arm

**Wiring.** Diagram: [docs/wiring.svg](docs/wiring.svg).

| Signal | ESP32-S3 pin |
|---|---|
| Base servo | GPIO 42 |
| Shoulder servo | GPIO 41 |
| Elbow servo | GPIO 47 |
| Gripper servo | GPIO 21 |
| E-stop, normally-closed switch to GND | GPIO 40 |

The board treats an open E-stop circuit as "stop", so with no switch wired the
arm stays latched. Keep your hands off the joysticks while the board starts: it
reads their centre position then.

**Flash the firmware.** Connect the board by its native USB port.

```sh
arduino-cli core install esp32:esp32
arduino-cli compile --upload -p COM6 \
    --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M firmware/surgbot_arm
```

Use your own port in place of `COM6`; `python host/tools/armlink.py ports` lists
them. Checking the board on its own (joystick directions, joint limits, follow
mode) is described in [docs/protocol.md](docs/protocol.md).

**Connect the board to the target.** The board appears on the target's second
serial port, `/dev/ser2`. `ARM_SERIAL` tells `vm-start.sh` what to put there:

- Linux, or WSL with the board passed in by `usbipd`:

  ```sh
  ARM_SERIAL=/dev/ttyACM0 host/scripts/vm-start.sh
  ```

- Windows, with the board on a COM port: a small serial bridge,
  `host/tools/com_bridge.py`, joins the COM port to a TCP port that QEMU
  listens on. The bridge is being written on another branch.

  ```sh
  ARM_SERIAL=tcp:127.0.0.1:7000,server,nowait host/scripts/vm-start.sh   # in WSL
  python host/tools/com_bridge.py COM6                                   # in Windows
  ```

**Run.**

```sh
host/scripts/deploy.sh
ssh root@172.31.1.246 'DEVARM_ARGS="-s /dev/ser2" /data/surgbot/surgbot-start.sh'
```

> **TODO: final `DEVARM_ARGS`.** Calibration of the real arm is not finished.
> `-s /dev/ser2` alone uses the default joint directions, offsets and gripper
> angles, which are not yet checked against this arm. The final line will look
> like `DEVARM_ARGS="-s /dev/ser2 -i <mask> -o <base,shoulder,elbow> -g <open,closed> -J <mask>"`;
> the options are explained in [docs/protocol.md](docs/protocol.md). Until
> those values are here, run the real arm only with a hand on the E-stop.

## Safety behaviours, and how to trigger each

The arm moves only when no hold reason is set. `cat /dev/surgarm` and the
dashboard show the reasons that are set.

### On the QNX side

| Behaviour | What happens | How to trigger it |
|---|---|---|
| Hold at start | `devarm` starts with the safety hold set. The monitor releases it only after a run of on-time heartbeats from the controller. | Start the stack and watch the state change from holding to running. |
| Controller crash | The kernel tells `safetymon` that the controller's connection is gone. It holds the arm, starts a new controller, and releases the hold when that one is healthy. | Dashboard: **Kill controller**. |
| Controller hang | No heartbeat arrives inside the watchdog window. `safetymon` holds the arm and releases it when the heartbeats are healthy again. | Dashboard: **Hang 300 ms**. |
| Missed deadlines | The controller still runs but too many of its recent periods were missed. `safetymon` holds the arm. | Dashboard: set **Controller priority** to **Unsafe (= AI)** and **AI workload** to **8 threads**. Back on **Protected (60)**, the same workload does not disturb the loop. |
| Safety monitor gone | The release of the safety hold is tied to the monitor's connection to `/dev/surgarm`. When that connection closes, `devarm` sets the hold again. The controller, left without a monitor, exits. | On the target: `slay safetymon`, then `cat /dev/surgarm`. Restart with `surgbot-start.sh`. |
| Controller's connection gone | `devarm` freezes the joint command where the arm is. | Part of **Kill controller**; visible in `slog2info -b devarm`. |
| One controller only | While one process is exchanging joint commands, `devarm` refuses a second one. | `make -C qnx check` runs the rule's unit test (`qnx/tests/lease_test.c`). |
| Controller cannot reach the driver | A controller whose exchange fails sends no heartbeat for that cycle, and exits if it keeps failing. With the real arm, the board's own link watchdog freezes the servos. | On the target: `slay devarm`. Nothing restarts the driver, so start the stack again afterwards. |
| E-stop from the dashboard | `devarm` sets the E-stop hold until it is released. | Dashboard: **E-STOP**, then **Resume**. |
| No-go zone | The commanded tip position is kept outside a sphere around a critical structure. The dashboard draws the sphere and counts the times it was touched. | Steer the tip towards the sphere, or move the sphere with `ARMCTL_ARGS="-z x,y,z,r"` (mm) when starting the stack. |
| Tremor filter and motion scaling | The surgeon's hand motion is low-pass filtered and scaled down before it reaches the arm. | Dashboard: **Tremor filter** on/off and the **Motion scale** slider. With the real arm, `-T mm` in `DEVARM_ARGS` adds a synthetic tremor to show the filter. |
| Clutch | While the clutch is held, the hand can be repositioned without moving the arm. | Real arm: hold joystick A's button. |

### On the arm board

These hold whatever the QNX side does, and are described in
[docs/protocol.md](docs/protocol.md).

| Behaviour | What happens | How to trigger it |
|---|---|---|
| E-stop switch | The servos freeze on the board and the stop latches. QNX shows the E-stop hold. | Press the switch, or disconnect one of its wires. To resume: close the switch, then press joystick B's button. |
| Link watchdog on the board | With no valid command line from QNX, the board freezes the servos. | Stop the stack (`surgbot-stop.sh`) or unplug the USB cable. |
| Link hold on QNX | With no status line from the board, `devarm` sets the link hold. | Unplug the USB cable, or stop the serial bridge. |
| Hard limits and slew limit | Every target is clamped to the servo's limits, and a servo's commanded angle changes by a bounded step per tick. | `./fw_sim` checks both. |
| Corrupted line | A line with a bad checksum is dropped and counted; it never moves a servo. | `./fw_sim` and `make -C qnx check`. |

All of the above can be exercised with no arm: the board-side rows with
`fw_sim --pty` in place of the board ([docs/protocol.md](docs/protocol.md)),
the rest with the simulator.

## Limitations

- This is a hackathon demonstrator. It has had no hazard analysis and follows no
  medical or functional-safety process.
- The target is a virtual machine on a laptop, so the loop's timing depends on
  the host as well as on QNX. `vcpu_spin` exists only because of that.
- The servos have no position feedback. The "measured" joint angles are the
  angles the board is driving the servos to.
- Calibration of the real arm is not finished (see the TODO above).
- The Windows serial bridge is on another branch.
- The Makefile can also build for `aarch64le`, but only the x86_64 QEMU target
  is used here.
- By default every process runs as root, and the target image has no security
  policy. `devarm -U uid:gid` is there but optional.
- Dashboard commands are plain UDP on a host-only network, with no
  authentication. They include fault injection and exist for the demonstration.
- Nothing restarts `safetymon` or `devarm`. If the monitor dies the arm stays
  held until the stack is started again. A monitor that is alive but stuck is
  not detected.
- `devarm` has one thread, so reading its state as text delays a controller
  exchange that arrives at the same moment.

## Codelab

[docs/codelab](docs/codelab) holds a draft codelab on the idea behind the
driver's connection lease: a QNX resource manager that holds a machine when the
program controlling it dies.

## License

MIT, see [LICENSE](LICENSE).
