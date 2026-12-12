/*
 * sbproto.h - serial protocol between the QNX controller (devarm) and the
 * ESP32-S3 arm board. Header-only plain C, shared by both sides:
 *
 *   firmware/surgbot_arm/surgbot_arm.ino   (Arduino, C++)
 *   qnx/devarm/devarm.c                    (QNX, C11)
 *
 * Every message is one ASCII line:   <body>*HH\n
 * HH is the XOR of all body bytes as two upper-case hex digits. Text lines
 * keep the link readable in any serial monitor; the checksum stops a
 * corrupted line from ever moving a servo. Full description: docs/protocol.md
 *
 *   host -> arm
 *     J,<seq>,<s1>,<s2>,<s3>,<s4>   servo targets, tenths of a degree (0..1800)
 *     H[,<seq>]                      hold: freeze the servos where they are. A seq is
 *                                    echoed in jseq, like the seq of a J
 *     L                              local jog, only right after an H: while L keeps
 *                                    coming, a held button lets the sticks move the
 *                                    servos a little, once all buttons were released
 *     R                              resume after an E-stop (switch released)
 *     P*HH                           the arm stands empty at HOME: bring the servos up, one by one
 *     ?                              print the I line
 *
 *   arm -> host, every 10 ms
 *     S,<seq>,<ms>,<a1>,<a2>,<a3>,<a4>,<ax>,<ay>,<bx>,<by>,<btn>,<flags>,<jseq>,<bad>
 *       a1..a4   servo angles being output now (tenths of a degree, slewed)
 *       ax..by   joysticks, -1000..1000, centre calibrated at boot
 *       btn      SBP_BTN_* bits
 *       flags    SBP_F_* bits
 *       jseq     seq of the last J (or numbered H) accepted
 *       bad      lines dropped for a bad checksum or format (wraps at 65536)
 *
 *   arm -> host, at boot and on '?'
 *     I,surgbot_arm,<proto>,<lo1>,<hi1>,<lo2>,<hi2>,<lo3>,<hi3>,<lo4>,<hi4>
 */
#ifndef SBPROTO_H
#define SBPROTO_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SBP_VERSION     1
#define SBP_BAUD        115200     /* QEMU's 16550 UART tops out here */
#define SBP_NSERVO      4          /* base, shoulder, elbow, gripper */
#define SBP_LINE_MAX    96         /* longest line incl. "*HH\n" */
#define SBP_STATUS_MS   10         /* arm sends S every 10 ms */
#define SBP_LINK_MS     100        /* no valid J for this long -> link lost */

/* btn bits */
#define SBP_BTN_A       0x1u       /* joystick A button: clutch */
#define SBP_BTN_B       0x2u       /* joystick B button */

/* flags bits */
#define SBP_F_ESTOP     0x01u      /* E-stop switch is open right now */
#define SBP_F_LATCHED   0x02u      /* E-stop latched, waiting for R */
#define SBP_F_LINK      0x04u      /* J and H stopped for SBP_LINK_MS; cleared by H */
#define SBP_F_LOCAL     0x08u      /* local jog mode */
#define SBP_F_CLAMPED   0x10u      /* last J target hit a servo limit */
#define SBP_F_HOLD      0x20u      /* host sent H */
#define SBP_F_WAITING   0x40u      /* no H since boot: J is ignored */

#define SBP_F_UNKNOWN   0x80u      /* no pose: after any reset, or a PWM fault. PWM off until P */

/* Servo travel on this board, tenths of a degree. */
static const int16_t LIM_LO[SBP_NSERVO] = { 200, 100, 600, 300 };
static const int16_t LIM_HI[SBP_NSERVO] = { 1600, 1300, 1780, 1500 };
/* Rest pose: upper arm vertical, forearm level (measured 2026-12-10). The only
 * pose the board takes on after a park. */
static const int16_t HOME[SBP_NSERVO]   = { 900, 450, 1420, 900 };

/* XOR of n bytes. */
static inline uint8_t sbp_xor(const char *s, size_t n)
{
    uint8_t x = 0;
    for (size_t i = 0; i < n; i++) {
        x ^= (uint8_t)s[i];
    }
    return x;
}

/* Append "*HH\n" to the body in buf[0..len). Returns the new length, or 0 if
 * it does not fit in cap bytes (a terminating NUL is also written). */
