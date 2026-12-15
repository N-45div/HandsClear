/*
 * surgbot_arm.ino - ESP32-S3 arm board for SurgBot.
 *
 * The QNX controller does all the maths. This board is the arm's hands and
 * the surgeon's console: it drives the four MG90S servos to the angles QNX
 * sends, reads the two joysticks and the E-stop, and reports everything back
 * every 10 ms. Protocol: sbproto.h / docs/protocol.md.
 *
 * Safety that stays on the board, whatever the host does:
 *   - E-stop (normally-closed switch to GND on GPIO40). Open or a broken
 *     wire freezes the servos at once and latches until the switch is
 *     closed again AND the host sends R.
 *   - Link watchdog: no valid J or H line for 100 ms freezes the servos.
 *   - After a boot, a lost link, an E-stop or local jog, J lines are ignored
 *     until the host has sent H. H shows that the host knows the arm is held,
 *     so a link that comes back never restarts a movement by itself.
 *     The same for local jog: L starts a session only just after an H, and the
 *     sticks move nothing until every stick button has been seen released.
 *   - After any reset the board does not know where the arm is. PWM stays off
 *     until the host sends P, and then the servos come up one at a time at
 *     the rest pose, with the arm standing there. Nothing here can see servo
 *     power, and nothing can see a stalled servo: the arm has no position sensors.
 *   - Hard limits per servo, so a bad target can never drive into the frame.
 *   - Slew limit: a servo moves at most 250 deg/s, so no target makes it jump.
 * "Freeze" keeps the PWM on at the current angle: the servos hold the arm
 * instead of letting it drop.
 *
 * Board: ESP32-S3 N16R8 camera board, connected through its native USB port:
 *   arduino-cli compile --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=16M
 * (without CDCOnBoot=cdc, Serial goes to the other port, marked COM).
 */
#include "sbproto.h"

/* ---- pins (docs/wiring.svg) ---- */
/* base, shoulder, elbow, gripper: as wired on the real arm (2026-12-10). */
static const int SERVO_PIN[SBP_NSERVO] = { 42, 41, 47, 21 };
static const int JOY_PIN[4] = { 1, 2, 14, 3 };   /* A x, A y, B x, B y */
static const int BTN_PIN[2] = { 38, 39 };        /* A SW (clutch), B SW */
static const int ESTOP_PIN = 40;
static const int LED_PIN = 48;

static const int SLEW_STEP = 25;     /* tenths per 10 ms tick = 250 deg/s */
static const int JOG_STEP = 2;       /* local jog at full stick = 20 deg/s, button held */
/* Local jog stays within this window around HOME (the rest pose), tenths of a degree. The window
 * does not follow the arm, so several sessions cannot add up. An arm that stands outside it
 * already may only move back towards it. With the sample lengths (55, 110, 120 mm) the jaws are
 * 37 mm over the table at the worst corner of the window: shoulder 30 degrees forward, elbow
 * 40 degrees down (see host/tests/armlink_test.py). */
static const int16_t JOG_SPAN[SBP_NSERVO] = { 500, 300, 400, 400 };
static const uint32_t PARK_STEP_MS = 400;   /* one servo comes up per step */
static const int JOY_DEAD = 130;     /* of 1000 (covers KY-023 spring backlash) */
static const int JOY_CENTER_TOL = 500;    /* ADC counts around mid-scale */
static const int ESTOP_CLEAR_TICKS = 5;   /* switch must be closed 50 ms */

/* ---- state ---- */
static int16_t out[SBP_NSERVO];      /* angle on the PWM pins now */
static int16_t jtarget[SBP_NSERVO];  /* last J target (clamped) */
static int joy_center[4];
static int16_t joy[4];
static uint32_t btn, btn_prev_raw;

static bool unknown = true;          /* no pose: PWM off until the host sends P */
static int park_stage;               /* 0 idle; else the servo to bring up next, plus 1 */
static uint32_t park_at;
static int16_t jog_lo[SBP_NSERVO], jog_hi[SBP_NSERVO];
static bool need_h = true;           /* J lines are ignored until an H */
static bool waiting = true;          /* no H or J accepted since boot */
static bool link_lost;               /* watchdog expired; cleared by H */
static bool hold;                    /* host sent H */
static bool latched;                 /* E-stop latched */
static bool estop_open;              /* switch open right now (debounced release) */
static int estop_closed_ticks;
static bool local_mode;
static bool jog_ok;                  /* an H came just now: one jog session may start */
static bool jog_armed;               /* all stick buttons were seen released in this session */
static bool clamped;
static uint32_t last_rx_ms;          /* last valid J or H */
static uint16_t jseq, status_seq, bad_lines;

