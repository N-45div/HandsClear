"""Check the serial stack, with the work cycle, against the running fw_sim --pty board.

Run it from WSL, where fw_sim --pty and the QNX VM are reachable:

    host/scripts/deploy.sh
    scp qnx/scripts/arm.conf root@172.31.1.246:/data/surgbot/arm.conf
    python3 host/tests/serial_e2e.py

The test starts the stack itself (own roster file, the numbers in arm.conf, a
faster cycle). It needs UDP 5105 and 5106 (the dashboard keeps 5005), ssh to the VM, and the fake inputs
/tmp/fw_sim_joy, /tmp/fw_sim_estop, /tmp/fw_sim_disconnect and /tmp/fw_sim_reset
of fw_sim. Every sample is checked: the gripper may only open down at a
placement, and a held arm may not move at all.
"""
import json
from pathlib import Path
import socket
import subprocess
import time

TARGET = "172.31.1.246"
JOY = Path("/tmp/fw_sim_joy")
SWITCH = Path("/tmp/fw_sim_estop")
CUT = Path("/tmp/fw_sim_disconnect")
BOOT = Path("/tmp/fw_sim_reset")
ESTOP, SAFETY, LINK, REARM, PEOPLE, CAMERA = 1, 2, 4, 8, 16, 32
CELL = PEOPLE | CAMERA
LOW = 40            # the pick height of the cycle, as in arm.conf
PORT = 5105         # own telemetry port: the dashboard keeps 5005
START = ("cd /data/surgbot && rm -f roster.e2e && CELL_ARGS='-N -f /data/surgbot/roster.e2e' "
         "SAFETY_ARGS='-w 40000 -m 64' DEVARM_ARGS='-s /dev/ser2' TELEMETRY_ARGS='-P 5105 -L 5106' "
         "ARMCTL_ARGS='-C 130,-50,130,50,40,90 -V 60' ./surgbot-start.sh")
rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
rx.bind(("172.31.1.1", PORT))
rx.settimeout(3)
last_grip = None


def vm(script, timeout=40):
    r = subprocess.run(["ssh", "-n", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5",
                        f"root@{TARGET}", script], capture_output=True, text=True, timeout=timeout)
    return r.returncode, r.stdout + r.stderr


def command(word):
    rx.sendto(word.encode("ascii"), (TARGET, PORT + 1))


def joy(ax=0, ay=0, bx=0, by=0, a=0, b=0):
    JOY.write_text(f"{ax} {ay} {bx} {by} {a} {b}\n")


def check(ok, what):
    if not ok:
        raise RuntimeError(what)
    print("ok    " + what, flush=True)


def receive():
    global last_grip
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        data, peer = rx.recvfrom(65535)
        rx.setblocking(False)
        try:
            while True:         # samples that queued up while the test slept are stale
                data, peer = rx.recvfrom(65535)
        except BlockingIOError:
            pass
        rx.settimeout(3)
        if peer[0] != TARGET:
            continue
        c = json.loads(data)["ctl"]
        if not c.get("driver") or c["backend"] != 1:
            raise RuntimeError("serial driver unavailable")
        # The gripper opens only low over the table, at a placement.
        if last_grip is not None and c["grip"] < last_grip - 1e-4 and c["tipm"][2] > LOW + 6:
            raise RuntimeError(f"gripper opened at height {c['tipm'][2]:.0f} mm")
        last_grip = c["grip"]
        return c
    raise TimeoutError("no telemetry from target")


def until(condition, what, timeout=5):
    deadline = time.monotonic() + timeout
    c = None
    while time.monotonic() < deadline:
        c = receive()
        if condition(c):
            print("ok    " + what, flush=True)
            return c
    raise RuntimeError(f"{what} (last hold {c and c['hold']}, controller {c and c['pid']})")


def watch(duration, mask, pose=None):
    """Check every sample: exactly this hold, and no change of pose or grip."""
    end = time.monotonic() + duration
    while True:
        c = receive()
        if c["hold"] != mask:
            raise RuntimeError(f"expected hold {mask}, got {c['hold']}")
        if pose and (pose["qm"] != c["qm"] or pose["grip"] != c["grip"]):
            raise RuntimeError("pose changed while held")
        if time.monotonic() >= end:
            return c


def stop_at(mask, what):
    """A stop is in force: from its first sample on, nothing may move."""
    c = until(lambda f: f["hold"] & mask == mask and f["hold"] != 0, what)
    return watch(0.6, c["hold"], c)


def press(mask, pose, refused=True):
    """B is pressed while something still holds the arm: refused, shown, still."""
    before = receive()["start"][1]
    joy(b=1)
    c = until(lambda f: f["start"][1] > before, "the press is counted as refused")
    check(c["start"][2] & mask == mask, "and shown as refused because of the cause")
    watch(0.4, pose["hold"], pose)
    joy()
    watch(0.3, pose["hold"], pose)


def goes_on(ref):
    """After a fresh B: the cycle continues from where it stood, without a jump."""
    c = until(lambda f: f["hold"] == 0, "fresh B starts it")
    dist = sum((a - b) ** 2 for a, b in zip(c["tipm"], ref["tipm"])) ** 0.5
    check(dist < 3, f"from the same place ({dist:.1f} mm)")
    carrying = ref["grip"] > 0.5
    if carrying:
        until(lambda f: f["hold"] == 0 and f["grip"] < 0.05 and f["tipm"][2] < LOW + 6,
              "the block is put down, then the gripper opens", 90)
    else:
        until(lambda f: f["hold"] == 0 and f["grip"] > 0.99, "the next block is picked", 90)
    return receive()


