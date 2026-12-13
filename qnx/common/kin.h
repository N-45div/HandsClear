/* kin.h - arm kinematics, tremor filter and no-go zone (virtual fixture). */
#ifndef SB_KIN_H
#define SB_KIN_H

#include "surgbot.h"

/*
 * Bench Robotics 4-DOF mini arm: base yaw (q0), shoulder pitch (q1) and
 * elbow pitch (q2), plus a gripper that does not move the tip.
 *
 *   q0  base yaw, 0 = straight ahead (+x), positive towards +y
 *   q1  First_Arm angle above horizontal, 90 deg = straight up
 *   q2  Second_Arm angle relative to First_Arm, so the forearm's absolute
 *       pitch is q1 + q2 (build pose: q1 = 90, q2 = -90, forearm level)
 *
 * Three joints place the tip anywhere in the workspace (position only; the
 * instrument's orientation follows the forearm). All lengths in mm, angles
 * in radians. The tip is the point between the gripper jaws.
 */
typedef struct {
    float base_h;   /* table to shoulder axis */
    float l1;       /* shoulder axis to elbow axis (First_Arm) */
    float l2;       /* elbow axis to gripper tip (Second_Arm + gripper) */
    float qmin[SB_NJ];
    float qmax[SB_NJ];
    float z_min;    /* tip may not go below this (table / tissue floor) */
} sb_geom_t;

int  sb_numbers(const char *s, float *v, int n);
int  sb_geom_load(sb_geom_t *g);   /* defaults or exported arm.conf values */
void sb_geom_default(sb_geom_t *g);
void sb_fk(const sb_geom_t *g, const float q[SB_NJ], float tip[3]);
/* Elbow-up solution. Returns 0 if reachable, 1 if the target or a joint had
 * to be clamped (the arm then goes as close as it can). */
int  sb_ik(const sb_geom_t *g, const float tip[3], float q[SB_NJ]);

/* Every point of the straight way from a to b (in `samples` steps) is one the arm can be at.
 * Returns 0, or -1 and the first point that is not in bad. */
int  sb_seg_ok(const sb_geom_t *g, const float a[3], const float b[3], int samples, float bad[3]);

/* The way armctl takes after a start, from where the arm is: straight up to z (the height of
 * `tip` or `high`, whichever is more), across at that height to (x, y), then down to `high`.
 * Returns 0, or -1 and the first point that cannot be reached in bad. */
int  sb_way_ok(const sb_geom_t *g, const float tip[3], float x, float y, float high,
               int samples, float bad[3]);

/* The command that keeps the arm exactly where it is: the pose it has, the grip it has, and the
 * tip that goes with it. Nothing is computed from the tip, so no joint can move, even one that
 * stands at its limit. */
void sb_keep_pose(const sb_geom_t *g, const sb_joints_t *meas, sb_joints_t *cmd, float tip[3]);

/* Second-order Butterworth low-pass, one biquad per axis (double precision:
 * at fc/fs ~ 0.003 single precision coefficients are too coarse). */
typedef struct {
    double b0, b1, b2, a1, a2;
    double x1[3], x2[3], y1[3], y2[3];
} sb_lpf3_t;

void sb_lpf_init(sb_lpf3_t *f, double fc_hz, double fs_hz, const float init[3]);
void sb_lpf_reset(sb_lpf3_t *f, const float init[3]);
void sb_lpf_step(sb_lpf3_t *f, const float in[3], float out[3]);

/* Spherical no-go zone: pushes p onto the sphere surface if it is inside.
 * Returns 1 if p was moved. */
int sb_nogo_apply(const float center[3], float radius, float p[3]);

/* One control period. q is the previous command on entry, tip is FK(q)
 * on return. excess is the unreachable part of the hand target. */
int sb_tip_step(const sb_geom_t *g, const float center[3], float radius,
                const float target[3], float step, float joint_step,
                float q[SB_NJ], float tip[3], float excess[3]);

#endif
