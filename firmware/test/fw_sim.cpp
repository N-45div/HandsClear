/*
 * fw_sim.cpp - runs the real surgbot_arm.ino on a PC against a fake board,
 * so the safety behaviour can be tested before any wiring exists.
 *
 *   g++ -std=gnu++17 -Wall -Wextra -o fw_sim firmware/test/fw_sim.cpp && ./fw_sim
 *
 * The sketch is #included unchanged; the few Arduino calls it uses are
 * replaced by the fake below (time only moves when the test says so).
 *
 *   ./fw_sim --pty      (Linux/WSL) serve the fake board on a pseudo-terminal
 *                       in real time, e.g. for host/tools/armlink.py or as the
 *                       QNX VM's second serial port. Touch /tmp/fw_sim_estop to
 *                       press the E-stop; write "ax ay bx by btnA btnB" to
 *                       /tmp/fw_sim_joy to move the sticks. With the environment variable
 *                       FW_SIM_PREFIX the files are PREFIX_estop, PREFIX_joy and so on.
 *                       --unparked: start without a pose, like a board after power-up.
 *                       If the file PREFIX_trace exists, every status line the board sends
 *                       is appended to it, so a test can look at all of them.
 */
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <deque>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- fake Arduino ---- */
#define HIGH 1
#define LOW 0
#define INPUT_PULLUP 2
#define INPUT 4
#define OUTPUT 5
#define ADC_11db 3
#define RTC_NOINIT_ATTR
enum { ESP_RST_POWERON = 1, ESP_RST_SW = 3 };
static int fake_reset = ESP_RST_POWERON;
static int esp_reset_reason() { return fake_reset; }

static uint32_t fake_ms;
static int fake_pin[64];            /* digital level per pin */
static int fake_adc[64];            /* analog value per pin */
static uint32_t fake_duty[64];
static uint32_t fake_led;

