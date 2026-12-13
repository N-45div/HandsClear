/* rearm_test.c - replay board frames without a serial port or QNX. */
#include <stdio.h>

#include "rearm.h"

static int fails;
static sb_rearm_t r;
static sbp_status_t s;
static const uint32_t need = SB_HOLD_REARM;
static const uint32_t stop = SB_HOLD_REARM | SB_HOLD_ESTOP;

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

static int frame(uint32_t hold, int down)
{
    s.seq = (uint16_t)(s.seq + 1);
    s.btn = down ? SBP_BTN_B : 0;
    return sb_rearm_frame(&r, &s, hold, 1);
}

static void neutral(int n)
{
    memset(s.joy, 0, sizeof(s.joy));
    for (int i = 0; i < n; i++) {
        if (frame(need, 0) != SB_WAIT) fails++;
    }
}

int main(void)
{
    s.seq = 65520;
    neutral(29);
    for (int i = 0; i < 100; i++) sb_rearm_frame(&r, &s, need, 1);
    check(r.neutral == 29 && frame(need, 1) == SB_WAIT, "duplicates do not count, uint16 wrap does");
    sb_rearm_reset(&r);
    neutral(30);
    s.joy[2] = 300;
    s.joy[3] = -300;
    check(frame(need, 1) == SB_REARM, "fresh press after 30 frames tolerates tilt of B");
    for (int i = 0; i < 4; i++) {
        neutral(30);
        s.joy[i] = i < 2 ? (i & 1 ? -80 : 80) : 301;
        frame(need, 0);
        neutral(29);
        check(frame(need, 1) == SB_WAIT, "deflection of one axis restarts neutral");
        neutral(30);
        s.joy[i] = i < 2 ? -80 : 301;
        check(frame(need, 1) == SB_WAIT, "axis outside press tolerance");
    }
    /* A real stick tilts before its button closes. */
    neutral(30);
    s.joy[3] = 200;
    for (int i = 0; i < SB_REARM_TILT; i++) {
        if (frame(need, 0) != SB_WAIT) fails++;
    }
    check(frame(need, 1) == SB_REARM, "short tilt of B before the click still re-arms");
    neutral(30);
    s.joy[3] = 200;
    for (int i = 0; i <= SB_REARM_TILT; i++) frame(need, 0);
    check(frame(need, 1) == SB_WAIT, "B leaned on for longer restarts neutral");
    neutral(29);
    s.joy[2] = 100;
    frame(need, 0);
    s.joy[2] = 0;
    check(frame(need, 1) == SB_WAIT, "tilt is not allowed before both sticks were centred");
    neutral(30);
    s.seq++;
    check(frame(need, 1) == SB_WAIT, "missing frame invalidates press");
    neutral(30);
    frame(need | SB_HOLD_SAFETY, 0);
    check(frame(need, 1) == SB_WAIT, "SAFETY resets neutral");
    neutral(30);
    sb_rearm_frame(&r, &s, need, 0);
    check(frame(need, 1) == SB_WAIT, "lost controller resets neutral even between frames");
    neutral(30);
    frame(need | SB_HOLD_LINK, 1);
    for (int i = 0; i < 50; i++) {
        if (frame(need, 1) != SB_WAIT) fails++;
    }
    check(frame(need, 0) == SB_WAIT && frame(need, 1) == SB_REARM,
          "press held across link recovery needs release and a new edge");

    s.flags = SBP_F_LATCHED | SBP_F_ESTOP;
    frame(stop, 0);
    check(frame(stop, 1) == SB_WAIT, "open switch blocks reset");
    s.flags = SBP_F_LATCHED;
    check(frame(stop, 1) == SB_WAIT, "held B cannot reset when switch closes");
    frame(stop, 0);
    check(frame(stop, 1) == SB_RESET_ESTOP && frame(stop, 1) == SB_WAIT,
          "one fresh reset request while latched");
    s.flags = 0;
    check(frame(need, 1) == SB_WAIT, "reset press cannot re-arm");
    neutral(30);
    check(frame(need, 1) == SB_REARM, "second press re-arms");
    neutral(30);
    check(frame(stop, 1) == SB_WAIT && frame(stop, 0) == SB_WAIT &&
          frame(stop, 1) == SB_RESET_ESTOP, "software E-stop needs its own fresh press");
    neutral(1);
    check(frame(need, 1) == SB_WAIT, "reset discards the previous neutral run");

    sb_board_t b = { 0 };
    const char *line = "S,65535,4294967295,900,450,1420,900,0,0,0,0,0,64,0,0";
    check(!sb_board_parse(line, strlen(line), &s) && s.ms == UINT32_MAX &&
          sb_board_frame(&b, &s) && !b.hold, "full board clock, WAITING before first move");
    b.sent_move = 1;
    check(!sb_board_frame(&b, &s) && b.hold == SB_HOLD_LINK,
          "repeat cannot refresh link but WAITING after J is a fault");
    s.seq = 0;
    s.ms = 9;
    s.flags = SBP_F_HOLD;
    check(sb_board_frame(&b, &s) && !b.hold, "clock wrap is not a reboot");
    s.ms = 1;
    check(sb_board_frame(&b, &s) && b.hold == SB_HOLD_LINK, "reboot with same sequence");
    s.seq++;
    s.flags = SBP_F_LINK | SBP_F_LATCHED;
    check(sb_board_frame(&b, &s) && b.hold == (SB_HOLD_LINK | SB_HOLD_ESTOP),
          "simultaneous link loss and board E-stop");
    s.flags = 0;
    check(!sb_board_frame(&b, &s) && b.hold, "repeat cannot clear a fault");
    s.seq++;
    s.flags = SBP_F_LOCAL;
    check(sb_board_frame(&b, &s) && b.hold == SB_HOLD_LINK, "local jog needs acknowledgement");
    s.seq++;
    s.flags = SBP_F_UNKNOWN;
    check(sb_board_frame(&b, &s) && b.hold == SB_HOLD_LINK, "unknown pose blocks start");
    s.seq++;
    s.flags = SBP_F_CLAMPED;
    check(sb_board_frame(&b, &s) && b.hold == SB_HOLD_LINK, "servo clamp stops motion");

    /* The pose generation: the controller drops its old step whenever it moves. */
    sb_board_t g = { 0 };
    sbp_status_t f = { .seq = 1, .ms = 100 };
    sb_board_frame(&g, &f);
    uint32_t gen = g.gen;
    check(gen == 1, "the first frame of a board is a new pose");
    f.seq++;
    f.ms += 10;
    sb_board_frame(&g, &f);
    check(g.gen == gen, "ordinary frames keep it");
    sb_board_lost(&g);
    check(g.gen == gen + 1 && g.hold == SB_HOLD_LINK, "a gap in the frames makes a new one");
    gen = g.gen;
    f.seq++;
    f.ms += 2000;
    sb_board_frame(&g, &f);
    check(g.gen == gen && !g.hold, "the frame that ends the gap is a normal one");
    f.seq++;
    f.ms = 5;
    sb_board_frame(&g, &f);
    check(g.gen == gen + 1, "a reboot between two frames makes a new one");
    gen = g.gen;
    f.seq++;
    f.ms += 10;
    sb_board_frame(&g, &f);
    f.seq++;
    f.ms += 10;
    f.flags = SBP_F_LINK;
    sb_board_frame(&g, &f);
    check(g.gen == gen + 1, "a lost link reported by the board makes a new one");
    gen = g.gen;
    f.seq++;
    f.flags = SBP_F_LINK | SBP_F_UNKNOWN;
    sb_board_frame(&g, &f);
    check(g.gen == gen + 1, "and so does an unknown pose, also while the link was already lost");
    gen = g.gen;
    f.seq++;
    sb_board_frame(&g, &f);
    check(g.gen == gen, "but not every frame while it stays unknown");

    /* Which frames are fresh: two random numbers, each answered exactly, in order. */
    sb_answer_t a;
    sb_answer_flush(&a, 1000, 2000);
    check(sb_answer_number(&a) == 1000, "H carries the first number");
    check(!sb_answer_frame(&a, 900) && !sb_answer_frame(&a, 930) && !sb_answer_frame(&a, 2000) &&
          sb_answer_number(&a) == 1000, "old numbers, and the second one too early, do not count");
    check(!sb_answer_frame(&a, 1000) && sb_answer_number(&a) == 2000, "the exact first answer asks for the second");
    check(!sb_answer_frame(&a, 1000) && !sb_answer_frame(&a, 1001), "which is not the first again, nor a number next to it");
    check(sb_answer_frame(&a, 2000) == 2 && sb_answer_frame(&a, 2001) == 1 && sb_answer_frame(&a, 7) == 1,
          "after the exact second answer frames count, whatever number they carry");
    sb_answer_flush(&a, 5, 5);
    check(!sb_answer_frame(&a, 5) && sb_answer_number(&a) != 5, "the second number differs from the first");
    /* Astra's stream: 31 frames that the board answered an earlier run (numbers 900 to 930), then
     * neutral, then B held. Whatever number the driver starts with, it must not start the arm. */
    int started = 0, control = 0;
    for (uint32_t first = 0; first <= 65536; first++) {
        int count_all = first == 65536;        /* the control: every frame taken as good */
        sb_answer_flush(&a, (uint16_t)first, 40000);
        sb_rearm_reset(&r);
        memset(s.joy, 0, sizeof(s.joy));
        for (int k = 0; k < 80; k++) {
            uint16_t num = (uint16_t)(900 + (k < 31 ? k : 30));
            int ans = count_all ? 1 : sb_answer_frame(&a, num);
            if (ans == 2) sb_rearm_reset(&r);
            if (!ans) continue;
            if (frame(need, k >= 70) == SB_REARM) {
                if (count_all) control++; else started++;
            }
        }
    }
    check(control == 1, "(that stream does start the arm when every frame is believed)");
    check(started == 0, "all 65536 first numbers against an old stream of 31 frames: no start");
    /* B held since before the reply: no press until it was seen released after it. */
    sb_rearm_reset(&r);
    s.joy[0] = s.joy[1] = s.joy[2] = s.joy[3] = 0;
    neutral(40);
    sb_rearm_reset(&r);                      /* what the driver does with the first reply */
    check(frame(need, 1) == SB_WAIT && frame(need, 1) == SB_WAIT, "B held across the reply starts nothing");
    neutral(30);
    check(frame(need, 1) == SB_REARM, "and a new press after it does");
    printf("%s\n", fails ? "REARM TEST FAILED" : "rearm test passed");
    return fails ? 1 : 0;
}