static char rx[SBP_LINE_MAX];
static size_t rx_len;
static bool rx_overflow;

/* ---- servos ---- */
static bool servo_write(int i, int16_t deg10)
{
    uint32_t us = 500 + (uint32_t)deg10 * 2000 / 1800;   /* 0..180 deg -> 500..2500 us */
    uint32_t duty = us * ((1u << 14) - 1) / 20000;          /* 14-bit at 50 Hz */
    return ledcWrite(SERVO_PIN[i], duty);
}

/* A PWM call failed: the outputs are no longer known. Take every signal away,
 * stop, and need a park. A servo with no signal goes limp, but none keeps a
 * signal that nobody controls. */
static void pwm_fault(void)
{
    for (int i = 0; i < SBP_NSERVO; i++) {
        ledcDetach(SERVO_PIN[i]);
        pinMode(SERVO_PIN[i], OUTPUT);
        digitalWrite(SERVO_PIN[i], LOW);
    }
    jog_ok = local_mode = false;
    unknown = true;
    latched = true;
    need_h = true;
    park_stage = 0;
}

/* After P the servos come up one at a time at the rest pose, so that a servo
 * that is already powered never moves more than one joint at once. */
static void park_tick(uint32_t now)
{
    if (!park_stage) {
        return;
    }
    if (latched || estop_open) {
        park_stage = 0;
        return;
    }
    if ((int32_t)(now - park_at) < 0) {
        return;
    }
    int i = park_stage - 1;
    out[i] = jtarget[i] = HOME[i];
    if (!ledcAttach(SERVO_PIN[i], 50, 14) || !servo_write(i, out[i])) {
        pwm_fault();
        return;
    }
    park_at = now + PARK_STEP_MS;
    if (++park_stage > SBP_NSERVO) {
        park_stage = 0;
        unknown = false;
    }
}

static int16_t clamp_servo(int i, long v, bool *hit)
{
    if (v < LIM_LO[i]) { *hit = true; return LIM_LO[i]; }
    if (v > LIM_HI[i]) { *hit = true; return LIM_HI[i]; }
    return (int16_t)v;
}

/* ---- output lines ---- */
static void send_line(char *buf, size_t len)
{
    size_t n = sbp_finish(buf, len, SBP_LINE_MAX);
    if (n) {
        Serial.write((const uint8_t *)buf, n);
    }
}

static void send_info(void)
{
    char b[SBP_LINE_MAX];
    int n = snprintf(b, sizeof b, "I,surgbot_arm,%d", SBP_VERSION);
    for (int i = 0; i < SBP_NSERVO; i++) {
        n += snprintf(b + n, sizeof b - n, ",%d,%d", LIM_LO[i], LIM_HI[i]);
    }
    send_line(b, (size_t)n);
}

static uint32_t flags_now(void)
{
    uint32_t f = 0;
    if (unknown) f |= SBP_F_UNKNOWN;
    if (estop_open) f |= SBP_F_ESTOP;
    if (latched) f |= SBP_F_LATCHED;
    if (link_lost && !local_mode) f |= SBP_F_LINK;
    if (local_mode) f |= SBP_F_LOCAL;
    if (clamped) f |= SBP_F_CLAMPED;
    if (hold) f |= SBP_F_HOLD;
    if (waiting) f |= SBP_F_WAITING;
    return f;
}

static void send_status(uint32_t now, uint32_t flags)
{
    char b[SBP_LINE_MAX];
    int n = snprintf(b, sizeof b, "S,%u,%lu,%d,%d,%d,%d,%d,%d,%d,%d,%lu,%lu,%u,%u",
                     status_seq++, (unsigned long)now, out[0], out[1], out[2], out[3],
                     joy[0], joy[1], joy[2], joy[3], (unsigned long)btn,
                     (unsigned long)flags, jseq, bad_lines);
    send_line(b, (size_t)n);
}

/* ---- input lines ---- */
static void freeze(void)
{
    for (int i = 0; i < SBP_NSERVO; i++) {
        jtarget[i] = out[i];
    }
}

