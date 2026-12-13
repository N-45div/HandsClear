"""Check the serial stack, with the work cycle, against the running fw_sim --pty board.

Run it from WSL, where fw_sim --pty and the QNX VM are reachable:

    export QNX_IP=172.31.1.3                 # the test machine
    host/scripts/deploy.sh
    scp qnx/scripts/arm.conf root@$QNX_IP:/data/surgbot/arm.conf
    python3 host/tests/serial_e2e.py

The test starts the stack itself (own roster file, the numbers in arm.conf, a
faster cycle). It needs UDP 5115 and 5116 (E2E_PORT) (the dashboard keeps 5005), ssh to the VM
(QNX_IP, default 172.31.1.246), and the fake inputs /tmp/fw_sim_joy,
/tmp/fw_sim_estop, /tmp/fw_sim_disconnect and /tmp/fw_sim_reset of a parked
`fw_sim --pty` (FW_SIM_PREFIX names its files) on the VM's second serial port. Every sample is checked: the
gripper opens only low over one of the two places and closes only low, and a
held arm may not move at all.
"""
import json
import math
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import time

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "host" / "tools"))
import armconf

TARGET = os.environ.get("QNX_IP", "172.31.1.246")
PREFIX = os.environ.get("FW_SIM_PREFIX", "/tmp/fw_sim")
JOY = Path(PREFIX + "_joy")
SWITCH = Path(PREFIX + "_estop")
CUT = Path(PREFIX + "_disconnect")
BOOT = Path(PREFIX + "_reset")
TRACE = Path(PREFIX + "_trace")     # fw_sim appends every status line of the board to it
ESTOP, SAFETY, LINK, REARM, PEOPLE, CAMERA = 1, 2, 4, 8, 16, 32
CELL = PEOPLE | CAMERA
LOW = 40            # the pick height of the cycle, as in arm.conf
PLACES = [(130, -50), (130, 50)]
PORT = int(os.environ.get("E2E_PORT", "5115"))   # own telemetry port (and PORT + 1): the dashboard keeps 5005
START = ("cd /data/surgbot && CELL_ARGS='-N -f /data/surgbot/roster.e2e' "
         "SAFETY_ARGS='%s' DEVARM_ARGS='-s /dev/ser2' TELEMETRY_ARGS='-P %d -L %d' " % (os.environ.get("E2E_SAFETY", "-w 40000 -m 64"), PORT, PORT + 1) +
         "ARMCTL_ARGS='-C 130,-50,130,50,40,90 -V 60' ./surgbot-start.sh")
last_grip = None
released = set()    # the places where the jaws were opened
pose_jump = False   # the board was reset: its pose changes without a move


def arm_conf():
    values = {}
    for line in open(ROOT / "qnx/scripts/arm.conf"):
        m = re.match(r"([A-Z_0-9]+)=([0-9.,-]+)", line)
        if m:
            values[m.group(1)] = [float(v) for v in m.group(2).split(",")]
    return values


