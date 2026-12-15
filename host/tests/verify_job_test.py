#!/usr/bin/env python3
"""Unit tests for host/tools/verify_job.py and armconf.parse_arm_conf."""
import json
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "host" / "tools"))
import armconf
import verify_job

SAMPLE_CONF = ROOT / "qnx" / "scripts" / "arm.conf"
VALID_JOB = ROOT / "examples" / "jobs" / "valid_carry.json"
ROGUE_UNREACHABLE = ROOT / "examples" / "jobs" / "rogue_unreachable.json"
ROGUE_OVERSPEED = ROOT / "examples" / "jobs" / "rogue_overspeed.json"


def check(ok, msg):
    if not ok:
        raise AssertionError(msg)
    print("ok    " + msg)


def write_tmp(d, name, content):
    p = Path(d) / name
    p.write_text(content, encoding="utf-8")
    return p


def test_parse_arm_conf():
    c = armconf.parse_arm_conf(SAMPLE_CONF)
    check(c["SB_LINKS"] == [55.0, 110.0, 120.0], "parse_arm_conf reads SB_LINKS")
    check(c["INVERT"] == 2, "parse_arm_conf reads INVERT as int")
    with tempfile.TemporaryDirectory() as d:
        bad = write_tmp(d, "bad.conf", "SB_LINKS=55,110,120\n$(rm -rf /)\n")
        try:
            armconf.parse_arm_conf(bad)
            check(False, "shell syntax in arm.conf must fail")
        except ValueError:
            check(True, "parse_arm_conf rejects shell injection")
        dup = write_tmp(d, "dup.conf", "SB_LINKS=55,110,120\nSB_LINKS=55,110,120\n")
        try:
            armconf.parse_arm_conf(dup)
            check(False, "duplicate key in arm.conf must fail")
        except ValueError:
            check(True, "parse_arm_conf rejects duplicate keys")


def test_valid_and_rogue_examples():
    rc, rep = verify_job.check_job(VALID_JOB, SAMPLE_CONF)
    check(rc == 0 and rep["verdict"] == "PASS_HOST_ONLY", "valid_carry.json passes host check")
    check(rep["checks"]["host_kinematics"]["min_joint_margin_deg"] > 0, "reports positive joint margin")
    check(len(rep["job_digest"]) == 64, "computes canonical SHA-256 digest")

    rc, rep = verify_job.check_job(ROGUE_UNREACHABLE, SAMPLE_CONF)
    check(rc == 1 and rep["verdict"] == "REJECT", "rogue_unreachable.json is rejected")

    rc, rep = verify_job.check_job(ROGUE_OVERSPEED, SAMPLE_CONF)
    check(rc == 1 and rep["verdict"] == "REJECT", "rogue_overspeed.json is rejected")