static void handle_line(const char *line, size_t len)
{
    if (len > 0 && line[len - 1] == '\r') {
        len--;
    }
    if (len == 0) {
        return;
    }
    int body = sbp_check(line, len);
    /* Single-letter commands may be typed by hand without a checksum.
     * J always needs one: it is the only line that moves the arm. */
    if (body < 0 && len == 1 && strchr("?HRL", line[0])) {
        body = 1;
    }
    if (body < 0) {
        bad_lines++;
        return;
    }
    uint32_t now = millis();

    /* A cold board has no way to find out where the shafts are. Only the
     * owner can confirm the empty, parked pose. H, R and J cannot do it. */
    if (unknown && line[0] != '?') {
        if (body == 1 && line[0] == 'P' && !latched && digitalRead(ESTOP_PIN) == LOW &&
            !park_stage) {
            park_stage = 1;
            park_at = now;
        } else if (body == 1 && line[0] == 'R' && !estop_open) {
            latched = false;
        }
        return;
    }
    switch (line[0]) {
    case 'J': {
        long v[1 + SBP_NSERVO];
        if (sbp_ints(line, (size_t)body, v, 1 + SBP_NSERVO) != 1 + SBP_NSERVO) {
            bad_lines++;
            return;
        }
        if (need_h || latched) {
            return;            /* the host has not acknowledged the stop yet */
        }
        bool hit = false;
        for (int i = 0; i < SBP_NSERVO; i++) {
            jtarget[i] = clamp_servo(i, v[1 + i], &hit);
        }
        clamped = hit;
        jseq = (uint16_t)v[0];
        jog_ok = false;
        hold = false;
        last_rx_ms = now;
        break;
    }
    case 'H':
        {
            long v[1];
            if (body > 1 && sbp_ints(line, (size_t)body, v, 1) == 1) {
                jseq = (uint16_t)v[0];      /* proves this status followed that H */
            }
        }
        hold = true;
        local_mode = false;
        clamped = waiting = link_lost = false;
        need_h = latched;     /* an H before R cannot acknowledge a reset */
        jog_ok = !latched;
        freeze();
        last_rx_ms = now;
        break;
    case 'R':
        if (!estop_open) {
            latched = false;
            freeze();
        }
        send_status(now, flags_now());
        break;
    case 'L':
        if (!latched) {
            if (!local_mode) {
                if (!jog_ok) {
                    break;          /* not after a lost link: the host must send H first */
                }
                jog_ok = false;
                jog_armed = false;
                local_mode = true;
                need_h = true;
                hold = false;
                freeze();
                for (int i = 0; i < SBP_NSERVO; i++) {
                    int lo = HOME[i] - JOG_SPAN[i], hi = HOME[i] + JOG_SPAN[i];
                    if (lo < LIM_LO[i]) lo = LIM_LO[i];
                    if (hi > LIM_HI[i]) hi = LIM_HI[i];
                    /* outside the window already: only the way back is free */
                    jog_lo[i] = (int16_t)(out[i] < lo ? out[i] : lo);
                    jog_hi[i] = (int16_t)(out[i] > hi ? out[i] : hi);
                }
            }
            last_rx_ms = now;       /* the host must keep sending L */
        }
        break;
    case '?':
        send_info();
        break;
    default:
        bad_lines++;
        break;
    }
}

static void poll_serial(void)
{
    while (Serial.available() > 0) {
        char c = (char)Serial.read();
        if (c == '\n') {
            if (rx_overflow) {
                bad_lines++;
            } else {
                handle_line(rx, rx_len);
            }
            rx_len = 0;
            rx_overflow = false;
        } else if (rx_len < sizeof rx - 1) {
            rx[rx_len++] = c;
        } else {
            rx_overflow = true;
        }
    }
}

/* ---- 10 ms tick ---- */
static void read_inputs(void)
{
    /* E-stop first. Open contact (HIGH with the pull-up) or a cut wire stops
     * the arm on the very first sample; closing it again must be stable for
     * 50 ms before R is accepted. */
    if (digitalRead(ESTOP_PIN) == HIGH) {
        estop_open = true;
        latched = true;
        local_mode = false;
        jog_ok = false;
        need_h = true;
        estop_closed_ticks = 0;
    } else if (estop_open && ++estop_closed_ticks >= ESTOP_CLEAR_TICKS) {
        estop_open = false;
    }

    /* Buttons, active low, two equal samples in a row. */
    uint32_t raw = 0;
    for (int i = 0; i < 2; i++) {
        if (digitalRead(BTN_PIN[i]) == LOW) {
            raw |= 1u << i;
        }
    }
    btn = (raw & btn_prev_raw) | (btn & (raw | btn_prev_raw));
    btn_prev_raw = raw;

    for (int i = 0; i < 4; i++) {
        long v = ((long)analogRead(JOY_PIN[i]) - joy_center[i]) * 1000 / 2047;
        if (v > -JOY_DEAD && v < JOY_DEAD) v = 0;
        if (v > 1000) v = 1000;
        if (v < -1000) v = -1000;
        joy[i] = (int16_t)v;
    }
}

