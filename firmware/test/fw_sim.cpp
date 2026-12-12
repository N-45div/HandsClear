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
 *                       /tmp/fw_sim_joy to move the sticks.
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
static int digitalRead(int p) { return fake_pin[p]; }
static int analogRead(int p) { return fake_adc[p]; }
static void analogReadResolution(int) {}
static void analogSetPinAttenuation(int, int) {}
static bool ledcAttach(int, int, int) { return true; }
static bool ledcWrite(int p, uint32_t d) { fake_duty[p] = d; return true; }
static void rgbLedWrite(int, uint8_t r, uint8_t g, uint8_t b)
{
    fake_led = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

struct FakeSerial {
    std::deque<char> in;
    std::string out;
    bool disconnected = false;
    int fd = -1;                    /* --pty: the pseudo-terminal master */
    void setTxBufferSize(size_t) {}
    void begin(unsigned long) {}
    size_t write(const uint8_t *b, size_t n)
    {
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
static int pty_main()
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
    send("P*50\n");     /* test fixture starts empty and parked */
    bool reset = false;
    for (;;) {
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        fake_ms = (uint32_t)((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
        fake_pin[ESTOP_PIN] = access("/tmp/fw_sim_estop", F_OK) == 0 ? HIGH : LOW;
        /* Sticks and buttons: /tmp/fw_sim_joy holds "ax ay bx by btnA btnB"
         * with sticks in -1000..1000. No file = hands off. */
        static uint32_t joy_check;
        if (fake_ms - joy_check >= 20) {
            joy_check = fake_ms;
            Serial.disconnected = access("/tmp/fw_sim_disconnect", F_OK) == 0;
            bool reboot = access("/tmp/fw_sim_reset", F_OK) == 0;
            if (reboot && !reset) {
                fake_reset = ESP_RST_SW;
                setup();
            }
            reset = reboot;
            int v[6] = { 0, 0, 0, 0, 0, 0 };
            FILE *f = fopen("/tmp/fw_sim_joy", "r");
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
        return pty_main();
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
    check((last_status().flags & SBP_F_UNKNOWN) && !fake_duty[SERVO_PIN[3]],
          "no saved pose: no PWM, even on hold, jog, reset or unconfirmed park");
    send("P*50\n");
    run(20);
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

    /* local jog */
    send("L\n");
    fake_adc[JOY_PIN[0]] = 4095;           /* A x full right */
    run(100);
    st = last_status();
    check((st.flags & SBP_F_LOCAL) && st.servo[0] > 680 && st.servo[0] <= 700 &&
          fake_led == 0x181000, "local jog: full stick moves base 10 deg in 100 ms, LED yellow");
    run(2000);
    check(last_status().servo[0] == 1600, "local jog: stops at the base limit");
    fake_adc[JOY_PIN[0]] = 2048;
    follow(50, seq, 900, 900, 900, 900);
    st = last_status();
    check((st.flags & SBP_F_LOCAL) && st.servo[0] == 1600, "local jog: J frames are ignored");
    fake_adc[JOY_PIN[0]] = 0;
    send("H\n");
    run(100);
    st = last_status();
    check(!(st.flags & SBP_F_LOCAL) && (st.flags & SBP_F_HOLD) && st.servo[0] == 1600,
          "H ends local jog: a pushed stick no longer moves the arm");
    fake_adc[JOY_PIN[0]] = 2048;

    /* resets */
    follow(400, seq, 1200, 900, 900, 1050);
    fake_reset = ESP_RST_SW;
    setup();
    follow(100, seq, 900, 900, 900, 700);
    check(out[0] == 1200 && jtarget[0] == 1200 && out[3] == 1050 && latched && !unknown,
          "warm reset: keeps the closed grip and waits for reset");
    send("H\nR\n");
    follow(50, seq, 900, 900, 900, 700);
    check(out[3] == 1050, "H before R cannot release the grip");
    kept.out[0] ^= 1;
    setup();
    check(unknown, "reset with a damaged record: no PWM");
    follow(50, seq, 1200, 900, 900, 900);
    fake_reset = ESP_RST_POWERON;
    setup();
    check(unknown, "power-on: no PWM");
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
