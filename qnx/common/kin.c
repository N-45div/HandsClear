/* kin.c - arm kinematics, tremor filter and no-go zone. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kin.h"

#define DEG(x) ((float)((x) * M_PI / 180.0))

void sb_geom_default(sb_geom_t *g)
{
    /* Bench Robotics mini arm. Lengths are estimates from photos until the
     * assembled arm is measured; limits are the servo's +-60 deg around the
     * build pose (servo 90 deg), the safe default until the real range is
     * tested on the hardware. */
    g->base_h = 55.0f;
    g->l1 = 110.0f;
    g->l2 = 120.0f;
    g->qmin[0] = DEG(-70);  g->qmax[0] = DEG(70);
    g->qmin[1] = DEG(30);   g->qmax[1] = DEG(150);
    g->qmin[2] = DEG(-150); g->qmax[2] = DEG(-30);
    g->z_min = 5.0f;
}

int sb_numbers(const char *s, float *v, int n)
{
    if (!s) return -1;
    for (int i = 0; i < n; i++) {
        char *end;
        v[i] = strtof(s, &end);
        if (end == s || !isfinite(v[i]) || *end != (i + 1 == n ? '\0' : ',')) return -1;
        s = end + 1;
    }
    return 0;
}

int sb_geom_load(sb_geom_t *g)
{
    sb_geom_default(g);
    const char *links = getenv("SB_LINKS"), *limits = getenv("SB_LIMITS");
    if (!links && !limits) return 0;
    float v[6];
    if (sb_numbers(links, v, 3) || v[0] <= 0 || v[1] <= 0 || v[2] <= 0 ||
        v[0] > 1000 || v[1] > 1000 || v[2] > 1000) {
        fprintf(stderr, "arm.conf: SB_LINKS needs three positive lengths in mm (up to 1000)\n");
        return -1;
    }
    g->base_h = v[0];
    g->l1 = v[1];
    g->l2 = v[2];
    if (sb_numbers(limits, v, 6)) {
        fprintf(stderr, "arm.conf: SB_LIMITS needs low,high for base, shoulder and elbow\n");
        return -1;
    }
    for (int i = 0; i < SB_NJ; i++) {
        float lo = v[2*i], hi = v[2*i+1];
        if (lo >= hi || lo < -180 || hi > 180 || (i == 2 && hi > 0)) {
            fprintf(stderr, "arm.conf: joint limits %.2f to %.2f degrees are not allowed (low below high, within 180, elbow at most 0)\n", lo, hi);
            return -1;
        }
        g->qmin[i] = DEG(lo);
        g->qmax[i] = DEG(hi);
    }
    return 0;
}