class Frames:
    """Looks at every status line the board sent, not only at the samples the telemetry
    delivers: a jaw that opens in the air and closes again between two samples is seen."""

    def __init__(self, conf):
        self.links, self.q90, self.invert = conf["SB_LINKS"], conf["Q90"], int(conf["INVERT"][0])
        self.grip_open, self.grip_closed = conf["GRIP"]
        self.places = [(conf["POINTS"][0], conf["POINTS"][1]), (conf["POINTS"][2], conf["POINTS"][3])]
        self.low = conf["PICK"][0]
        self.prev = None
        self.offset = 0
        self.opened = set()

    def tip(self, servo):
        q = [self.q90[i] + (-1 if self.invert >> i & 1 else 1) * (servo[i] / 10 - 90) for i in range(3)]
        return armconf.fk(self.links, q)

    def look(self, line):
        """One status line of the board. Raises if the jaws move anywhere but low over a place."""
        m = re.match(r"S,(\d+),(\d+),(-?\d+),(-?\d+),(-?\d+),(-?\d+),(?:-?\d+,){4}\d+,(\d+),", line)
        if not m:
            return
        servo, flags = [int(v) for v in m.groups()[2:6]], int(m.group(7))
        prev, self.prev = self.prev, servo
        if flags & 0x80:        # no pose: a reset, so there is nothing to compare with
            self.prev = None
            return
        if prev is None or servo[3] == prev[3]:
            return
        x, y, z = self.tip(servo)
        near = [i for i, (px, py) in enumerate(self.places) if math.hypot(x - px, y - py) < 8]
        opening = (servo[3] - prev[3]) * (self.grip_closed - self.grip_open) < 0
        if z > self.low + 6 or not near:
            raise RuntimeError("the gripper %s at x %.0f, y %.0f, z %.0f mm (status line %s)" %
                               ("opened" if opening else "closed", x, y, z, m.group(1)))
        if opening:
            self.opened.add(near[0])

    def scan(self):
        """Every complete line written to the trace file since the last look."""
        try:
            with open(TRACE, "rb") as f:
                f.seek(self.offset)
                data = f.read()
        except OSError:
            return
        end = data.rfind(b"\n") + 1
        self.offset += end
        for line in data[:end].decode("ascii", "replace").splitlines():
            self.look(line)
            released.update(self.opened)


frames = Frames(arm_conf())
rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
if "--selftest" not in sys.argv:
    rx.bind(("172.31.1.1", PORT))
rx.settimeout(3)


def start(fresh):
    """Start the stack on the target. fresh: forget who is inside."""
    rc, out = vm(("rm -f /data/surgbot/roster.e2e /data/surgbot/roster.e2e.2; " if fresh else "") + START)
    check(rc == 0, "the stack starts with the numbers of arm.conf: " + out[-80:].replace("\n", " "))
    time.sleep(2)
    if fresh:
        vm("echo override unknown >/dev/cell")     # nobody is in the cell: the keeper starts with "unknown"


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
        # The gripper opens only low over a place, and closes only low.
        if last_grip is not None and not pose_jump:
            x, y, z = c["tipm"]
            near = [i for i, (px, py) in enumerate(PLACES) if math.hypot(x - px, y - py) < 8]
            if c["grip"] < last_grip - 1e-4:
                if z > LOW + 6 or not near:
                    raise RuntimeError(f"gripper opened at x {x:.0f}, y {y:.0f}, z {z:.0f} mm")
                released.add(near[0])
            if c["grip"] > last_grip + 1e-4 and (z > LOW + 6 or not near):
                raise RuntimeError(f"gripper closed at x {x:.0f}, y {y:.0f}, z {z:.0f} mm")
        last_grip = c["grip"]
        frames.scan()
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
            moved = max(abs(x - y) for x, y in zip(pose["qm"] + [pose["grip"]], c["qm"] + [c["grip"]]))
            raise RuntimeError("pose changed while held: by %.3f, %.0f ms after the hold was first seen (%s -> %s)"
                               % (moved, 1000 * (time.monotonic() - end + duration), pose["qm"], c["qm"]))
        if time.monotonic() >= end:
            return c


def settle(first):
    """The driver shows a hold before its H has reached the board: the board may still finish the
    step it was on. Then nothing may move, and until then hardly anything (1 degree)."""
    time.sleep(0.1)
    c = receive()
    moved = max(abs(a - b) for a, b in zip(first["qm"], c["qm"]))
    check(moved < 0.0175, "on the way to the board the arm moved %.2f degrees" % (moved * 57.3))
    return c


def stop_at(mask, what, board_lag=0.0):
    """A stop is in force: from its first sample on, nothing may move. After a
    cut cable the board needs a moment to notice, and may still finish its slew."""
    c = until(lambda f: f["hold"] & mask == mask and f["hold"] != 0, what)
    if board_lag:
        time.sleep(board_lag)
        c = receive()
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



def refused_start(what, script, words):
    rc, out = vm(script)
    check(rc != 0 and words in out,
          what + ": refused in words (" + out.strip().splitlines()[0][:60] + ")")


