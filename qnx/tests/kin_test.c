/*
 * kin_test.c - self-test for the arm kinematics. Runs on the QNX target and,
 * with "make check", on the build machine.
 *
 *   1. build pose (servos at 90 deg) lands where the geometry says
 *   2. IK -> FK round trip over the reachable workspace is exact
 *   3. the demo start point and the no-go zone are reachable without clamping
 *   4. unreachable targets are clamped, never NaN
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "kin.h"

#define DEG(x) ((float)((x) * M_PI / 180.0))

static int fails;

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) {
        fails++;
    }
}

static float dist3(const float a[3], const float b[3])
{
    return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) +
                 (a[2] - b[2]) * (a[2] - b[2]));
}

/* Drive the same rate limiter and IK as armctl, then check FK independently. */
static int path(const sb_geom_t *g, const float center[3], float offset, int jump, int deep)
{
    float start[3] = { center[0] - 20, center[1] + offset, center[2] };
    float q[SB_NJ], prev[3], goal[3];
    if (sb_ik(g, start, q)) return 0;
    sb_fk(g, q, prev);
    int hit = 0;
    for (int k = 0; k < 1600; k++) {
        goal[0] = deep ? center[0] : jump ? center[0] + 20 : start[0] + fminf(40, k * 0.05f);
        goal[1] = start[1];
        goal[2] = start[2];
        float tip[3], excess[3], fk[3];
        hit |= sb_tip_step(g, center, 8, goal, 0.12f, 0.004f, q, tip, excess);
        sb_fk(g, q, fk);
        if (!(dist3(fk, center) >= 7.9f && dist3(prev, fk) <= 0.1201f &&
              dist3(tip, fk) < 0.001f)) return 0;
        for (int i = 0; i < 3; i++) prev[i] = fk[i];
    }
    sb_nogo_apply(center, 8, goal);
    return hit && dist3(prev, goal) < 0.1f;
}