static uint32_t millis() { return fake_ms; }
static void pinMode(int, int) {}
static void digitalWrite(int p, int v) { fake_pin[p] = v; }
static int digitalRead(int p) { return fake_pin[p]; }
static int analogRead(int p) { return fake_adc[p]; }
static void analogReadResolution(int) {}
static void analogSetPinAttenuation(int, int) {}
static bool fake_attached[64];
static bool fake_pwm_fail;          /* the LEDC calls fail */
static bool ledcAttach(int p, int, int) { if (fake_pwm_fail) return false; fake_attached[p] = true; return true; }
static bool ledcDetach(int p) { fake_attached[p] = false; fake_duty[p] = 0; return true; }
static bool ledcWrite(int p, uint32_t d)
{
    if (fake_pwm_fail || !fake_attached[p]) return false;
    fake_duty[p] = d;
    return true;
}
static void rgbLedWrite(int, uint8_t r, uint8_t g, uint8_t b)
{
    fake_led = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static void trace_status(const uint8_t *b, size_t n);   /* --pty: see below */

struct FakeSerial {
    std::deque<char> in;
    std::string out;
    bool disconnected = false;
    int fd = -1;                    /* --pty: the pseudo-terminal master */
    void setTxBufferSize(size_t) {}
    void begin(unsigned long) {}
    size_t write(const uint8_t *b, size_t n)
    {
        if (fd >= 0) trace_status(b, n);    /* the board wrote it, heard or not */
        if (disconnected) return 0;
        if (fd >= 0) {
            return ::write(fd, b, n) < 0 ? 0 : n;   /* nobody listening: drop */
        }
        out.append((const char *)b, n);
        return n;
    }
    int available()
    {
        char tmp[256];
        ssize_t r;
        while (fd >= 0 && (r = ::read(fd, tmp, sizeof tmp)) > 0) {
            if (disconnected) continue;
            in.insert(in.end(), tmp, tmp + r);
        }
        return (int)in.size();
    }
    int read() { char c = in.front(); in.pop_front(); return (unsigned char)c; }
} Serial;

#include "../surgbot_arm/surgbot_arm.ino"

/* A reset: the PWM hardware is off again, then the sketch starts. */
static void reboot(int reason)
{
    memset(fake_duty, 0, sizeof fake_duty);
    memset(fake_attached, 0, sizeof fake_attached);
    fake_reset = reason;
    setup();
}

static bool all_duty_zero()
{
    for (int i = 0; i < SBP_NSERVO; i++) if (fake_duty[SERVO_PIN[i]]) return false;
    return true;
}

static uint32_t home_duty(int i)
{
    uint32_t us = 500 + (uint32_t)HOME[i] * 2000 / 1800;
    return us * ((1u << 14) - 1) / 20000;
}

/* ---- test helpers ---- */
static int fails;

static void check(bool ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

static void send(const char *s) { for (; *s; s++) Serial.in.push_back(*s); }

static void send_j(uint16_t seq, int a, int b, int c, int d)
{
    char buf[SBP_LINE_MAX];
    int16_t v[4] = { (int16_t)a, (int16_t)b, (int16_t)c, (int16_t)d };
    sbp_make_j(buf, sizeof buf, seq, v);
    send(buf);
}

/* Advance time by ms, calling loop() every millisecond like the real board. */
static void run(int ms)
{
    for (int i = 0; i < ms; i++) {
        fake_ms++;
        loop();
    }
}

/* Last S frame the board sent. */
static sbp_status_t last_status()
{
    sbp_status_t st{};
    size_t end = Serial.out.rfind("\nS,");
    size_t start = end == std::string::npos ? 0 : end + 1;
    size_t nl = Serial.out.find('\n', start);
    std::string line = Serial.out.substr(start, nl - start);
    int body = sbp_check(line.c_str(), line.size());
    if (body < 0 || sbp_parse_status(line.c_str(), (size_t)body, &st) != 0) {
        printf("      (could not parse last S line: %s)\n", line.c_str());
    }
    return st;
}

/* Follow the host for ms milliseconds, sending J every 10 ms. */
static void follow(int ms, uint16_t &seq, int a, int b, int c, int d)
{
    for (int t = 0; t < ms; t += 10) {
        send_j(seq++, a, b, c, d);
        run(10);
    }
}

/* Real-time fake board on a pty: sticks centred, E-stop closed. Pressing the
 * E-stop is simulated by touching /tmp/fw_sim_estop. */
/* The files that stand for the switch, the sticks and the cable. */
static const char *ctl(const char *name)
{
    static char path[4][200];
    static int n;
    const char *prefix = getenv("FW_SIM_PREFIX");
    char *p = path[n++ % 4];
    snprintf(p, 200, "%s%s", prefix ? prefix : "/tmp/fw_sim", name);
    return p;
}

static void trace_status(const uint8_t *b, size_t n)
{
    if (n < 2 || b[0] != 'S' || b[1] != ',' || access(ctl("_trace"), F_OK) != 0) {
        return;
    }
    FILE *f = fopen(ctl("_trace"), "a");
    if (f) {
        fwrite(b, 1, n, f);
        fclose(f);
    }
}

static int pty_main(bool parked)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m)) {
        perror("pty");
        return 1;
    }
    fcntl(m, F_SETFL, O_NONBLOCK);
    /* Raw mode, like a real UART: no echo of our own output back to us. */
    int sl = open(ptsname(m), O_RDWR | O_NOCTTY);
    termios tio;
    if (sl >= 0 && tcgetattr(sl, &tio) == 0) {
        cfmakeraw(&tio);
        tcsetattr(sl, TCSANOW, &tio);
    }
    printf("%s\n", ptsname(m));
    fflush(stdout);
    Serial.fd = m;
    for (int p : JOY_PIN) fake_adc[p] = 2048;
    fake_pin[38] = fake_pin[39] = HIGH;
    timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    setup();
    if (parked) send("P*50\n");     /* test fixture starts empty and parked */
    bool reset = false;
    for (;;) {
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        fake_ms = (uint32_t)((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
        fake_pin[ESTOP_PIN] = access(ctl("_estop"), F_OK) == 0 ? HIGH : LOW;
        /* Sticks and buttons: /tmp/fw_sim_joy holds "ax ay bx by btnA btnB"
         * with sticks in -1000..1000. No file = hands off. */
        static uint32_t joy_check;
        if (fake_ms - joy_check >= 20) {
            joy_check = fake_ms;
            Serial.disconnected = access(ctl("_disconnect"), F_OK) == 0;
            bool reboot = access(ctl("_reset"), F_OK) == 0;
            if (reboot && !reset) {
                ::reboot(ESP_RST_SW);
            }
            if (!reboot && reset && parked) {
                send("R\nP*50\n");   /* the owner runs resume and park again */
            }
            reset = reboot;
            int v[6] = { 0, 0, 0, 0, 0, 0 };
            FILE *f = fopen(ctl("_joy"), "r");
            if (f) {
                if (fscanf(f, "%d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) < 4) {
                    memset(v, 0, sizeof v);
                }
                fclose(f);
            }
            for (int k = 0; k < 4; k++) fake_adc[JOY_PIN[k]] = 2048 + v[k] * 2047 / 1000;
            fake_pin[38] = v[4] ? LOW : HIGH;
            fake_pin[39] = v[5] ? LOW : HIGH;
        }
        loop();
        usleep(500);
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--pty") == 0) {
        return pty_main(!(argc > 2 && strcmp(argv[2], "--unparked") == 0));
    }
    uint16_t seq = 1;
    for (int p : JOY_PIN) fake_adc[p] = 2048;
    fake_pin[ESTOP_PIN] = LOW;             /* NC switch closed */
    fake_pin[38] = fake_pin[39] = HIGH;    /* buttons released */

    setup();
    check(Serial.out.rfind("I,surgbot_arm,1,200,1600,", 0) == 0, "boot: I line with limits");
    run(50);
    sbp_status_t st = last_status();
    send("H\nL\nR\nP\n");
    follow(50, seq, 900, 900, 900, 700);
    check((last_status().flags & SBP_F_UNKNOWN) && all_duty_zero() && !fake_attached[SERVO_PIN[0]],
          "no pose: all four outputs off, even after hold, jog, reset or an unconfirmed park");
    send("P*51\n");
    run(PARK_STEP_MS * 5);
    check(all_duty_zero(), "a park with a bad checksum does nothing");
    fake_pin[ESTOP_PIN] = HIGH;
    send("P*50\n");
    run(PARK_STEP_MS * 5);
    check(all_duty_zero(), "a park with the stop switch open does nothing");
    fake_pin[ESTOP_PIN] = LOW;
    run(50);
    send("R\n");
    run(20);
    send("P*50\n");
    run(10);
    fake_pin[ESTOP_PIN] = HIGH;
    run(PARK_STEP_MS * 5);
    check(!fake_attached[SERVO_PIN[3]] && (last_status().flags & SBP_F_UNKNOWN),
          "the stop switch during a park ends it, and the arm stays unparked");
    fake_pin[ESTOP_PIN] = LOW;
    run(50);
    send("R\n");
    run(20);
    send("P*50\n");
    run(1);
    check(fake_attached[SERVO_PIN[0]] && !fake_attached[SERVO_PIN[1]] && (last_status().flags & SBP_F_UNKNOWN),
          "park: the first servo comes up alone");
    run(PARK_STEP_MS);
    check(fake_attached[SERVO_PIN[1]] && !fake_attached[SERVO_PIN[2]], "park: then the next, one by one");
    run(PARK_STEP_MS * 3);
    bool duties = true;
    for (int i = 0; i < SBP_NSERVO; i++) duties = duties && fake_duty[SERVO_PIN[i]] == home_duty(i);
    check(duties && !(last_status().flags & SBP_F_UNKNOWN), "park: all four servos stand at the rest pose");
    st = last_status();
    check(st.servo[0] == HOME[0] && st.servo[1] == HOME[1] && st.servo[2] == HOME[2] &&
          st.servo[3] == HOME[3], "boot: servos in the rest pose");
    check(st.flags == SBP_F_WAITING && fake_led == 0x000020, "boot: waiting for host, LED blue");
    check(st.joy[0] == 0 && st.joy[3] == 0, "boot: joystick centres calibrated to 0");

    /* nothing moves before the host has said H */
    follow(100, seq, 1000, 900, 900, 900);
    st = last_status();
    check(st.servo[0] == 900 && (st.flags & SBP_F_WAITING), "boot: J ignored until the host sends H");
    send("H\n");
    run(10);
    check(last_status().flags == SBP_F_HOLD, "boot: H accepted, held");
    {
        char h[SBP_LINE_MAX];
        int n = snprintf(h, sizeof h, "H,4242");
        sbp_finish(h, (size_t)n, sizeof h);
        send(h);
        run(10);
        check(last_status().jseq == 4242, "H with a number: the number comes back in jseq");
    }

    /* follow, with slew limit */
    send_j(seq++, 1000, 900, 900, 900);
    run(10);
    st = last_status();
    check(st.servo[0] == 925, "J: base moves 2.5 deg per 10 ms (slew limit)");
    follow(100, seq, 1000, 900, 900, 900);
    st = last_status();
    check(st.servo[0] == 1000 && st.flags == 0 && fake_led == 0x002000,
          "J: target reached, following, LED green");
    check(st.jseq == (uint32_t)(seq - 1), "J: last accepted seq reported");

    /* hard limits */
    follow(600, seq, 1800, 0, 900, 900);
    st = last_status();
    check(st.servo[0] == LIM_HI[0] && st.servo[1] == LIM_LO[1] && (st.flags & SBP_F_CLAMPED),
          "limits: 180/0 deg clamped to the servo limits, CLAMPED flag");
    follow(600, seq, 900, 900, 900, 900);

    /* checksum */
    uint16_t bad0 = last_status().bad;
    send("J,999,1500,900,900,900*00\n");
    send("J,999,1500,900,900,900\n");
    run(30);
    st = last_status();
    check(st.bad == (uint32_t)bad0 + 2 && st.jseq != 999, "bad checksum / no checksum: J dropped, counted");

    /* link watchdog */
    follow(50, seq, 1500, 900, 900, 900);
    run(120);
    int16_t at = last_status().servo[0];
    run(200);
    st = last_status();
    check((st.flags & SBP_F_LINK) && st.servo[0] == at && st.servo[0] < 1500,
          "link: no J for 100 ms -> LINK flag, servos frozen mid-move");
    follow(200, seq, 1500, 900, 900, 900);
    st = last_status();
    check((st.flags & SBP_F_LINK) && st.servo[0] == at, "link: J frames that come back do not move the arm");
    send("H\n");
    run(10);
    check(!(last_status().flags & SBP_F_LINK), "link: H acknowledges the loss");
    follow(200, seq, 1500, 900, 900, 900);
    st = last_status();
    check(st.flags == 0 && st.servo[0] == 1500, "link: the arm follows again after H");

    /* E-stop */
    fake_pin[ESTOP_PIN] = HIGH;            /* pressed (or wire cut) */
    send_j(seq++, 600, 900, 900, 900);
    run(10);
    st = last_status();
    check((st.flags & (SBP_F_ESTOP | SBP_F_LATCHED)) == (SBP_F_ESTOP | SBP_F_LATCHED) &&
          st.servo[0] == 1500 && fake_led == 0x200000,
          "estop: first sample latches, servos frozen, LED red");
    follow(100, seq, 600, 900, 900, 900);
    check(last_status().servo[0] == 1500, "estop: J frames ignored while pressed");
    send("H\n");    /* driver keeps holding even while latched */
    fake_pin[ESTOP_PIN] = LOW;             /* released */
    send("R\n");
    run(10);
    check(last_status().flags & SBP_F_LATCHED, "estop: R refused until switch closed 50 ms");
    follow(100, seq, 600, 900, 900, 900);
    st = last_status();
    check((st.flags & SBP_F_LATCHED) && !(st.flags & SBP_F_ESTOP) && st.servo[0] == 1500,
          "estop: still latched after release, arm still frozen");
    send("R\n");
    follow(100, seq, 600, 900, 900, 900);
    st = last_status();
    check(!(st.flags & SBP_F_LATCHED) && st.servo[0] == 1500, "estop: R alone does not restart the arm");
    send("H\n");
    follow(400, seq, 600, 900, 900, 900);
    st = last_status();
    check(st.flags == 0 && st.servo[0] == 600, "estop: after R and H the arm follows");

    /* hold */
    send("H\n");
    for (int t = 0; t < 100; t += 10) { send("H\n"); run(10); }
    st = last_status();
    check((st.flags & SBP_F_HOLD) && !(st.flags & SBP_F_LINK) && st.servo[0] == 600,
          "H: arm held, H lines keep the link alive");

    /* buttons */
    fake_pin[38] = LOW;
    run(30);
    check(last_status().btn == SBP_BTN_A, "button A (clutch) reported");
    fake_pin[38] = HIGH;
    run(30);

    /* local jog: the host keeps sending L, a button is held, and it stays near its start */
    auto jog = [&](int ms) { for (int t = 0; t < ms; t += 10) { send("L\n"); run(10); } };
    int16_t j0 = last_status().servo[0];
    fake_adc[JOY_PIN[0]] = 4095;           /* A x full right */
    jog(100);
    st = last_status();
    check((st.flags & SBP_F_LOCAL) && st.servo[0] == j0 && fake_led == 0x181000,
          "local jog: no button held, no movement, LED yellow");
    fake_pin[38] = LOW;
    jog(100);
    st = last_status();
    check(st.servo[0] > j0 && st.servo[0] <= j0 + 25, "local jog: a held button moves the base slowly");
    jog(5000);
    check(last_status().servo[0] == HOME[0] + JOG_SPAN[0], "local jog: stops 50 degrees from the rest pose, not from where it began");
    fake_adc[JOY_PIN[0]] = 2048;
    follow(50, seq, 900, 900, 900, 900);
    st = last_status();
    check((st.flags & SBP_F_LOCAL) && st.servo[0] == HOME[0] + JOG_SPAN[0], "local jog: J frames are ignored");
    fake_adc[JOY_PIN[0]] = 0;
    run(150);
    int16_t stopped_at = last_status().servo[0];
    run(100);
    st = last_status();
    check(!(st.flags & SBP_F_LOCAL) && (st.flags & SBP_F_LINK) && st.servo[0] == stopped_at,
          "local jog: a silent host ends it, stopped, however far the stick is pushed");
    send("H\n");
    fake_adc[JOY_PIN[0]] = 2048;
    fake_pin[38] = HIGH;
    run(30);
    send("L\n");
    run(10);
    send("H\n");
    fake_adc[JOY_PIN[0]] = 0;
    run(100);
    st = last_status();
    check(!(st.flags & SBP_F_LOCAL) && (st.flags & SBP_F_HOLD),
          "H ends local jog: a pushed stick no longer moves the arm");
    fake_adc[JOY_PIN[0]] = 2048;

    /* A jog that lost the link does not start again by itself. */
    send("H\n");
    follow(400, seq, HOME[0], 900, 900, 900);      /* back to the middle, so there is room to move */
    send("H\n");
    run(10);
    fake_pin[38] = HIGH;
    jog(50);
    check(last_status().flags & SBP_F_LOCAL, "jog after H: a new session");
    fake_pin[38] = LOW;
    fake_adc[JOY_PIN[0]] = 4095;
    j0 = last_status().servo[0];
    jog(100);
    check(last_status().servo[0] > j0, "jog: moves while a button is held");
    run(250);                                  /* the host stops for 250 ms */
    j0 = last_status().servo[0];
    jog(1000);                                 /* then goes on with L alone */
    st = last_status();
    check(!(st.flags & SBP_F_LOCAL) && (st.flags & SBP_F_LINK) && st.servo[0] == j0,
          "jog: after a lost link L alone starts nothing, button and stick held");
    send("H\n");
    run(10);
    jog(300);
    st = last_status();
    check((st.flags & SBP_F_LOCAL) && st.servo[0] == j0,
          "jog: H then L starts a session, but a button held since before moves nothing");
    fake_pin[38] = HIGH;
    jog(50);
    fake_pin[38] = LOW;
    jog(100);
    check(last_status().servo[0] > j0, "jog: moves once the buttons were seen released");
    /* The window is around HOME: more sessions do not add up. */
    jog(3000);
    check(last_status().servo[0] == HOME[0] + JOG_SPAN[0], "jog window: at its edge, 50 degrees from the rest pose");
    send("H\n");
    run(10);
    fake_pin[38] = HIGH;
    jog(50);
    fake_pin[38] = LOW;
    jog(3000);
    check(last_status().servo[0] == HOME[0] + JOG_SPAN[0], "jog window: a second session does not go further");
    /* An arm outside the window (set by the host, inside the limits) may only come back. */
    send("H\n");
    fake_adc[JOY_PIN[0]] = 2048;
    fake_pin[38] = HIGH;
    follow(400, seq, 1500, 900, 900, 900);
    send("H\n");
    run(10);
    jog(50);
    fake_adc[JOY_PIN[0]] = 4095;
    fake_pin[38] = LOW;
    jog(300);
    check(last_status().servo[0] == 1500, "jog window: outside it, a push outwards moves nothing");
    fake_adc[JOY_PIN[0]] = 0;
    jog(8000);
    check(last_status().servo[0] == HOME[0] - JOG_SPAN[0], "jog window: and a push back comes in, and on to the other edge");
    send("H\n");
    fake_adc[JOY_PIN[0]] = 2048;
    fake_pin[38] = HIGH;
    run(30);

    /* resets: after any of them the board knows nothing, and all four outputs are off */
    follow(400, seq, 1200, 900, 900, 1050);
    reboot(ESP_RST_SW);
    check(unknown && latched && all_duty_zero(), "warm reset: no pose, latched, all four outputs off");
    send("H\nL\nR\n");
    follow(50, seq, 900, 900, 900, 700);
    check(all_duty_zero(), "warm reset: hold, jog and reset cannot bring a servo up");
    send("P*50\n");
    run(PARK_STEP_MS * 5);
    check(!unknown && out[3] == HOME[3] && fake_duty[SERVO_PIN[3]] == home_duty(3),
          "warm reset: only a park brings them up, at the rest pose, not at the old pose");
    reboot(ESP_RST_POWERON);
    check(unknown && all_duty_zero(), "power-on: no pose, all four outputs off");
    send("P*50\n");
    run(PARK_STEP_MS * 5);
    check(!unknown, "power-on: parked");

    /* a PWM call fails: stop, and no pose */
    send("H\n");
    run(20);
    fake_pwm_fail = true;
    send_j(seq++, 1000, 900, 900, 900);
    run(20);
    check(unknown && latched && all_duty_zero() && !fake_attached[SERVO_PIN[0]] &&
          !fake_attached[SERVO_PIN[1]] && !fake_attached[SERVO_PIN[2]] && !fake_attached[SERVO_PIN[3]],
          "PWM failure: stop, no pose, all four outputs detached");
    fake_pwm_fail = false;
    send("R\n");
    run(20);
    send("P*50\n");
    run(PARK_STEP_MS * 5);
    check(!unknown, "PWM failure: a park starts again");
    send("H\n");

    fake_adc[JOY_PIN[0]] = 4000;
    setup();
    run(30);
    check(last_status().joy[0] > 800, "stick pushed at boot: not learned as the centre");
    fake_adc[JOY_PIN[0]] = 2048;
    setup();

    /* garbage */
    std::string junk(300, 'x');
    send(junk.c_str());
    send("\n?\n");
    run(10);
    check(Serial.out.find("\nI,surgbot_arm") != std::string::npos, "overlong line dropped, ? still answered");

    printf("%s\n", fails ? "FIRMWARE SIM FAILED" : "firmware sim passed");
    return fails ? 1 : 0;
}
