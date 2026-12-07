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
 *   - Hard limits per servo, so a bad target can never drive into the frame.
 *   - Slew limit: a servo moves at most 250 deg/s, so no target makes it jump.
 * "Freeze" keeps the PWM on at the current angle: the servos hold the arm
 * instead of letting it drop.
 *
 * Board: ESP32-S3 N16R8 camera board.   arduino-cli fqbn esp32:esp32:esp32s3
 * Plug USB into the port marked COM (USB-serial chip). For the native USB
 * port compile with --board-options CDCOnBoot=cdc instead.
 */
#include "sbproto.h"

/* ---- pins (docs/wiring.svg) ---- */
static const int SERVO_PIN[SBP_NSERVO] = { 21, 47, 41, 42 };
static const int JOY_PIN[4] = { 1, 2, 14, 3 };   /* A x, A y, B x, B y */
static const int BTN_PIN[2] = { 38, 39 };        /* A SW (clutch), B SW */
static const int ESTOP_PIN = 40;
static const int LED_PIN = 48;

/* ---- servo limits, tenths of a degree ----
 * Provisional: +-60 deg around the build pose (90) for the arm joints, a bit
 * more for the base. Narrow them after the jog test (docs/protocol.md). */
static const int16_t LIM_LO[SBP_NSERVO] = { 200, 300, 300, 300 };
static const int16_t LIM_HI[SBP_NSERVO] = { 1600, 1500, 1500, 1500 };
static const int16_t HOME[SBP_NSERVO]   = { 900, 900, 900, 900 };   /* build pose */

static const int SLEW_STEP = 25;     /* tenths per 10 ms tick = 250 deg/s */
static const int JOG_STEP = 10;      /* local jog at full stick = 100 deg/s */
static const int JOY_DEAD = 80;      /* of 1000 */
static const int ESTOP_CLEAR_TICKS = 5;   /* switch must be closed 50 ms */

/* ---- state ---- */
static int16_t out[SBP_NSERVO];      /* angle on the PWM pins now */
static int16_t jtarget[SBP_NSERVO];  /* last J target (clamped) */
static int joy_center[4];
static int16_t joy[4];
static uint32_t btn, btn_prev_raw;

static bool got_j;                   /* any J since boot */
static bool hold;                    /* host sent H */
static bool latched;                 /* E-stop latched */
static bool estop_open;              /* switch open right now (debounced release) */
static int estop_closed_ticks;
static bool local_mode;
static bool clamped;
static uint32_t last_rx_ms;          /* last valid J or H */
static uint16_t jseq, status_seq, bad_lines;

static char rx[SBP_LINE_MAX];
static size_t rx_len;
static bool rx_overflow;

/* ---- servos ---- */
static void servo_write(int i, int16_t deg10)
{
    uint32_t us = 500 + (uint32_t)deg10 * 2000 / 1800;   /* 0..180 deg -> 500..2500 us */
    uint32_t duty = us * ((1u << 14) - 1) / 20000;          /* 14-bit at 50 Hz */
    ledcWrite(SERVO_PIN[i], duty);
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

static uint32_t flags_now(uint32_t now)
{
    uint32_t f = 0;
    if (estop_open) f |= SBP_F_ESTOP;
    if (latched) f |= SBP_F_LATCHED;
    if (got_j && !local_mode && now - last_rx_ms > SBP_LINK_MS) f |= SBP_F_LINK;
    if (local_mode) f |= SBP_F_LOCAL;
    if (clamped) f |= SBP_F_CLAMPED;
    if (hold) f |= SBP_F_HOLD;
    if (!got_j) f |= SBP_F_WAITING;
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

    switch (line[0]) {
    case 'J': {
        long v[1 + SBP_NSERVO];
        if (sbp_ints(line, (size_t)body, v, 1 + SBP_NSERVO) != 1 + SBP_NSERVO) {
            bad_lines++;
            return;
        }
        bool hit = false;
        for (int i = 0; i < SBP_NSERVO; i++) {
            jtarget[i] = clamp_servo(i, v[1 + i], &hit);
        }
        clamped = hit;
        jseq = (uint16_t)v[0];
        got_j = true;
        hold = false;
        local_mode = false;
        last_rx_ms = now;
        break;
    }
    case 'H':
        hold = true;
        freeze();
        last_rx_ms = now;
        break;
    case 'R':
        if (!estop_open) {
            latched = false;
            freeze();
        }
        send_status(now, flags_now(now));
        break;
    case 'L':
        if (!latched) {
            local_mode = true;
            hold = false;
            freeze();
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
    if (latched || ((flags & (SBP_F_LINK | SBP_F_WAITING | SBP_F_HOLD)) && !local_mode)) {
        freeze();
    } else if (local_mode) {
        /* Jog: A x -> base, A y -> shoulder, B y -> elbow, B x -> gripper. */
        static const int MAP[SBP_NSERVO] = { 0, 1, 3, 2 };
        bool hit = false;
        for (int i = 0; i < SBP_NSERVO; i++) {
            long step = (long)joy[MAP[i]] * JOG_STEP / 1000;
            jtarget[i] = clamp_servo(i, (long)jtarget[i] + step, &hit);
        }
        clamped = hit;
    }

    for (int i = 0; i < SBP_NSERVO; i++) {
        int d = jtarget[i] - out[i];
        if (d > SLEW_STEP) d = SLEW_STEP;
        if (d < -SLEW_STEP) d = -SLEW_STEP;
        if (d) {
            out[i] = (int16_t)(out[i] + d);
            servo_write(i, out[i]);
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
    }

    /* Servos start in the build pose: the arm was assembled with every
     * servo at 90 deg, so this is the one pose we know is safe. */
    for (int i = 0; i < SBP_NSERVO; i++) {
        ledcAttach(SERVO_PIN[i], 50, 14);
        out[i] = jtarget[i] = HOME[i];
        servo_write(i, out[i]);
    }

    send_info();
}

void loop()
{
    static uint32_t next = millis();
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
    uint32_t flags = flags_now(now);
    move_servos(flags);
    flags = flags_now(now);
    show_led(now, flags);
    send_status(now, flags);
}