static inline size_t sbp_finish(char *buf, size_t len, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    if (len + 5 > cap) {
        return 0;
    }
    uint8_t x = sbp_xor(buf, len);
    buf[len++] = '*';
    buf[len++] = hex[x >> 4];
    buf[len++] = hex[x & 0xF];
    buf[len++] = '\n';
    buf[len] = '\0';
    return len;
}

static inline int sbp_hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Check one received line (without the '\n'; a trailing '\r' is allowed).
 * Returns the body length if the checksum matches, -1 otherwise. */
static inline int sbp_check(const char *line, size_t len)
{
    if (len > 0 && line[len - 1] == '\r') {
        len--;
    }
    if (len < 4 || len >= SBP_LINE_MAX || line[len - 3] != '*') {
        return -1;
    }
    int hi = sbp_hexval(line[len - 2]), lo = sbp_hexval(line[len - 1]);
    if (hi < 0 || lo < 0) {
        return -1;
    }
    size_t body = len - 3;
    return sbp_xor(line, body) == (uint8_t)(hi * 16 + lo) ? (int)body : -1;
}

/* Parse the comma separated integers after the type letter, e.g. body
 * "J,7,900,900,900,900" -> {7,900,900,900,900}. Returns how many were read,
 * or -1 if a field is not a plain decimal integer or there are more than max.
 * The body does not need to be NUL terminated. */
static inline int sbp_ints(const char *body, size_t len, long *out, int max)
{
    int n = 0;
    size_t i = 1;                       /* skip the type letter */
    while (i < len) {
        if (body[i] != ',' || n >= max) {
            return -1;
        }
        i++;
        int neg = 0, digits = 0;
        long v = 0;
        if (i < len && body[i] == '-') {
            neg = 1;
            i++;
        }
        while (i < len && body[i] >= '0' && body[i] <= '9') {
            if (v > 99999999L) {
                return -1;              /* absurdly long number */
            }
            v = v * 10 + (body[i] - '0');
            digits++;
            i++;
        }
        if (digits == 0) {
            return -1;
        }
        out[n++] = neg ? -v : v;
    }
    return n;
}

/* Decoded S frame. */
typedef struct {
    uint32_t seq, ms;
    int16_t  servo[SBP_NSERVO];        /* tenths of a degree */
    int16_t  joy[4];                    /* ax, ay, bx, by: -1000..1000 */
    uint32_t btn, flags, jseq, bad;
} sbp_status_t;

/* Parse a checked S body. Returns 0 on success, -1 on a malformed frame. */
static inline int sbp_parse_status(const char *body, size_t len, sbp_status_t *st)
{
    long v[14];
    if (len < 1 || body[0] != 'S' || sbp_ints(body, len, v, 14) != 14) {
        return -1;
    }
    st->seq = (uint32_t)v[0];
    st->ms = (uint32_t)v[1];
    for (int i = 0; i < SBP_NSERVO; i++) {
        st->servo[i] = (int16_t)v[2 + i];
    }
    for (int i = 0; i < 4; i++) {
        st->joy[i] = (int16_t)v[6 + i];
    }
    st->btn = (uint32_t)v[10];
    st->flags = (uint32_t)v[11];
    st->jseq = (uint32_t)v[12];
    st->bad = (uint32_t)v[13];
    return 0;
}

/* Build a complete J line into buf. Returns its length, 0 if cap is short. */
static inline size_t sbp_make_j(char *buf, size_t cap, uint32_t seq,
                                const int16_t servo[SBP_NSERVO])
{
    /* Format by hand: no snprintf dependency, same output on both sides. */
    size_t n = 0;
    long vals[1 + SBP_NSERVO];
    vals[0] = (long)(seq & 0xFFFFu);
    for (int i = 0; i < SBP_NSERVO; i++) {
        vals[1 + i] = servo[i];
    }
    if (cap < 2) {
        return 0;
    }
    buf[n++] = 'J';
    for (int k = 0; k < 1 + SBP_NSERVO; k++) {
        char tmp[12];
        int t = 0;
        long v = vals[k];
        int neg = v < 0;
        unsigned long u = neg ? (unsigned long)(-v) : (unsigned long)v;
        do {
            tmp[t++] = (char)('0' + u % 10);
            u /= 10;
        } while (u && t < 11);
        if (n + 1 + (size_t)neg + (size_t)t >= cap) {
            return 0;
        }
        buf[n++] = ',';
        if (neg) {
            buf[n++] = '-';
        }
        while (t) {
            buf[n++] = tmp[--t];
        }
    }
    return sbp_finish(buf, n, cap);
}

#endif /* SBPROTO_H */