void sb_fk(const sb_geom_t *g, const float q[SB_NJ], float tip[3])
{
    float a1 = q[1];
    float a2 = q[1] + q[2];
    float r = g->l1 * cosf(a1) + g->l2 * cosf(a2);
    float z = g->base_h + g->l1 * sinf(a1) + g->l2 * sinf(a2);
    tip[0] = r * cosf(q[0]);
    tip[1] = r * sinf(q[0]);
    tip[2] = z;
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

int sb_ik(const sb_geom_t *g, const float tip[3], float q[SB_NJ])
{
    int clamped = 0;
    float x = tip[0], y = tip[1], z = tip[2];

    if (z < g->z_min) {
        z = g->z_min;
        clamped = 1;
    }

    float r = sqrtf(x * x + y * y);
    float q0 = atan2f(y, x);

    /* Two-link planar problem in the arm's vertical plane. */
    float wr = r;
    float wz = z - g->base_h;

    float d2 = wr * wr + wz * wz;
    float D = (d2 - g->l1 * g->l1 - g->l2 * g->l2) / (2.0f * g->l1 * g->l2);
    if (D > 1.0f)  { D = 1.0f;  clamped = 1; }
    if (D < -1.0f) { D = -1.0f; clamped = 1; }

    float q2 = -acosf(D);   /* elbow-up solution */
    float q2c = clampf(q2, g->qmin[2], g->qmax[2]);
    if (q2c != q2) {
        clamped = 1;
        q2 = q2c;   /* aim the shoulder for the elbow angle we can actually reach */
    }
    float q1 = atan2f(wz, wr) - atan2f(g->l2 * sinf(q2), g->l1 + g->l2 * cosf(q2));

    float out[SB_NJ] = { q0, q1, q2 };
    for (int i = 0; i < SB_NJ; i++) {
        float c = clampf(out[i], g->qmin[i], g->qmax[i]);
        if (c != out[i]) {
            clamped = 1;
        }
        q[i] = c;
    }
    return clamped;
}

int sb_seg_ok(const sb_geom_t *g, const float a[3], const float b[3], int samples, float bad[3])
{
    float q[SB_NJ], p[3];
    for (int k = 0; k <= samples; k++) {
        for (int j = 0; j < 3; j++) {
            p[j] = a[j] + (b[j] - a[j]) * ((float)k / (float)samples);
        }
        if (sb_ik(g, p, q)) {
            memcpy(bad, p, sizeof(p));
            return -1;
        }
    }
    return 0;
}

int sb_way_ok(const sb_geom_t *g, const float tip[3], float x, float y, float high,
              int samples, float bad[3])
{
    float zl = tip[2] > high ? tip[2] : high;
    float up[3] = { tip[0], tip[1], zl }, over[3] = { x, y, zl }, down[3] = { x, y, high };
    return sb_seg_ok(g, tip, up, samples, bad) || sb_seg_ok(g, up, over, samples, bad) ||
           sb_seg_ok(g, over, down, samples, bad) ? -1 : 0;
}

void sb_lpf_init(sb_lpf3_t *f, double fc_hz, double fs_hz, const float init[3])
{
    double K = tan(M_PI * fc_hz / fs_hz);
    double norm = 1.0 / (1.0 + M_SQRT2 * K + K * K);
    f->b0 = K * K * norm;
    f->b1 = 2.0 * f->b0;
    f->b2 = f->b0;
    f->a1 = 2.0 * (K * K - 1.0) * norm;
    f->a2 = (1.0 - M_SQRT2 * K + K * K) * norm;
    sb_lpf_reset(f, init);
}

void sb_lpf_reset(sb_lpf3_t *f, const float init[3])
{
    for (int i = 0; i < 3; i++) {
        f->x1[i] = f->x2[i] = f->y1[i] = f->y2[i] = init[i];
    }
}

void sb_lpf_step(sb_lpf3_t *f, const float in[3], float out[3])
{
    for (int i = 0; i < 3; i++) {
        double x0 = in[i];
        double y0 = f->b0 * x0 + f->b1 * f->x1[i] + f->b2 * f->x2[i]
                  - f->a1 * f->y1[i] - f->a2 * f->y2[i];
        f->x2[i] = f->x1[i];
        f->x1[i] = x0;
        f->y2[i] = f->y1[i];
        f->y1[i] = y0;
        out[i] = (float)y0;
    }
}

int sb_nogo_apply(const float center[3], float radius, float p[3])
{
    float d[3] = { p[0] - center[0], p[1] - center[1], p[2] - center[2] };
    float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (dist >= radius) {
        return 0;
    }
    if (dist < 1e-6f) {
        /* Exactly at the centre: push straight up. */
        d[0] = 0.0f; d[1] = 0.0f; d[2] = 1.0f;
        dist = 1.0f;
    }
    for (int i = 0; i < 3; i++) {
        p[i] = center[i] + d[i] * (radius / dist);
    }
    return 1;
}

static float dot(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static float delta(const float a[3], const float b[3], float d[3])
{
    for (int i = 0; i < 3; i++) d[i] = a[i] - b[i];
    return sqrtf(dot(d, d));
}

int sb_tip_step(const sb_geom_t *g, const float center[3], float radius,
                const float target[3], float step, float joint_step,
                float q[SB_NJ], float tip[3], float excess[3])
{
    float goal[3], next[3], want[SB_NJ], d[3], normal[3];
    memcpy(goal, target, sizeof(goal));
    int hit = sb_nogo_apply(center, radius, goal);
    memset(excess, 0, 3 * sizeof(float));
    if (sb_ik(g, goal, want)) {
        float reachable[3];
        sb_fk(g, want, reachable);
        delta(goal, reachable, excess);
        memcpy(goal, reachable, sizeof(goal));
    }

    sb_fk(g, q, tip);
    float dist = delta(tip, center, normal);
    float len = delta(goal, tip, d);
    if (len < 1e-5f) return hit;
    /* Bound the chord even for a very large -V or a very small sphere. */
    if (radius > 0) step = fminf(step, 0.1f * radius);
    float scale = fminf(1.0f, step / len);
    for (int i = 0; i < 3; i++) next[i] = tip[i] + scale * d[i];
    if (sb_nogo_apply(center, radius, next)) {
        hit = 1;
        if (dist < radius + 0.001f && dist > 1e-5f) {
            /* Follow the tangent. Head-on there is no preferred side. */
            float k = dot(d, normal) / (dist * dist);
            for (int i = 0; i < 3; i++) d[i] -= k * normal[i];
            if (dot(d, d) < 1e-6f) {
                int axis = fabsf(normal[2]) < 0.9f * dist ? 2 : 1;
                k = normal[axis] / (dist * dist);
                for (int i = 0; i < 3; i++) d[i] = (i == axis) - k * normal[i];
            }
            scale = fminf(step, len) / sqrtf(dot(d, d));
            for (int i = 0; i < 3; i++) next[i] = tip[i] + scale * d[i];
            sb_nogo_apply(center, radius, next);
        }
    }

    sb_ik(g, next, want);
    scale = 1.0f;
    for (int i = 0; i < SB_NJ; i++) {
        float change = fabsf(want[i] - q[i]);
        if (change > joint_step) scale = fminf(scale, joint_step / change);
    }
    /* Joint limits can undo a Cartesian projection. Check the actual
     * command and its chord, backing off to the last safe pose if needed. */
    for (int tries = 0; tries < 12; tries++, scale *= 0.5f) {
        float cmd[SB_NJ], actual[3], closest[3];
        for (int i = 0; i < SB_NJ; i++) cmd[i] = q[i] + scale * (want[i] - q[i]);
        sb_fk(g, cmd, actual);
        float moved = delta(actual, tip, d);
        if (moved > step + 0.0001f) continue;
        float t = moved > 0 ? clampf(-dot(normal, d) / dot(d, d), 0, 1) : 0;
        for (int i = 0; i < 3; i++) closest[i] = normal[i] + t * d[i];
        if (sqrtf(dot(closest, closest)) < fminf(dist, radius - 0.01f)) {
            hit = 1;
            continue;
        }
        memcpy(q, cmd, sizeof(cmd));
        memcpy(tip, actual, sizeof(actual));
        break;
    }
    return hit;
}

void sb_keep_pose(const sb_geom_t *g, const sb_joints_t *meas, sb_joints_t *cmd, float tip[3])
{
    *cmd = *meas;
    sb_fk(g, meas->q, tip);
}