static void move_servos(uint32_t flags)
{
    if (unknown) {
        return;                  /* some servos have no PWM yet */
    }
    if (latched || ((need_h || (flags & SBP_F_HOLD)) && !local_mode)) {
        freeze();
    } else if (local_mode) {
        /* Jog: A x -> base, A y -> shoulder, B y -> elbow, B x -> gripper,
         * only while a stick button is held, and only inside the window around HOME. */
        static const int MAP[SBP_NSERVO] = { 0, 1, 3, 2 };
        bool hit = false;
        if (!btn) {
            jog_armed = true;
        }
        for (int i = 0; i < SBP_NSERVO && btn && jog_armed; i++) {
            long step = (long)joy[MAP[i]] * JOG_STEP / 1000;
            long t = (long)jtarget[i] + step;
            if (t < jog_lo[i]) { t = jog_lo[i]; hit = true; }
            if (t > jog_hi[i]) { t = jog_hi[i]; hit = true; }
            jtarget[i] = (int16_t)t;
        }
        clamped = hit;
    }

    for (int i = 0; i < SBP_NSERVO; i++) {
        int d = jtarget[i] - out[i];
        if (d > SLEW_STEP) d = SLEW_STEP;
        if (d < -SLEW_STEP) d = -SLEW_STEP;
        if (d) {
            out[i] = (int16_t)(out[i] + d);
            if (!servo_write(i, out[i])) {
                pwm_fault();
                return;
            }
        }
    }
}

static void show_led(uint32_t now, uint32_t flags)
{
    static uint32_t last = 0xFFFFFFFFu;
    bool blink = (now / 250) & 1;
    uint32_t rgb;
    if (latched)                    rgb = 0x200000;                   /* red */
    else if (flags & SBP_F_LINK)    rgb = blink ? 0x200000 : 0;       /* red blink */
    else if (local_mode)            rgb = 0x181000;                   /* yellow */
    else if (flags & (SBP_F_WAITING | SBP_F_HOLD)) rgb = 0x000020;    /* blue */
    else                            rgb = 0x002000;                   /* green */
    if (rgb != last) {
        rgbLedWrite(LED_PIN, (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
        last = rgb;
    }
}

void setup()
{
    Serial.setTxBufferSize(1024);
    Serial.begin(SBP_BAUD);

    pinMode(ESTOP_PIN, INPUT_PULLUP);
    for (int i = 0; i < 2; i++) {
        pinMode(BTN_PIN[i], INPUT_PULLUP);
    }
    analogReadResolution(12);
    for (int i = 0; i < 4; i++) {
        analogSetPinAttenuation(JOY_PIN[i], ADC_11db);
    }

    /* Joystick centres: hands off the sticks while the board boots. */
    for (int i = 0; i < 4; i++) {
        long sum = 0;
        for (int k = 0; k < 64; k++) {
            sum += analogRead(JOY_PIN[i]);
        }
        joy_center[i] = (int)(sum / 64);
        /* Far off the middle: the stick was being pushed, or is not wired.
         * Do not learn that as the centre; it then reads as deflected, and
         * a deflected stick cannot re-arm the arm. */
        if (joy_center[i] < 2048 - JOY_CENTER_TOL || joy_center[i] > 2048 + JOY_CENTER_TOL) {
            joy_center[i] = 2048;
        }
    }

    /* After any reset the board knows nothing about the arm: no PWM until the
     * host sends P. A reset also needs an explicit switch reset (R). */
    unknown = need_h = waiting = true;
    latched = esp_reset_reason() != ESP_RST_POWERON;
    hold = link_lost = local_mode = clamped = jog_ok = jog_armed = false;
    park_stage = 0;
    rx_len = 0;
    rx_overflow = false;
    status_seq = jseq = 0;
    for (int i = 0; i < SBP_NSERVO; i++) {
        out[i] = jtarget[i] = HOME[i];
    }

    send_info();
}

void loop()
{
    static uint32_t next = millis();
    /* A late J must not refresh the watchdog before it has fired. */
    if ((local_mode || !need_h) && millis() - last_rx_ms > SBP_LINK_MS) {
        local_mode = false;
        jog_ok = false;
        link_lost = need_h = true;
        freeze();
    }
    poll_serial();

    uint32_t now = millis();
    if ((int32_t)(now - next) < 0) {
        return;
    }
    next += SBP_STATUS_MS;
    if ((int32_t)(now - next) > 5 * SBP_STATUS_MS) {
        next = now + SBP_STATUS_MS;    /* fell far behind: resync, don't burst */
    }

    read_inputs();
    park_tick(now);
    uint32_t flags = flags_now();
    move_servos(flags);
    flags = flags_now();
    show_led(now, flags);
    send_status(now, flags);
}
