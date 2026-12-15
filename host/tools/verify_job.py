#!/usr/bin/env python3
"""verify_job.py - QNX AI-Agent Safety & Verification Layer for Hands Clear.

Coding agents propose declarative robot jobs as strict JSON. This verifier:
  1. Strictly validates job schema, numeric bounds, speed ceiling, and trusted
     arm.conf calibration (including gripper quantization round-trip checks).
  2. Evaluates local kinematics (mirror of qnx/common/kin.c) and reports the
     exact joint-limit safety margin in degrees.
  3. Invokes the real QNX `armctl -K` pre-flight check on the target with
     explicit calibration env vars (SB_LINKS, SB_LIMITS, SB_Q90, SB_INVERT) so
     QNX itself validates the cycle and rest-pose lift path.
  4. Computes a canonical SHA-256 job+calibration digest and, in `observe` mode,
     verifies live QNX containment (/dev/surgarm, /dev/history, active armctl
     arguments for the active controller PID, and /proc/boot/surgbot-check.sh).

Exit codes:
  0  PASS (or HELD in observe mode when --allow-held is passed)
  1  REJECT (unsafe or invalid job / security probe failed)
  2  UNVERIFIED (target unreachable, missing evidence, or running-job mismatch)
"""
import argparse
from decimal import Decimal
import hashlib
import json
import math
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import armconf

MAX_SPEED_MM_S = 70.0
MIN_SPEED_MM_S = 1.0
DEFAULT_CYC_SPEED = 70.0  # armctl.c CYC_SPEED when -V is omitted
GRIP_LIM_LO = 30.0        # firmware/surgbot_arm/sbproto.h LIM_LO[3] = 300
GRIP_LIM_HI = 150.0       # firmware/surgbot_arm/sbproto.h LIM_HI[3] = 1500
REQUIRED_CAL_KEYS = ("SB_LINKS", "SB_LIMITS", "INVERT", "Q90", "GRIP")
ALLOWED_JOB_KEYS = {"version", "kind", "points_mm", "pick_mm", "carry_mm", "speed_mm_s"}
GRIP_TOL = 0.001
HIST_HEADER_RE = re.compile(r"^history\s+(?:saved|saving|not saved)\b", re.MULTILINE)


class JobValidationError(ValueError):
    """Raised when a proposed job or calibration violates safety constraints."""


def _reject_duplicate_keys(pairs):
    obj = {}
    for k, v in pairs:
        if k in obj:
            raise JobValidationError(f"duplicate JSON key: {k!r}")
        obj[k] = v
    return obj


def _reject_nonfinite(token):
    raise JobValidationError(f"non-finite JSON constant not allowed: {token!r}")


def _is_real_number(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)


def _to_finite_float(v, name):
    if not _is_real_number(v):
        raise JobValidationError(f"{name} must be a finite number")
    try:
        out = float(v)
    except OverflowError as exc:
        raise JobValidationError(f"{name} overflows float range") from exc
    if not math.isfinite(out):
        raise JobValidationError(f"{name} must be finite")
    return out


