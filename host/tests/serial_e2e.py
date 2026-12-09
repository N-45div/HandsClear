"""serial_e2e.py - whole-chain test with no hardware.

    fw_sim --pty (the real ESP32 firmware on a fake board)
      <-> QEMU COM2 <-> /dev/ser2 <-> devarm -s /dev/ser2 <-> armctl, safetymon

Moves the fake joysticks, presses the fake E-stop and buttons, freezes the
board, and checks what the QNX stack reports over telemetry.

    ./fw_sim --pty > /tmp/pty.txt &                        (firmware/test)
    ARM_SERIAL=$(cat /tmp/pty.txt) host/scripts/vm-start.sh
    host/scripts/deploy.sh
    ssh root@172.31.1.246 'DEVARM_ARGS="-s /dev/ser2" /data/surgbot/surgbot-start.sh'
    python3 host/tests/serial_e2e.py

Linux/WSL only; stop the dashboard server first (this needs UDP port 5005).
"""
import json, math, os, signal, socket, subprocess, time

rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
rx.bind(("172.31.1.1", 5005))
fails = 0


def latest():
    rx.setblocking(False)
    d = None
    try:
        while True:
            d = rx.recv(65535)
    except BlockingIOError:
        pass
    rx.setblocking(True)
    rx.settimeout(3)
    return json.loads(d or rx.recv(65535))["ctl"]


def joy(ax=0, ay=0, bx=0, by=0, a=0, b=0):
    with open("/tmp/fw_sim_joy", "w") as f:
        f.write(f"{ax} {ay} {bx} {by} {a} {b}\n")


def check(ok, what, extra=""):
    global fails
    print(("ok    " if ok else "FAIL  ") + what + (f"   [{extra}]" if extra else ""), flush=True)
    fails += 0 if ok else 1


def fmt(c):
    return "hold=%d tip=(%.0f,%.0f,%.0f) q=%s" % (
        c["hold"], *c["tipm"], [round(math.degrees(v), 1) for v in c["qm"]])


joy()
if os.path.exists("/tmp/fw_sim_estop"):
    os.remove("/tmp/fw_sim_estop")
time.sleep(1.5)
c = latest()
check(c["backend"] == 1, "devarm reports the serial backend")
for _ in range(20):                      # wait out safety holds from VM hiccups
    c = latest()
    if c["hold"] == 0:
        break
    time.sleep(0.5)
check(c["hold"] == 0, "arm released, board link healthy", fmt(c))

# --- stick A up: hand forward -> tip moves +x
x0 = c["tipm"][0]
joy(ay=500)
time.sleep(1.0)
joy()
time.sleep(0.5)
c = latest()
check(c["tipm"][0] > x0 + 10, "stick A up drives the tip forward through QNX", f"x {x0:.0f} -> {c['tipm'][0]:.0f}")

# --- stick B up: tip up
z0 = c["tipm"][2]
joy(by=1000)
time.sleep(1.5)
joy()
time.sleep(0.5)
c = latest()
check(c["tipm"][2] > z0 + 5, "stick B up raises the tip", f"z {z0:.0f} -> {c['tipm'][2]:.0f}")

# --- clutch: hold A button, move stick, nothing moves
p0 = c["tipm"]
joy(ay=-1000, a=1)
time.sleep(1.5)
c = latest()
joy()
moved = max(abs(a - b) for a, b in zip(p0, c["tipm"]))
check(moved < 2, "clutch (button A) held: stick does not move the arm", f"moved {moved:.1f} mm")
time.sleep(0.5)

# --- E-stop
open("/tmp/fw_sim_estop", "w").close()
time.sleep(0.3)
c = latest()
p0 = c["tipm"]
check(c["hold"] & 1, "E-stop pressed -> QNX sees SB_HOLD_ESTOP", fmt(c))
joy(ay=1000)
time.sleep(1.0)
joy()
c = latest()
moved = max(abs(a - b) for a, b in zip(p0, c["tipm"]))
check(moved < 1, "stick ignored while E-stopped", f"moved {moved:.1f} mm")
os.remove("/tmp/fw_sim_estop")
time.sleep(0.5)
c = latest()
check(c["hold"] & 1, "switch released: still latched (needs the surgeon)", fmt(c))
joy(b=1)
time.sleep(0.3)
joy()
time.sleep(1.0)
c = latest()
check(not (c["hold"] & 1), "button B -> devarm sends R -> E-stop hold cleared", fmt(c))

# --- link loss: freeze the board process
pid = int(subprocess.check_output(["pgrep", "-f", "fw_sim_pty"]).split()[0])
os.kill(pid, signal.SIGSTOP)
time.sleep(0.6)
c = latest()
check(c["hold"] & 4, "board goes silent -> SB_HOLD_LINK", fmt(c))
os.kill(pid, signal.SIGCONT)
time.sleep(1.5)
c = latest()
check(not (c["hold"] & 4), "board back -> link hold clears", fmt(c))

joy()
print("SERIAL E2E " + ("FAILED" if fails else "passed"))
