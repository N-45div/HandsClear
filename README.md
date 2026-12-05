# SurgBot

A teleoperated surgical instrument arm whose control software runs on **QNX 8.0**.
The surgeon's joystick drives a small servo arm through a 1 kHz real-time control
loop with tremor filtering, motion scaling and a no-go zone, while an independent
safety monitor freezes the arm if the controller crashes, hangs or stops meeting
its deadlines.

> **Demonstrator only, not a medical device.**

Work in progress for the QNX Global Hackathon (Robotics & Medical). Full build
instructions, architecture notes and a codelab are coming.

## Layout

| Path | What it is |
|---|---|
| `qnx/devarm` | Resource manager `/dev/surgarm`: owns the arm (simulated now, ESP32 over serial next) |
| `qnx/armctl` | 1 kHz controller: tremor filter, motion scaling, no-go zone, inverse kinematics |
| `qnx/safetymon` | Safety monitor: heartbeat watchdog, deadline-miss monitor, crash detection, auto-restart |
| `qnx/telemetry` | Streams state to the dashboard, accepts demo commands |
| `qnx/aiload` | Low-priority "AI" vision workload, to show it cannot disturb the loop |
| `qnx/vcpuspin` | Keeps virtual CPUs awake on VM targets (not for real hardware) |
| `host/scripts` | Network, VM and deploy scripts for the QEMU target (WSL/Linux) |
| `host/dashboard` | Live web dashboard (Python standard library + one HTML page) |

## Quick start (QNX SDP 8.0, x86_64 QEMU target, qcc / GCC 12)

```sh
sudo host/scripts/net-setup.sh      # bridge + DHCP for the target
host/scripts/vm-create.sh           # once: build the QNX 8.0 QEMU image
host/scripts/vm-start.sh            # boot it
host/scripts/deploy.sh              # build with qcc, copy, start on target
python3 host/dashboard/server.py    # open http://localhost:8080
```

The QNX SDP is not included; install it from the QNX Software Center.

## License

MIT, see [LICENSE](LICENSE).