def selftest():
    """No board and no target: the frame check itself."""
    def line(grip, z_servo=(900, 450, 1420)):
        return "S,1,1000,%d,%d,%d,%d,0,0,0,0,0,0,0,0" % (*z_servo, grip)
    f = Frames(arm_conf())
    # The rest pose is in the air. Jaws 90 -> 70 and back to 90 in two status lines (20 ms) are
    # an opening followed by a closing between two samples of the telemetry.
    f.look(line(900))
    f.look(line(900))
    try:
        f.look(line(700))
        check(False, "an opening in the air is seen")
    except RuntimeError as e:
        check("opened" in str(e), "an opening in the air is seen in a status line")
    f = Frames(arm_conf())
    f.look(line(700))
    try:
        f.look(line(900))
        check(False, "a closing in the air is seen")
    except RuntimeError as e:
        check("closed" in str(e), "a closing in the air is seen in a status line")
    f = Frames(arm_conf())
    f.look(line(700))
    f.look("S,2,1010,900,450,1420,900,0,0,0,0,0,128,0,0")
    f.look(line(900))
    check(True, "a board without a pose resets the comparison")
    check(f.look("S,junk") is None, "a damaged line is ignored")
    print("e2e self-test passed")


def run():
    TRACE.write_text("")
    frames.offset = 0
    joy()
    check(vm("ls /data/surgbot/arm.conf")[0] == 0, "arm.conf is on the target")
    check(vm("/data/surgbot/bin/armctl -K -C 900,0,130,50,40,90")[0] != 0,
          "a point out of reach is refused before anything starts")
    check(vm("cd /data/surgbot; DEVARM_ARGS='-s /dev/ser2' SB_LIMITS=-65,65,30,115,-150,-60 SB_LINKS=55,110,120 "
             "./bin/devarm -s /dev/ser2")[0] != 0, "devarm refuses a serial arm without the numbers")
    vm("cd /data/surgbot; mv arm.conf arm.conf.off")
    try:
        refused_start("no arm.conf", "cd /data/surgbot; DEVARM_ARGS='-s /dev/ser2' ./surgbot-start.sh", "arm.conf")
    finally:
        vm("cd /data/surgbot; mv arm.conf.off arm.conf")
    vm("cd /data/surgbot; grep -v '^PICK=' arm.conf > arm.conf.short; cp arm.conf arm.conf.off; cp arm.conf.short arm.conf")
    try:
        refused_start("PICK missing", "cd /data/surgbot; DEVARM_ARGS='-s /dev/ser2' ./surgbot-start.sh", "PICK")
        refused_start("PICK missing, but set outside the file",
                      "cd /data/surgbot; PICK=40 DEVARM_ARGS='-s /dev/ser2' ./surgbot-start.sh", "PICK")
    finally:
        vm("cd /data/surgbot; cp arm.conf.off arm.conf")
    refused_start("a job without -C", "cd /data/surgbot; DEVARM_ARGS='-s /dev/ser2' ARMCTL_ARGS=' ' ./surgbot-start.sh",
                  "ARMCTL_ARGS")
    refused_start("a cycle that does not fit the arm",
                  "cd /data/surgbot; DEVARM_ARGS='-s /dev/ser2' ARMCTL_ARGS='-C 900,0,130,50,40,90' ./surgbot-start.sh",
                  "cannot reach")
    start(True)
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
    old = carrying()
    command("in maya 2468")
    c = settle(until(lambda f: f["hold"] & PEOPLE, "sign-in holds the arm for people"))
    c = watch(0.6, PEOPLE | REARM, c)
    press(PEOPLE, c)
    joy(b=1)                          # B is held down while she signs out
    command("out maya 2468")
    c = until(lambda f: f["hold"] == REARM, "sign-out: no longer people, still held")
    c = watch(0.8, REARM, c)
    check(True, "a B held across the sign-out does not start it")
    joy()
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
        first = stop_at(LINK, "link loss holds the arm", 0.3)
    finally:
        CUT.unlink()
    until(lambda f: f["hold"] == REARM, "link back: still held")
    still = watch(0.8, REARM, first)          # the pose is the one from before the cut
    joy(b=1)
    goes_on(still)
    joy()

    # The board resets with a block in the gripper. It forgets the arm: no
    # output at all, until it is parked again. Then the jaws may not close.
    carrying()
    BOOT.touch(exist_ok=False)
    global pose_jump
    pose_jump = True
    try:
        until(lambda f: f["hold"] & REARM, "board reset holds the arm")
        time.sleep(0.5)
    finally:
        BOOT.unlink()                   # the simulated owner parks it again
    still = until(lambda f: f["hold"] == REARM, "board back and parked: held for a human", 15)
    pose_jump = False
    still = watch(0.8, REARM, still)
    joy(b=1)
    goes_on(still)
    joy()

    # The link is cut, and while nobody hears the board it is reset and parked again. When the
    # link is back the board looks normal, but the pose is not the one the controller knew.
    carrying()
    CUT.touch(exist_ok=False)
    BOOT.touch(exist_ok=False)
    pose_jump = True
    try:
        until(lambda f: f["hold"] & LINK, "link loss holds the arm")
        time.sleep(0.5)
        BOOT.unlink()                   # the simulated owner parks it again, still unheard
        time.sleep(3)
    finally:
        CUT.unlink()
        BOOT.unlink(missing_ok=True)
    still = until(lambda f: f["hold"] == REARM, "link back, board parked: held for a human", 15)
    pose_jump = False
    still = watch(0.8, REARM, still)
    joy(b=1)
    goes_on(still)
    joy()

    # The controller dies. A B held since before cannot release the new one.
    old = carrying()
    joy(b=1)
    watch(0.2, 0)
    command("crash")
    until(lambda f: f["hold"] & REARM, "controller fault latches REARM")
    still = until(lambda f: f["hold"] == REARM and f["pid"] not in (0, old["pid"]),
                  "a new controller, still held")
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
    c = settle(until(lambda f: f["hold"] & CELL and f["hold"] & REARM, "keeper gone: the arm holds"))
    still = watch(0.8, c["hold"], c)
    press(CELL & still["hold"], still)
    vm("cd /data/surgbot; nohup bin/cell -N -f /data/surgbot/roster.e2e </dev/null >>log/e2e.log 2>&1 &")
    still = until(lambda f: f["hold"] == REARM, "keeper back: still held")
    still = watch(0.8, REARM, still)
    joy(b=1)
    goes_on(still)
    joy()

    # The arm driver dies and the whole stack starts again. The board keeps the
    # pose. A new controller does not know the old step.
    old = carrying()
    before = receive()
    vm("slay -Q -f -s SIGKILL devarm")
    start(False)
    c = until(lambda f: f["hold"] & REARM and f["pid"] not in (0, old["pid"]), "driver restarted, a new controller", 15)
    c = until(lambda f: f["hold"] == REARM, "held for a human", 15)
    c = watch(0.8, REARM, c)
    gap = max(abs(a - b) for a, b in zip(c["tipm"], before["tipm"]))
    check(gap < 20 and c["grip"] > 0.99, f"the board kept the pose and the closed jaws ({gap:.0f} mm)")
    joy(b=1)
    goes_on(c)
    joy()

    # Both places have been used for a release.
    deadline = time.monotonic() + 120
    while len(released) < 2 and time.monotonic() < deadline:
        receive()
    frames.scan()
    check(len(released) == 2, "the jaws opened at both places, and only there (every status line of the board looked at)")
    print("e2e done")


if __name__ == "__main__":
    if "--selftest" in sys.argv:
        selftest()
        raise SystemExit(0)
    try:
        run()
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as error:
        raise SystemExit(f"SERIAL E2E FAILED: {error}") from error
    finally:
        joy()
        for f in (SWITCH, CUT, BOOT, TRACE):
            f.unlink(missing_ok=True)
        rx.close()
    print("SERIAL E2E passed")
