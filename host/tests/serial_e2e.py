"""Check the serial stack against the running fw_sim --pty board from WSL.

    host/scripts/deploy.sh
    ssh root@172.31.1.246 'DEVARM_ARGS="-s /dev/ser2 -i 2 -o 0,45,-142 -g 70,105" /data/surgbot/surgbot-start.sh'
    python3 host/tests/serial_e2e.py

Requires UDP 5005 and exclusive use of the fake inputs. Only the target
controller is faulted. The firmware keeps running throughout.
"""
import json
from pathlib import Path
import socket
import time

TARGET = "172.31.1.246"
JOY = Path("/tmp/fw_sim_joy")
SWITCH = Path("/tmp/fw_sim_estop")
ESTOP, SAFETY, LINK, REARM = 1, 2, 4, 8
rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
rx.bind(("172.31.1.1", 5005))
rx.settimeout(3)


def command(word):
    rx.sendto(word.encode("ascii"), (TARGET, 5006))


def joy(ax=0, ay=0, bx=0, by=0, a=0, b=0):
    JOY.write_text(f"{ax} {ay} {bx} {by} {a} {b}\n")


def check(ok, what):
    if not ok:
        raise RuntimeError(what)
    print("ok    " + what, flush=True)


def receive():
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        data, peer = rx.recvfrom(65535)
        if peer[0] != TARGET:
            continue
        c = json.loads(data)["ctl"]
        if not c.get("driver") or c["backend"] != 1:
            raise RuntimeError("serial driver unavailable")
        return c
    raise TimeoutError("no telemetry from target")


def until(condition, what, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        c = receive()
        if condition(c):
            print("ok    " + what, flush=True)
            return c
    raise RuntimeError(f"{what} (last hold {c['hold']}, controller {c['pid']})")


def watch(duration, mask, pose=None):
    """Check every sample, including the grip, while the hold is in force."""
    end = time.monotonic() + duration
    while True:
        c = receive()
        if c["hold"] != mask:
            raise RuntimeError(f"expected hold {mask}, got {c['hold']}")
        if pose and (pose["qm"] != c["qm"] or pose["grip"] != c["grip"]):
            raise RuntimeError("pose changed while held")
        if time.monotonic() >= end:
            return c


def rearm(tilt=0):
    joy()
    still = watch(0.55, REARM)
    joy(b=1, bx=tilt)
    until(lambda c: c["hold"] == 0, "neutral then fresh B re-arms")
    watch(0.12, 0, still)
    joy()
    return watch(0.15, 0, still)


def run():
    joy()
    until(lambda c: c["hold"] == REARM and c["pid"], "serial starts held for a human")
    command("rearm")
    watch(0.3, REARM)
    c = rearm(200)

    # Move towards the middle of the workspace on repeated runs.
    direction = 1 if c["tipm"][0] < 130 else -1
    joy(ay=500 * direction)
    watch(0.9, 0)
    joy()
    moved = watch(0.4, 0)
    check((moved["tipm"][0] - c["tipm"][0]) * direction > 8, "A moves the tip along X")
    direction = 1 if moved["tipm"][2] < 170 else -1
    joy(by=700 * direction)
    watch(0.6, 0)
    joy()
    c = watch(0.4, 0)
    check((c["tipm"][2] - moved["tipm"][2]) * direction > 5, "B moves the tip along Z")
    joy(a=1)
    watch(0.12, 0)
    joy(ay=-1000, a=1)
    watch(0.6, 0, c)
    joy(a=1)
    watch(0.12, 0)
    joy()
    watch(0.2, 0, c)
    print("ok    clutch holds the pose")

    # A press that spans a controller crash cannot release the replacement.
    joy(b=1)
    watch(0.2, 0)
    command("crash")
    until(lambda f: f["hold"] & REARM, "controller fault latches REARM")
    frozen = until(lambda f: f["pid"] not in (0, c["pid"]) and f["hold"] == REARM,
                   "new controller exchanges while held")
    watch(0.6, REARM, frozen)
    print("ok    B held since before the fault is refused")
    joy(ay=600, bx=-700)
    watch(0.5, REARM, frozen)
    joy(ay=600, b=1)
    watch(0.25, REARM, frozen)
    print("ok    deflected press refused and no grip drift")
    rearm()

    # The board watchdog can be exercised without signalling the WSL process.
    # The driver sends an immediate H, then periodic traffic stops with armctl.
    command("hang 2000")
    until(lambda f: f["hold"] & LINK and f["hold"] & REARM, "board link watchdog seen by QNX")
    until(lambda f: f["hold"] == REARM and f["pid"] not in (0, frozen["pid"]),
          "link and controller restored, still held")
    rearm()

    SWITCH.touch(exist_ok=False)
    try:
        frozen = until(lambda f: f["hold"] == ESTOP | REARM, "switch latches E-stop and REARM")
        joy(ay=1000, bx=900, b=1)
        watch(0.45, ESTOP | REARM, frozen)
    finally:
        SWITCH.unlink()
    command("resume")
    watch(0.45, ESTOP | REARM, frozen)
    print("ok    held B and remote resume cannot reset the board")
    joy()
    watch(0.2, ESTOP | REARM, frozen)
    joy(b=1)
    until(lambda f: f["hold"] == REARM, "first press resets the board only")
    watch(0.5, REARM, frozen)
    rearm()

    command("estop")
    frozen = until(lambda f: f["hold"] == ESTOP | REARM, "software E-stop on serial")
    command("resume")
    watch(0.25, ESTOP | REARM, frozen)
    joy(b=1)
    until(lambda f: f["hold"] == REARM, "fresh B clears software E-stop only")
    rearm()


if __name__ == "__main__":
    try:
        run()
    except (RuntimeError, OSError) as error:
        raise SystemExit(f"SERIAL E2E FAILED: {error}") from error
    finally:
        joy()
        rx.close()
    print("SERIAL E2E passed")