int main(void)
{
    sb_geom_t g;
    sb_geom_default(&g);
    printf("geometry: base_h %.0f  l1 %.0f  l2 %.0f mm\n", g.base_h, g.l1, g.l2);

    /* 1. build pose: First_Arm up, Second_Arm level */
    float qb[SB_NJ] = { 0.0f, DEG(90), DEG(-90) };
    float tip[3], want[3] = { g.l2, 0.0f, g.base_h + g.l1 };
    sb_fk(&g, qb, tip);
    check(dist3(tip, want) < 0.01f, "build pose: tip at (l2, 0, base_h + l1)");

    /* 2. round trip over a grid; count reachable points */
    int n = 0, reach = 0, bad = 0;
    float worst = 0.0f;
    for (float x = 40; x <= 240; x += 10) {
        for (float y = -120; y <= 120; y += 10) {
            for (float z = 5; z <= 220; z += 10) {
                float p[3] = { x, y, z }, q[SB_NJ], back[3];
                n++;
                if (sb_ik(&g, p, q) != 0) {
                    continue;
                }
                reach++;
                sb_fk(&g, q, back);
                float e = dist3(p, back);
                if (e > worst) {
                    worst = e;
                }
                if (e > 0.05f) {
                    bad++;
                }
            }
        }
    }
    printf("      %d of %d grid points reachable, worst round-trip error %.4f mm\n",
           reach, n, worst);
    check(reach > n / 10 && bad == 0, "IK -> FK round trip within 0.05 mm");

    /* 3. demo points */
    float start[3] = { 130.0f, 0.0f, 40.0f }, nogo[3] = { 110.0f, 22.0f, 36.0f }, q[SB_NJ];
    check(sb_ik(&g, start, q) == 0, "demo start (130, 0, 40) reachable");
    printf("      joints there: base %.1f  shoulder %.1f  elbow %.1f deg\n",
           q[0] * 180 / M_PI, q[1] * 180 / M_PI, q[2] * 180 / M_PI);
    check(sb_ik(&g, nogo, q) == 0, "no-go centre (110, 22, 36) reachable");

    /* 4. out of reach / below the floor: clamped and finite */
    float far[3] = { 400.0f, 0.0f, 50.0f }, low[3] = { 120.0f, 0.0f, -30.0f };
    int c1 = sb_ik(&g, far, q);
    int finite = isfinite(q[0]) && isfinite(q[1]) && isfinite(q[2]);
    int c2 = sb_ik(&g, low, q);
    finite = finite && isfinite(q[0]) && isfinite(q[1]) && isfinite(q[2]);
    check(c1 == 1 && c2 == 1 && finite, "unreachable targets clamped, no NaN");
    for (int i = 0; i < SB_NJ; i++) {
        if (q[i] < g.qmin[i] - 1e-4f || q[i] > g.qmax[i] + 1e-4f) {
            finite = 0;
        }
    }
    check(finite, "clamped joints stay inside limits");

    /* 5. out of reach: the tip stops on the line from the shoulder towards the
     * target (it must not dip when the elbow limit is hit) */
    float worst_dir = 0.0f;
    float targets[3][3] = { { 260.0f, 0.0f, 200.0f }, { 220.0f, 40.0f, 250.0f },
                            { 150.0f, -30.0f, 300.0f } };
    for (int k = 0; k < 3; k++) {
        float tq[SB_NJ], tp[3];
        sb_ik(&g, targets[k], tq);
        sb_fk(&g, tq, tp);
        float ra = sqrtf(targets[k][0] * targets[k][0] + targets[k][1] * targets[k][1]);
        float rb = sqrtf(tp[0] * tp[0] + tp[1] * tp[1]);
        float da = atan2f(targets[k][2] - g.base_h, ra) - atan2f(tp[2] - g.base_h, rb);
        if (fabsf(da) > worst_dir) {
            worst_dir = fabsf(da);
        }
    }
    printf("      out-of-reach direction error %.2f deg\n", worst_dir * 180 / M_PI);
    check(worst_dir < DEG(0.5), "out of reach: tip points at the target, no dip");

    check(path(&g, nogo, 0, 0, 0), "straight through centre: command slides around");
    check(path(&g, nogo, 3, 0, 0), "offset crossing stays outside");
    check(path(&g, nogo, 0, 0, 1), "deep target stops at boundary");
    check(path(&g, nogo, 0, 1, 0), "jump to far side cannot cut through sphere");

    /* Numbers from arm.conf: good ones are taken, bad ones refused. */
    float v[3];
    check(sb_numbers("1.5,-2,30", v, 3) == 0 && v[0] == 1.5f && v[1] == -2 && v[2] == 30, "numbers: three read");
    check(sb_numbers("1,2", v, 3) && sb_numbers("1,2,3,4", v, 3) && sb_numbers("1,,3", v, 3) &&
          sb_numbers("1,2,x", v, 3) && sb_numbers("1,2,nan", v, 3) && sb_numbers("1,2,3 ", v, 3) &&
          sb_numbers("", v, 3) && sb_numbers(NULL, v, 3), "numbers: short, long, empty, text, nan refused");
    sb_geom_t h;
    setenv("SB_LINKS", "55,110,120", 1);
    setenv("SB_LIMITS", "-65,65,30,115,-150,-60", 1);
    check(sb_geom_load(&h) == 0 && h.l1 == 110 && fabsf(h.qmax[1] - DEG(115)) < 1e-5f, "geometry from the environment");
    setenv("SB_LIMITS", "-65,65,30,115,-150,10", 1);
    check(sb_geom_load(&h) != 0, "elbow limit above zero refused");
    setenv("SB_LIMITS", "65,-65,30,115,-150,-60", 1);
    check(sb_geom_load(&h) != 0, "low above high refused");
    setenv("SB_LIMITS", "-65,65,30,115,-150,-60", 1);
    setenv("SB_LINKS", "55,0,120", 1);
    check(sb_geom_load(&h) != 0, "link of length zero refused");
    unsetenv("SB_LINKS");
    check(sb_geom_load(&h) != 0, "limits without lengths refused");

    /* The way after a start, from where the arm is now. The sample limits and lengths. */
    setenv("SB_LINKS", "55,110,120", 1);
    setenv("SB_LIMITS", "-45,45,45,120,-125,-60", 1);
    check(sb_geom_load(&h) == 0, "sample numbers loaded");
    float badp[3], rest[3], high_pose[3], q70[SB_NJ] = { 0, DEG(90), DEG(-70) };
    float q90rest[SB_NJ] = { 0, DEG(90), DEG(-90) };
    sb_fk(&h, q90rest, rest);
    check(sb_way_ok(&h, rest, 130, 50, 90, 24, badp) == 0, "from the rest pose the way to the place is open");
    sb_fk(&h, q70, high_pose);
    check(sb_seg_ok(&h, high_pose, high_pose, 1, badp) == 0, "the pose with the elbow at -70 degrees is reachable itself");
    check(sb_way_ok(&h, high_pose, 130, 50, 90, 24, badp) != 0 && badp[2] > 150,
          "from shoulder 90 and elbow -70 the way across is refused: the elbow would pass its limit");
    float under[3] = { 130, 0, 2 };
    check(sb_way_ok(&h, under, 130, 50, 90, 24, badp) != 0, "from below the table the way is refused");

    /* A blocked way: the command is the pose the arm has. Astra's case, the elbow at its limit. */
    setenv("SB_LIMITS", "-45,45,45,120,-125,-54", 1);
    check(sb_geom_load(&h) == 0, "limits with the elbow at -54 loaded");
    sb_joints_t meas = { { 0, DEG(120), DEG(-54) }, 0.7f }, cmd;
    float tipm[3], tipc[3], ex[3];
    sb_fk(&h, meas.q, tipm);
    float nogo_far[3] = { 1000, 1000, 1000 };
    sb_keep_pose(&h, &meas, &cmd, tipc);
    check(memcmp(&cmd, &meas, sizeof(cmd)) == 0 && fabsf(tipc[0] - tipm[0]) + fabsf(tipc[2] - tipm[2]) < 1e-3f,
          "a blocked way: the command is the pose it has, no joint moves");
    float q2[SB_NJ] = { 0, DEG(120), DEG(-54) }, tip2[3];
    sb_tip_step(&h, nogo_far, 0, tipm, 1.0f, 0.001f, q2, tip2, ex);
    check(fabsf(q2[1] - meas.q[1]) + fabsf(q2[2] - meas.q[2]) > 1e-5f,
          "(computing the command from the tip would move a joint here)");

    printf("%s\n", fails ? "KIN TEST FAILED" : "kin test passed");
    return fails ? 1 : 0;
}
