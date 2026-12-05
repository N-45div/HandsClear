/* kin.h - arm kinematics, tremor filter and no-go zone (virtual fixture). */
#ifndef SB_KIN_H
#define SB_KIN_H

#include "surgbot.h"

/*
 * 4-DOF arm: base yaw (q0), then shoulder (q1), elbow (q2) and wrist (q3)
 * pitch joints in a vertical plane. q1 is measured up from horizontal,
 * q2 and q3 relative to the previous link. The tool is kept pointing
 * straight down (q1 + q2 + q3 = -90 deg), like an instrument entering tissue.
 * All lengths in mm, angles in radians.
 */
typedef struct {
    float base_h;   /* table to shoulder axis */
    float l1;       /* shoulder to elbow */
    float l2;       /* elbow to wrist */
    float l3;       /* wrist to tool tip */
    float qmin[SB_NJ];
    float qmax[SB_NJ];
    float z_min;    /* tip may not go below this (table / tissue floor) */
} sb_geom_t;

void sb_geom_default(sb_geom_t *g);
void sb_fk(const sb_geom_t *g, const float q[SB_NJ], float tip[3]);
/* Returns 0 if reachable, 1 if the target had to be clamped. */
int  sb_ik(const sb_geom_t *g, const float tip[3], float q[SB_NJ]);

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

#endif