def load_job(path):
    """Strictly parse and validate a declarative agent job JSON file."""
    raw = Path(path).read_text(encoding="utf-8")
    try:
        data = json.loads(
            raw,
            object_pairs_hook=_reject_duplicate_keys,
            parse_constant=_reject_nonfinite,
        )
    except json.JSONDecodeError as exc:
        raise JobValidationError(f"invalid JSON: {exc}") from exc

    if not isinstance(data, dict):
        raise JobValidationError("job must be a JSON object")

    extra = set(data.keys()) - ALLOWED_JOB_KEYS
    if extra:
        raise JobValidationError(f"unknown/disallowed fields: {sorted(extra)}")
    missing = ALLOWED_JOB_KEYS - set(data.keys())
    if missing:
        raise JobValidationError(f"missing required fields: {sorted(missing)}")

    if type(data["version"]) is not int or data["version"] != 1:
        raise JobValidationError(f"unsupported version: {data['version']!r} (expected integer 1)")
    if data["kind"] != "block_carry":
        raise JobValidationError(f"unsupported job kind: {data['kind']!r} (only 'block_carry')")

    pts = data["points_mm"]
    if not isinstance(pts, list) or len(pts) != 2:
        raise JobValidationError("points_mm must be a list of two [x, y] pairs")
    clean_pts = []
    for idx, pt in enumerate(pts):
        if not isinstance(pt, list) or len(pt) != 2:
            raise JobValidationError(f"points_mm[{idx}] must be two finite numbers [x, y]")
        x = _to_finite_float(pt[0], f"points_mm[{idx}][0]")
        y = _to_finite_float(pt[1], f"points_mm[{idx}][1]")
        clean_pts.append((x, y))
    if math.hypot(clean_pts[0][0] - clean_pts[1][0], clean_pts[0][1] - clean_pts[1][1]) < 1.0:
        raise JobValidationError("points_mm endpoints must be distinct (>= 1 mm apart)")

    pick = _to_finite_float(data["pick_mm"], "pick_mm")
    carry = _to_finite_float(data["carry_mm"], "carry_mm")
    speed = _to_finite_float(data["speed_mm_s"], "speed_mm_s")
    if pick < armconf.Z_MIN:
        raise JobValidationError(f"pick_mm ({pick}) is below table floor ({armconf.Z_MIN} mm)")
    if pick >= carry:
        raise JobValidationError(f"pick_mm ({pick}) must be strictly below carry_mm ({carry})")
    if speed < MIN_SPEED_MM_S or speed > MAX_SPEED_MM_S:
        raise JobValidationError(
            f"speed_mm_s ({speed}) outside trusted bounds [{MIN_SPEED_MM_S}, {MAX_SPEED_MM_S}]"
        )

    return {
        "version": 1,
        "kind": "block_carry",
        "points_mm": [[clean_pts[0][0], clean_pts[0][1]], [clean_pts[1][0], clean_pts[1][1]]],
        "pick_mm": pick,
        "carry_mm": carry,
        "speed_mm_s": speed,
    }


def validate_calibration(cal):
    """Validate trusted arm.conf calibration, including physical and quantization bounds."""
    missing = [k for k in REQUIRED_CAL_KEYS if k not in cal]
    if missing:
        raise JobValidationError(f"arm.conf missing required calibration keys: {missing}")

    links = cal["SB_LINKS"]
    if any(v <= 0 or v > 1000 for v in links):
        raise JobValidationError(f"SB_LINKS values must be in (0, 1000] mm: {links}")

    lim = cal["SB_LIMITS"]
    for i, name in enumerate(armconf.NAMES):
        lo, hi = lim[2 * i], lim[2 * i + 1]
        if lo >= hi or lo < -180 or hi > 180 or (i == 2 and hi > 0):
            raise JobValidationError(f"invalid {name} limits [{lo}, {hi}]")

    g_open, g_closed = cal["GRIP"]
    lo_g, hi_g = min(g_open, g_closed), max(g_open, g_closed)
    if lo_g < GRIP_LIM_LO or hi_g > GRIP_LIM_HI:
        raise JobValidationError(
            f"GRIP {cal['GRIP']} outside physical servo bounds [{GRIP_LIM_LO}, {GRIP_LIM_HI}] deg"
        )
    if abs(g_closed - g_open) < 1.0:
        raise JobValidationError(f"GRIP span too narrow: {cal['GRIP']}")
    if not (lo_g + armconf.REST_SPARE <= armconf.REST_GRIP <= hi_g - armconf.REST_SPARE):
        raise JobValidationError(
            f"GRIP {cal['GRIP']} does not keep rest angle {armconf.REST_GRIP} deg inside range "
            f"with {armconf.REST_SPARE} deg spare"
        )

    # Check devarm.c:256-269 tenths-of-degree round-trip against armctl.c:163 (< 0.001)
    span = g_closed - g_open
    for endpoint in (0.0, 1.0):
        deg = g_open + endpoint * span
        s10 = int(round(deg * 10.0))
        back = max(0.0, min(1.0, (s10 / 10.0 - g_open) / span))
        if abs(back - endpoint) >= GRIP_TOL:
            raise JobValidationError(
                f"GRIP {cal['GRIP']} has fractional quantization error at endpoint {endpoint}: "
                f"round-trips to {back:.5f} (exceeds armctl tolerance {GRIP_TOL})"
            )


def fmt_num(v):
    """Exact decimal formatting without scientific notation or 6-digit rounding."""
    s = format(Decimal(str(v)), "f")
    if "." in s:
        s = s.rstrip("0").rstrip(".")
    return "0" if s in ("", "-0") else s