def test_schema_edge_cases():
    base = json.loads(VALID_JOB.read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory() as d:
        # Float version 1.0 rejected (must be integer 1)
        j = dict(base, version=1.0)
        rc, _ = verify_job.check_job(write_tmp(d, "ver.json", json.dumps(j)), SAMPLE_CONF)
        check(rc == 1, "float version 1.0 rejected")

        # Identical endpoints
        j = dict(base, points_mm=[[130, 0], [130, 0]])
        rc, _ = verify_job.check_job(write_tmp(d, "same.json", json.dumps(j)), SAMPLE_CONF)
        check(rc == 1, "identical endpoints rejected")

        # pick >= carry
        j = dict(base, pick_mm=90, carry_mm=90)
        rc, _ = verify_job.check_job(write_tmp(d, "pick.json", json.dumps(j)), SAMPLE_CONF)
        check(rc == 1, "pick_mm >= carry_mm rejected")

        # Unknown / injected field
        j = dict(base, extra_flags="--bypass")
        rc, _ = verify_job.check_job(write_tmp(d, "extra.json", json.dumps(j)), SAMPLE_CONF)
        check(rc == 1, "unknown/injected JSON field rejected")

        # Duplicate key
        dup = '{"version":1,"version":1,"kind":"block_carry","points_mm":[[130,-50],[130,50]],"pick_mm":40,"carry_mm":90,"speed_mm_s":20}'
        rc, _ = verify_job.check_job(write_tmp(d, "dup.json", dup), SAMPLE_CONF)
        check(rc == 1, "duplicate JSON keys rejected")

        # NaN / Infinity
        nan = '{"version":1,"kind":"block_carry","points_mm":[[130,NaN],[130,50]],"pick_mm":40,"carry_mm":90,"speed_mm_s":20}'
        rc, _ = verify_job.check_job(write_tmp(d, "nan.json", nan), SAMPLE_CONF)
        check(rc == 1, "NaN rejected")


def test_calibration_and_grip_quantization():
    with tempfile.TemporaryDirectory() as d:
        missing = write_tmp(d, "miss.conf", "SB_LINKS=55,110,120\nINVERT=2\n")
        rc, rep = verify_job.check_job(VALID_JOB, missing)
        check(rc == 1 and rep["checks"]["calibration"]["status"] == "REJECT", "missing calibration rejected")

        # Physical grip bounds [30, 150]
        oob_conf = SAMPLE_CONF.read_text(encoding="utf-8").replace("GRIP=70,105", "GRIP=20,160")
        rc, rep = verify_job.check_job(VALID_JOB, write_tmp(d, "oob.conf", oob_conf))
        check(rc == 1 and "physical servo bounds" in rep["checks"]["calibration"]["detail"],
              "out-of-bounds physical GRIP rejected")

        # Fractional GRIP quantization stall case (85.06, 95 -> open rounds to 85.1 -> 0.00402 >= 0.001)
        frac_conf = SAMPLE_CONF.read_text(encoding="utf-8").replace("GRIP=70,105", "GRIP=85.06,95")
        rc, rep = verify_job.check_job(VALID_JOB, write_tmp(d, "frac.conf", frac_conf))
        check(rc == 1 and "quantization" in rep["checks"]["calibration"]["detail"],
              "fractional gripper endpoint mismatch rejected")


def test_intermediate_segment_violation():
    with tempfile.TemporaryDirectory() as d:
        conf_txt = (
            "SB_LINKS=55,110,120\n"
            "INVERT=2\n"
            "Q90=0,45,-142\n"
            "GRIP=70,105\n"
            "SB_LIMITS=-45,45,45,120,-106,-60\n"
        )
        rc, rep = verify_job.check_job(VALID_JOB, write_tmp(d, "tight.conf", conf_txt))
        check(rc == 1 and rep["checks"]["host_kinematics"]["status"] == "REJECT",
              "reachable endpoints with invalid intermediate segment rejected")


def _make_observe_blob(
    arm_hold="PEOPLE REARM",
    arm_rc=0,
    hist_head="history  saved\nnow 100 boot 1",
    hist_rc=0,
    args_lines="   101 /proc/boot/armctl -C 130,-50,130,50,40,90 -V 20",
    sec_txt="91 ok, 0 FAIL",
    sec_rc=0,
):
    hold_line = f"hold         {arm_hold}\n" if arm_hold is not None else ""
    return (
        "===ARM===\n"
        "SurgBot arm driver /dev/surgarm\n"
        "backend      simulated arm\n"
        f"{hold_line}"
        "controller   pid 101\n"
        "safety lease pid 102\n"
        "cell keeper  pid 103\n"
        f"===ARM_RC===\n{arm_rc}\n"
        f"===HIST===\n{hist_head}\n"
        "===HIST_TAIL===\n1 1 100 0 driver 0 started\n"
        f"===HIST_RC===\n{hist_rc}\n"
        f"===ARGS===\npid Arguments\n{args_lines}\n"
        f"===SECPOL===\n{sec_txt}\n"
        f"===SECPOL_RC===\n{sec_rc}\n"
    )


def test_observe_parsers_and_regressions():
    job = verify_job.load_job(VALID_JOB)

    # Clean HELD + matching PID + matching speed + 91 ok, 0 FAIL
    rc, rep = verify_job.evaluate_observe_output(_make_observe_blob(), "root@test", job=job, secure=True, allow_held=True)
    check(rc == 0 and rep["verdict"] == "HELD" and rep["running_job_match"], "valid HELD secure observation passes")

    # 10 FAIL must NOT match "0 FAIL"
    rc, rep = verify_job.evaluate_observe_output(
        _make_observe_blob(sec_txt="81 ok, 10 FAIL", sec_rc=0), "root@test", job=job, secure=True, allow_held=True
    )
    check(rc == 1 and rep["verdict"] == "REJECT", "10 FAIL is rejected even if rc=0")

    # Non-zero secpol rc rejected
    rc, rep = verify_job.evaluate_observe_output(
        _make_observe_blob(sec_txt="91 ok, 0 FAIL", sec_rc=1), "root@test", job=job, secure=True, allow_held=True
    )
    check(rc == 1 and rep["verdict"] == "REJECT", "nonzero surgbot-check.sh rc is rejected")

    # Unreadable /dev/history must NOT pass hist_ok
    rc, rep = verify_job.evaluate_observe_output(
        _make_observe_blob(hist_head="cat: /dev/history: Permission denied", hist_rc=1),
        "root@test", job=job, secure=False, allow_held=True,
    )
    check(rc == 2 and rep["verdict"] == "UNVERIFIED", "unreadable /dev/history returns UNVERIFIED")

    # Missing hold line must NOT default to LIVE
    rc, rep = verify_job.evaluate_observe_output(
        _make_observe_blob(arm_hold=None), "root@test", job=job, secure=False, allow_held=True
    )
    check(rc == 2 and rep["verdict"] == "UNVERIFIED", "missing hold line returns UNVERIFIED")

    # Missing -V speed must NOT silently match
    rc, rep = verify_job.evaluate_observe_output(
        _make_observe_blob(args_lines="   101 /proc/boot/armctl -C 130,-50,130,50,40,90"),
        "root@test", job=job, secure=False, allow_held=True,
    )
    check(rc == 2 and rep["running_job_match"] is False, "omitted -V speed does not silently match")

    # Mismatched controller PID must NOT match another armctl instance
    rc, rep = verify_job.evaluate_observe_output(
        _make_observe_blob(args_lines="   999 /proc/boot/armctl -C 130,-50,130,50,40,90 -V 20"),
        "root@test", job=job, secure=False, allow_held=True,
    )
    check(rc == 2 and rep["running_job_match"] is False, "mismatched armctl PID is caught")


if __name__ == "__main__":
    test_parse_arm_conf()
    test_valid_and_rogue_examples()
    test_schema_edge_cases()
    test_calibration_and_grip_quantization()
    test_intermediate_segment_violation()
    test_observe_parsers_and_regressions()
    print("verify_job_test: all passed")