def carrying():
    """Wait for a moment with a block in the gripper, high above the table."""
    return until(lambda f: f["hold"] == 0 and f["grip"] > 0.99 and f["tipm"][2] > LOW + 20,
                 "a block is carried", 90)


def reset_board(still):
    """After the switch or a board reset: the first B reaches the board only."""
    joy()
    watch(0.4, still["hold"], still)
    joy(b=1)
    c = until(lambda f: f["hold"] == REARM, "first press resets the board only")
    watch(0.5, REARM, still)
    joy()
    watch(0.8, REARM, still)       # neutral for a while, as a fresh press needs
    return c



def run():
    joy()
    check(vm("ls /data/surgbot/arm.conf")[0] == 0, "arm.conf is on the target")
    check(vm("/data/surgbot/bin/armctl -K -C 900,0,130,50,40,90")[0] != 0,
          "a point out of reach is refused before anything starts")
    rc, out = vm(START)
    check(rc == 0, "the stack starts with the numbers of arm.conf: " + out[-80:].replace("\n", " "))
    time.sleep(2)
    vm("echo override unknown >/dev/cell")     # nobody is in the cell: the keeper starts with "unknown"
    c = until(lambda f: f["hold"] in (REARM, ESTOP | REARM) and f["pid"], "serial starts held for a human", 15)
    if c["hold"] & ESTOP:         # a board left latched by an earlier run
        reset_board(c)
        c = until(lambda f: f["hold"] == REARM, "board reset by hand")
    time.sleep(1)
    c = watch(0.5, REARM, c)
    command("rearm")
    watch(0.3, REARM, c)
    check(True, "the remote rearm command does not start it")
    joy(b=1)
    c = until(lambda f: f["hold"] == 0, "B on the board starts the cycle")
    joy()

    # A person signs in while a block is carried.
    carrying()
    command("in maya 2468")
    c = until(lambda f: f["hold"] & PEOPLE, "sign-in holds the arm for people")
    c = watch(0.6, PEOPLE | REARM, c)
    press(PEOPLE, c)
    command("out maya 2468")
    c = until(lambda f: f["hold"] == REARM, "sign-out: no longer people, still held")
    c = watch(0.8, REARM, c)
    ref = c
    joy(b=1)
    c = goes_on(ref)
    joy()

    # The stop switch, with a block carried.
    carrying()
    SWITCH.touch(exist_ok=False)
    try:
        still = stop_at(ESTOP, "stop switch latches ESTOP and REARM")
        joy(b=1, ay=1000, bx=900)
        watch(0.45, ESTOP | REARM, still)
    finally:
        SWITCH.unlink()
    command("resume")
    watch(0.45, ESTOP | REARM, still)
    check(True, "held B and remote resume cannot reset the board")
    joy()
    reset_board(still)
    joy(b=1)
    goes_on(still)
    joy()

    # The link to the board is cut, with a block carried.
    carrying()
    CUT.touch(exist_ok=False)
    try:
        still = stop_at(LINK, "link loss holds the arm")
    finally:
        CUT.unlink()
    still = until(lambda f: f["hold"] == REARM, "link back: still held")
    still = watch(0.8, REARM, still)
    joy(b=1)
    goes_on(still)
    joy()

    # The board reboots with a block in the gripper: it keeps the grip, and
    # like after the stop switch only a fresh B releases it.
    carrying()
    BOOT.touch(exist_ok=False)
    try:
        until(lambda f: f["hold"] & REARM, "board reboot holds the arm")
        time.sleep(0.5)
    finally:
        BOOT.unlink()
    still = until(lambda f: f["hold"] == ESTOP | REARM and f["grip"] > 0.99, "board back, the grip kept")
    still = watch(0.8, ESTOP | REARM, still)
    reset_board(still)
    joy(b=1)
    goes_on(still)
    joy()

    # The controller dies. A B held since before cannot release the new one.
    carrying()
    joy(b=1)
    watch(0.2, 0)
    command("crash")
    until(lambda f: f["hold"] & REARM, "controller fault latches REARM")
    still = until(lambda f: f["hold"] == REARM and f["pid"], "new controller, still held")
    watch(0.6, REARM, still)
    check(True, "B held since before the fault is refused")
    joy()
    watch(0.3, REARM, still)
    joy(b=1)
    goes_on(still)
    joy()

    # The cell keeper dies.
    carrying()
    vm("slay -Q -f -s SIGKILL cell")
    c = until(lambda f: f["hold"] & CELL and f["hold"] & REARM, "keeper gone: the arm holds")
    still = watch(0.8, c["hold"], c)
    press(CELL & still["hold"], still)
    vm("cd /data/surgbot; nohup bin/cell -N -f /data/surgbot/roster.e2e </dev/null >>log/e2e.log 2>&1 &")
    still = until(lambda f: f["hold"] == REARM, "keeper back: still held")
    still = watch(0.8, REARM, still)
    joy(b=1)
    goes_on(still)
    joy()
    print("e2e done")


if __name__ == "__main__":
    try:
        run()
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as error:
        raise SystemExit(f"SERIAL E2E FAILED: {error}") from error
    finally:
        joy()
        for f in (SWITCH, CUT, BOOT):
            f.unlink(missing_ok=True)
        rx.close()
    print("SERIAL E2E passed")