def canonical_digest(job, cal):
    """Deterministic SHA-256 digest binding the job to its trusted calibration."""
    payload = {
        "job": job,
        "cal": {k: cal[k] for k in REQUIRED_CAL_KEYS},
    }
    encoded = json.dumps(payload, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


def build_armctl_args(job):
    (x1, y1), (x2, y2) = job["points_mm"]
    c_arg = ",".join(fmt_num(v) for v in (x1, y1, x2, y2, job["pick_mm"], job["carry_mm"]))
    v_arg = fmt_num(job["speed_mm_s"])
    return ["-C", c_arg, "-V", v_arg]


def run_qnx_preflight(job, cal, target=None, armctl_path="/data/surgbot/bin/armctl", ssh_cmd=None):
    """Run the real QNX `armctl -K` binary with explicit calibration environment."""
    try:
        env_pairs = {
            "SB_LINKS": ",".join(fmt_num(v) for v in cal["SB_LINKS"]),
            "SB_LIMITS": ",".join(fmt_num(v) for v in cal["SB_LIMITS"]),
            "SB_Q90": ",".join(fmt_num(v) for v in cal["Q90"]),
            "SB_INVERT": str(int(cal["INVERT"])),
        }
        args = build_armctl_args(job)
        for k, v in env_pairs.items():
            if not re.fullmatch(r"[0-9.,-]+", v):
                raise JobValidationError(f"unsafe env token for {k}: {v!r}")
        if not re.fullmatch(r"[0-9.,-]+", args[1]) or not re.fullmatch(r"[0-9.]+", args[3]):
            raise JobValidationError("unsafe armctl numeric argument")
        if not re.fullmatch(r"/[A-Za-z0-9_./-]+", armctl_path):
            raise JobValidationError(f"unsafe armctl path: {armctl_path!r}")
    except JobValidationError as exc:
        return {"ran": False, "status": "REJECT", "detail": str(exc)}

    remote_cmd = (
        f"SB_LINKS={env_pairs['SB_LINKS']} SB_LIMITS={env_pairs['SB_LIMITS']} "
        f"SB_Q90={env_pairs['SB_Q90']} SB_INVERT={env_pairs['SB_INVERT']} "
        f"{armctl_path} -K -C {args[1]} -V {args[3]}"
    )

    if ssh_cmd is not None:
        cmd = list(ssh_cmd) + [remote_cmd]
    elif target:
        cmd = _ssh_prefix(target) + [remote_cmd]
    else:
        return {"ran": False, "status": "UNVERIFIED", "detail": "no QNX target specified"}

    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
    except (OSError, subprocess.SubprocessError) as exc:
        return {"ran": False, "status": "UNVERIFIED", "detail": f"failed to invoke QNX: {exc}"}

    out = (proc.stdout + proc.stderr).strip()
    if proc.returncode == 0:
        return {"ran": True, "status": "PASS", "command": remote_cmd, "output": out}
    if proc.returncode == 255:
        return {"ran": False, "status": "UNVERIFIED", "command": remote_cmd, "detail": out or "SSH error"}
    return {"ran": True, "status": "REJECT", "command": remote_cmd, "output": out, "returncode": proc.returncode}


def _ssh_prefix(target):
    base = ["ssh", "-o", "ConnectTimeout=5", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=accept-new", target]
    if os.name == "nt" and os.environ.get("VERIFY_JOB_NO_WSL") != "1":
        return ["wsl", "-e"] + base
    return base


def check_job(job_path, conf_path, target=None, armctl_path="/data/surgbot/bin/armctl", ssh_cmd=None):
    """Run full pre-flight verification and return (exit_code, report_dict)."""
    report = {
        "verdict": "REJECT",
        "job_path": str(job_path),
        "config_path": str(conf_path),
        "checks": {},
    }
    try:
        job = load_job(job_path)
        report["checks"]["schema"] = {"status": "PASS"}
        report["job"] = job
    except (OSError, JobValidationError) as exc:
        report["checks"]["schema"] = {"status": "REJECT", "detail": str(exc)}
        return 1, report

    try:
        cal = armconf.parse_arm_conf(conf_path)
        validate_calibration(cal)
        report["checks"]["calibration"] = {"status": "PASS"}
    except (OSError, ValueError, JobValidationError) as exc:
        report["checks"]["calibration"] = {"status": "REJECT", "detail": str(exc)}
        return 1, report

    report["job_digest"] = canonical_digest(job, cal)
    report["armctl_args"] = build_armctl_args(job)

    places = (tuple(job["points_mm"][0]), tuple(job["points_mm"][1]))
    margin, why = armconf.cycle_margin(
        cal["SB_LINKS"], cal["SB_LIMITS"], cal["Q90"], cal["INVERT"],
        places, job["pick_mm"], job["carry_mm"],
    )
    if margin is None:
        report["checks"]["host_kinematics"] = {"status": "REJECT", "detail": why}
        return 1, report
    report["checks"]["host_kinematics"] = {
        "status": "PASS",
        "min_joint_margin_deg": round(margin, 2),
    }

    if target or ssh_cmd is not None:
        qnx_res = run_qnx_preflight(job, cal, target=target, armctl_path=armctl_path, ssh_cmd=ssh_cmd)
        report["checks"]["qnx_armctl_k"] = qnx_res
        if qnx_res["status"] == "PASS":
            report["verdict"] = "PASS"
            return 0, report
        if qnx_res["status"] == "REJECT":
            report["verdict"] = "REJECT"
            return 1, report
        report["verdict"] = "UNVERIFIED"
        return 2, report

    report["checks"]["qnx_armctl_k"] = {
        "ran": False,
        "status": "UNVERIFIED",
        "detail": "host-only check; pass --target to verify on QNX armctl -K",
    }
    report["verdict"] = "PASS_HOST_ONLY"
    return 0, report


def parse_surgarm_text(text):
    """Parse key fields from `cat /dev/surgarm` output. Missing hold stays None."""
    info = {
        "backend": None,
        "holds": None,
        "controller_pid": None,
        "safety_pid": None,
        "cell_pid": None,
        "link_age_ms": None,
    }
    for line in text.splitlines():
        if line.startswith("backend"):
            parts = line.split(None, 1)
            info["backend"] = parts[1].strip() if len(parts) > 1 else None
        elif line.startswith("hold"):
            rest = line[4:].strip()
            if rest.lower().startswith("none"):
                info["holds"] = []
            elif rest:
                info["holds"] = rest.split()
        elif line.startswith("controller"):
            m = re.search(r"pid\s+(\d+)", line)
            if m:
                info["controller_pid"] = int(m.group(1))
        elif line.startswith("safety lease"):
            m = re.search(r"pid\s+(\d+)", line)
            if m:
                info["safety_pid"] = int(m.group(1))
        elif line.startswith("cell keeper"):
            m = re.search(r"pid\s+(\d+)", line)
            if m:
                info["cell_pid"] = int(m.group(1))
        elif line.startswith("board link"):
            m = re.search(r"last status\s+(\d+)\s+ms ago", line)
            if m:
                info["link_age_ms"] = int(m.group(1))
    return info


def parse_running_cycle_from_args(cmdline, expected_pid=None):
    """Extract -C and -V from `pidin -p armctl -f aA` (or a single command line)."""
    selected = None
    if expected_pid is not None:
        for line in cmdline.splitlines():
            m = re.match(r"^\s*(\d+)\s+(.*)$", line)
            if m and int(m.group(1)) == expected_pid:
                selected = m.group(2)
                break
        if selected is None:
            return None
    else:
        lines = [ln.strip() for ln in cmdline.splitlines() if ln.strip() and not ln.strip().lower().startswith(("pid", "arguments"))]
        if not lines:
            return None
        selected = lines[0]

    try:
        tokens = shlex.split(selected)
    except ValueError:
        return None

    c_vals = []
    v_vals = []
    i = 0
    while i < len(tokens):
        tok = tokens[i]
        if tok == "-C" and i + 1 < len(tokens):
            c_vals.append(tokens[i + 1])
            i += 2
        elif tok == "-V" and i + 1 < len(tokens):
            v_vals.append(tokens[i + 1])
            i += 2
        else:
            i += 1

    if len(c_vals) != 1 or len(v_vals) > 1:
        return None
    raw_parts = c_vals[0].split(",")
    if len(raw_parts) != 6:
        return None
    try:
        parts = [float(x) for x in raw_parts]
        speed = float(v_vals[0]) if v_vals else None
    except ValueError:
        return None
    if not all(math.isfinite(x) for x in parts) or (speed is not None and not math.isfinite(speed)):
        return None
    return {
        "points_mm": [[parts[0], parts[1]], [parts[2], parts[3]]],
        "pick_mm": parts[4],
        "carry_mm": parts[5],
        "speed_mm_s": speed,
    }


def running_matches_job(running, job):
    if running is None:
        return False
    for i in range(2):
        for j in range(2):
            if abs(running["points_mm"][i][j] - job["points_mm"][i][j]) > 1e-3:
                return False
    if abs(running["pick_mm"] - job["pick_mm"]) > 1e-3:
        return False
    if abs(running["carry_mm"] - job["carry_mm"]) > 1e-3:
        return False
    if running["speed_mm_s"] is None or abs(running["speed_mm_s"] - job["speed_mm_s"]) > 1e-3:
        return False
    return True


def observe_target(target, job_path=None, secure=False, allow_held=False, ssh_cmd=None):
    """Collect real live evidence from QNX target (/dev/surgarm, /dev/history, pidin, secpol)."""
    job = None
    if job_path:
        try:
            job = load_job(job_path)
        except (OSError, JobValidationError) as exc:
            return 1, {"verdict": "REJECT", "detail": f"invalid job: {exc}"}

    arm_cmd = "on -T telemetry_t cat /dev/surgarm" if secure else "cat /dev/surgarm"
    sec_cmd = "/proc/boot/surgbot-check.sh" if secure else "true"
    probe_script = (
        f"echo '===ARM==='; {arm_cmd} 2>&1; arm_rc=$?; echo '===ARM_RC==='; echo $arm_rc; "
        f"echo '===HIST==='; hist_out=$(cat /dev/history 2>&1); hist_rc=$?; printf '%s\\n' \"$hist_out\" | head -n 3; "
        f"echo '===HIST_TAIL==='; printf '%s\\n' \"$hist_out\" | tail -n 8; echo '===HIST_RC==='; echo $hist_rc; "
        f"echo '===ARGS==='; pidin -p armctl -f aA 2>&1; "
        f"echo '===SECPOL==='; {sec_cmd} 2>&1; sec_rc=$?; echo '===SECPOL_RC==='; echo $sec_rc"
    )
    cmd = (list(ssh_cmd) if ssh_cmd is not None else _ssh_prefix(target)) + [probe_script]
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=25)
    except (OSError, subprocess.SubprocessError) as exc:
        return 2, {"verdict": "UNVERIFIED", "detail": f"cannot reach target {target}: {exc}"}

    if proc.returncode == 255:
        return 2, {"verdict": "UNVERIFIED", "detail": proc.stderr.strip() or "SSH connection failed"}

    return evaluate_observe_output(proc.stdout, target=target, job=job, secure=secure, allow_held=allow_held)


def evaluate_observe_output(out, target, job=None, secure=False, allow_held=False):
    """Pure parser/evaluator for observe_target output (directly unit-testable)."""
    def section(name, next_name=None):
        start_tok = f"==={name}===\n"
        i = out.find(start_tok)
        if i == -1:
            return ""
        i += len(start_tok)
        if next_name:
            j = out.find(f"==={next_name}===", i)
            return out[i:j].strip() if j != -1 else out[i:].strip()
        return out[i:].strip()

    arm_txt = section("ARM", "ARM_RC")
    arm_rc_s = section("ARM_RC", "HIST")
    hist_head = section("HIST", "HIST_TAIL")
    hist_tail = section("HIST_TAIL", "HIST_RC")
    hist_rc_s = section("HIST_RC", "ARGS")
    args_txt = section("ARGS", "SECPOL")
    sec_txt = section("SECPOL", "SECPOL_RC")
    sec_rc_s = section("SECPOL_RC")

    arm = parse_surgarm_text(arm_txt)
    running = parse_running_cycle_from_args(args_txt, expected_pid=arm["controller_pid"])
    hist_ok = hist_rc_s == "0" and bool(HIST_HEADER_RE.search(hist_head))

    report = {
        "verdict": "UNVERIFIED",
        "target": target,
        "secure": secure,
        "driver": arm,
        "running_cycle": running,
        "history_tail": hist_tail.splitlines()[-8:] if hist_tail else [],
        "history_present": hist_ok,
    }

    if secure:
        sec_ok = sec_rc_s == "0" and bool(re.search(r"\b0 FAIL\b", sec_txt))
        report["secpol_check"] = {
            "status": "PASS" if sec_ok else "REJECT",
            "summary": sec_txt.splitlines()[-1] if sec_txt else "no output",
        }
        if not sec_ok:
            report["verdict"] = "REJECT"
            return 1, report

    if (
        arm_rc_s != "0"
        or not arm["backend"]
        or arm["holds"] is None
        or not arm["controller_pid"]
        or not arm["safety_pid"]
        or not arm["cell_pid"]
        or not hist_ok
    ):
        report["verdict"] = "UNVERIFIED"
        report["detail"] = "missing live driver, holds, controller, safety lease, cell keeper, or diary evidence"
        return 2, report

    if job is not None:
        matched = running_matches_job(running, job)
        report["running_job_match"] = matched
        if not matched:
            report["verdict"] = "UNVERIFIED"
            report["detail"] = "running armctl cycle/speed does not match proposed job.json"
            return 2, report

    if arm["holds"]:
        report["verdict"] = "HELD"
        return (0 if allow_held else 2), report

    report["verdict"] = "PASS"
    return 0, report


def _print_report(report, as_json):
    if as_json:
        print(json.dumps(report, indent=2))
        return
    print(f"VERDICT: {report['verdict']}")
    if "job_digest" in report:
        print(f"  job_digest : {report['job_digest'][:16]}...")
    for name, res in report.get("checks", {}).items():
        extra = ""
        if "min_joint_margin_deg" in res:
            extra = f" (min joint margin {res['min_joint_margin_deg']} deg)"
        elif res.get("detail"):
            extra = f" - {res['detail']}"
        elif res.get("output"):
            extra = f" - {res['output'].splitlines()[0]}"
        print(f"  [{res['status']:10s}] {name}{extra}")
    if "driver" in report:
        d = report["driver"]
        holds = "UNKNOWN" if d["holds"] is None else (" ".join(d["holds"]) if d["holds"] else "NONE (LIVE)")
        print(f"  backend    : {d['backend']}")
        print(f"  holds      : {holds}")
        print(f"  pids       : ctl={d['controller_pid']} safe={d['safety_pid']} cell={d['cell_pid']}")
    if "running_job_match" in report:
        print(f"  job_match  : {report['running_job_match']}")
    if "secpol_check" in report:
        print(f"  secpol     : {report['secpol_check']['status']} ({report['secpol_check']['summary']})")
    if report.get("detail"):
        print(f"  detail     : {report['detail']}")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_chk = sub.add_parser("check", help="validate an agent job against arm.conf and QNX armctl -K")
    p_chk.add_argument("job", help="path to proposed job JSON")
    p_chk.add_argument("--config", required=True, help="path to trusted arm.conf")
    p_chk.add_argument("--target", help="QNX SSH target (e.g. root@172.31.1.246)")
    p_chk.add_argument("--armctl", default="/data/surgbot/bin/armctl", help="armctl path on QNX target")
    p_chk.add_argument("--json", action="store_true", help="emit JSON output")

    p_obs = sub.add_parser("observe", help="verify live QNX state, holds, secpol, and active job match")
    p_obs.add_argument("--target", required=True, help="QNX SSH target (e.g. root@172.31.1.246)")
    p_obs.add_argument("--job", help="optional job JSON to verify against running armctl")
    p_obs.add_argument("--secure", action="store_true", help="target is SECURE=1 image (run surgbot-check.sh)")
    p_obs.add_argument("--allow-held", action="store_true", help="exit 0 when arm is safely HELD")
    p_obs.add_argument("--json", action="store_true", help="emit JSON output")

    args = ap.parse_args(argv)
    if args.cmd == "check":
        rc, rep = check_job(args.job, args.config, target=args.target, armctl_path=args.armctl)
    else:
        rc, rep = observe_target(args.target, job_path=args.job, secure=args.secure, allow_held=args.allow_held)
    _print_report(rep, args.json)
    return rc


if __name__ == "__main__":
    sys.exit(main())
