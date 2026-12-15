# Hands Clear

**A restart lock for a small robot arm, on QNX 8.0. It remembers who signed in. It never remembers permission to move.**

![The cell screen: start was pressed and refused, because Maya's tag still hangs over the start button](docs/start-refused.png)

Maya signs in on her phone and goes to the arm. The arm stops, and her tag hangs
over the start button. Somebody presses start: refused. The controller crashes
and the whole QNX machine goes down: when it is back, the tag still hangs there,
and start is refused again. Only Maya's own code takes it off. Then the arm
still waits until a person presses start.

> **Demonstrator only.** Not safety-rated, and not a replacement for lockout and
> tagout. The list says who signed in, not who is really inside, and the camera
> can miss a hand.

## The problem

Robots are stopped all the time, to clean a sensor or clear a jam. The dangerous
minute comes after that, when somebody at the panel decides whether to press
reset.

In [an accident recorded by OSHA in December 2024](https://www.osha.gov/ords/imis/establishment.inspection_detail?id=1790802.015)
the robot had stopped when the operator went in. Then "a coworker reset the
machine from the control panel, unaware that Employee #1 was still inside". A
[study of robot-related deaths in the United States](https://stacks.cdc.gov/view/cdc/230667)
found 41 between 1992 and 2017. Most were people struck by a robot moving under
its own power, many of them during maintenance.

Products against this exist: personal keys, sign-in systems, radar. They belong
to their maker's controller. Hands Clear is an open version of the idea that a
robot integrator can read, run on a laptop and try to break: every fault in this
page has a test.

## What it takes to start the arm

| | Who decides | What it can do |
|---|---|---|
| **The list** | Each worker, with a phone and their own code | Any name holds the arm. The list is on disk, in two copies, before the phone says "signed in". |
| **The camera AI** | A hand detector | It can only say no. A hand, a covered camera, a frozen picture or silence holds the arm. A hand in view for about a quarter of a second, with nobody signed in, puts "unknown" on the list, and that stays when the hand is gone. A glimpse does not. |
| **The start button** | A person | Needed after every stop, whatever the reason was. |

The arm needs all three. None of them can start it alone. When the system
does not know, the cell counts as occupied: a missing or damaged list, a crashed
program and a lost connection all hold the arm.

An "unknown" comes off only at the controller itself, after somebody went and
looked. No phone and no screen can do it.

Each press of START carries a number that works once, for the state the arm is in
at that moment, so a late or repeated press is refused. Each sign-in is a visit
with its own ID, and a sign-out ends only that visit. If the two copies of the list
ever differ, everybody on either one counts as inside.

**The job does not matter to the lock.** It sits in the arm's driver, underneath
the program that decides the movements. Here that program moves blocks from one
place to another. Give this arm another job and the lock stays as it is: the job
has no way to open it.

## Try it

You need QNX SDP 8.0 and a Linux machine or WSL2 with QEMU. No hardware: the arm
is simulated. What to install first (QEMU, Python 3 and the rest) is in
[docs/build.md](docs/build.md#what-you-need).

```sh
sudo host/scripts/net-setup.sh      # network for the target (again after a WSL restart)
host/scripts/vm-create.sh           # once: build the QNX 8.0 image
host/scripts/vm-start.sh            # boot it
host/scripts/deploy.sh              # build, copy, start
python3 host/dashboard/server.py    # the cell screen: http://localhost:8080
```

1. **First start.** A red tag hangs there: there is no record yet of who is
   inside, so somebody has to look. At the controller:
   `ssh -t root@172.31.1.246 /data/surgbot/supervisor`
2. **Press START.** The arm works.
3. **Sign in** at <http://localhost:8091>. The arm stops and the tag drops.
4. **Press START.** Refused.
5. **Break it:** `ssh root@172.31.1.246 'slay -s KILL cell; sleep 2; /data/surgbot/surgbot-start.sh'`.
   The tag is still there.
6. **Sign out**, then press START.

The camera AI, the secure image, the real arm and all tests are in
[docs/build.md](docs/build.md). The timing and fault-injection dashboard is at
<http://localhost:8080/engineering>, AI-agent job pre-flight and live containment
verification is in [host/tools/verify_job.py](host/tools/verify_job.py) (with sample
jobs in [examples/jobs](examples/jobs)), and a standalone QNX resource-manager
codelab extracted from this lock is in [docs/codelab](docs/codelab/README.md).

| | |
|---|---|
| Hackathon category | Low-level Software (QNX Global Hackathon) |
| Operating system | QNX OS 8.0 (QNX SDP 8.0) |
| Target | x86_64 virtual machine on QEMU, built with `mkqnximage` |
| Toolchain | `qcc` from SDP 8.0 (GCC 12), `-Vgcc_ntox86_64` |
| Arm, optional | ESP32-S3 board, 4 hobby servos, 2 joysticks, emergency stop switch |

## How it works

![Hands Clear QNX 8.0 Authority and Isolation Architecture](docs/images/hands_clear_architecture.png)

```mermaid
flowchart LR
    PHONE["phones<br/>sign in, sign out"]
    EYE["camera AI<br/>on the laptop"]
    SCREEN["cell screen"]

    subgraph QNX["QNX 8.0"]
        TEL["telemetry"]
        VIS["vision"]
        CELL["cell<br/>/dev/cell: the list"]
        DEV["devarm<br/>/dev/surgarm: the lock"]
        CTL["armctl<br/>the job, 1 kHz"]
        SAFE["safetymon"]
        DISK[("record")]
        DIA["diary<br/>/dev/history: what happened"]
        DISK2[("history")]
    end
    ARM["arm board<br/>start button, stop switch"]

    PHONE --> TEL -- "name and code" --> CELL
    EYE --> VIS -- "hand, blind, clear" --> CELL
    CELL <--> DISK
    CELL -- "who holds the arm,<br/>good for a moment only" --> DEV
    CTL -- "where to move" --> DEV
    SAFE -- "watches, restarts" --> CTL
    SAFE -- "hold, release" --> DEV
    DEV <--> ARM
    DEV --> TEL --> SCREEN
    DEV -. "last events, read only" .-> DIA
    CELL -. "last events, read only" .-> DIA
    DIA <--> DISK2
    DIA -.-> TEL
```

**The diary** remembers what the arm did and what stopped it, over a crash and a
reboot: starts accepted and refused, holds, sign-ins, sign-outs. The driver and the
list each keep their last events in a ring in memory. The `diary` program copies them
out with a read-only question, writes the last 50 into two files in turn, and shows
them as text on `cat /dev/history`. The screen shows the newest in "What happened".
Memory explains, it never permits: nothing that decides about the arm reads it, and if
the diary stops, the arm does not notice.

The driver keeps a set of reasons to hold the arm: people, camera, stop, link,
safety. The arm moves only when the set is empty, and every reason also leaves
one more behind, "wait for start", that only a person can clear.

## Why QNX

| QNX feature | What it does here |
|---|---|
| **Resource managers** | The arm and the list are devices. `cat /dev/cell` shows who is signed in, `cat /dev/surgarm` why the arm is held. |
| **Connections that end with their program** | The kernel tells the driver when a program dies. The right to move the arm and the word "the cell is clear" belong to an open connection, so a crash takes them back. Nobody has to notice. |
| **A word that runs out** | A program that hangs does not close its connection. So "clear" is good only for a moment and must be said again. Silence holds the arm. |
| **Security policy** | On the [secure image](docs/security-policy.md) each program has its own type and user, enforced by the kernel. The camera AI's type cannot open the arm, not even running as root, and its user cannot open the list. |
| **SLM** | Starts everything in order and restarts what dies. What comes back reads the list from disk and is held until a person presses start. |
| **Priorities and pulses** | The safety monitor runs above the controller, the controller above everything else, the AI's program far below. A missing heartbeat pulse is a fault. |
| **Message passing with priority inheritance** | The driver works at the priority of the program it is serving. |
| **Power-safe file system** | A sign-in counts when the new record and its name are on the disk. The old record stays whole until then. |

| Program | Priority | What it does |
|---|---|---|
| `safetymon` | 70 | Starts the controller, watches its heartbeat, holds the arm, starts a new one. |
| `armctl` | 60 | The job: the movements, 1000 times a second. |
| `cell` | 58 | The list, its record, and what the camera says. |
| `devarm` | its client's | The arm's driver and the lock. Simulated arm or real arm board. |
| `vision`, `telemetry` | 15 | Camera reports in; state out to the screens, sign-ins in. |
| `diary` | 12 | Copies the driver's and the list's last events, writes them down, shows them on `/dev/history`. |

## What was tested

- **People and camera:** `surgbot-cell-test.sh` on the target. Programs killed
  and hung, a damaged record, a disk that refuses, wrong codes, camera reports
  late and old. Contradicting and out-of-order camera reports, and a disk that fails
  at every single step of a save, are tested on the laptop (`make -C qnx check`).
- **The diary:** `surgbot-diary-test.sh` on the target, with its own files. Two
  refusals are two entries, a sign-in and a sign-out in the same breath are both
  there, the diary killed and back loses nothing and doubles nothing, a burst bigger
  than the ring says so, a damaged file falls back to the other one, and a write
  that fails shows "NOT SAVED". `pull_plug.sh` also checks that an entry the diary
  showed as saved is there after the kill.
- **Faults:** `surgbot-faults.sh`. The controller, the monitor and the driver are
  killed and stopped in turn. The arm is held each time and needs a start.
- **The plug:** `host/tests/pull_plug.sh` kills the virtual machine, without a
  shutdown, right after a sign-in. Three times, and the names were there each
  time. The laptop stayed on, so this is not a test of a disk that loses power.
- **Who may do what:** `surgbot-check.sh` on the secure image tries accesses that
  must be refused, and ones that must work.

## Limits

- A person who does not sign in and is not seen by the camera is not on the list.
- The camera AI is an off-the-shelf hand model on the laptop. It can miss a hand,
  above all in a glove or behind something. A wrong "clear" leaves the cell as it
  would be with no camera at all.
- The camera program cannot tell how old a picture is. A camera driver that hands
  out old pictures at normal speed is not noticed. A camera AI that sends nonsense
  can make the list miss a hand, but it can do no more than one that says "clear"
  all the time.
- Losing the cell screen or the network does not stop a running arm. The phones
  then say that the cell does not answer, and a sign-in does not go through.
- The stop holds the motors where they are. It does not cut their power.
- The arm has no position sensors. The controller knows only what it told the
  servos. A servo that stalls or slips is not noticed.
- Codes travel over the local network in plain text. Whoever has root on the
  controller can clear the list. On the secure image the camera AI's user cannot
  open the list, and its type cannot open the arm (see the
  [security page](docs/security-policy.md)).
- The lock was built for this one arm. Another arm needs its own driver.
- QNX has a certified sibling, QNX OS for Safety. This does not run on it.

Some programs and folders are still called `surgbot`, after the project this grew
out of.

## License

MIT, see [LICENSE](LICENSE). The hand detector is under Apache 2.0, see
[host/vision/MODEL.md](host/vision/MODEL.md).
