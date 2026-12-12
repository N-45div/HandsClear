/*
 * servo_center.ino - hold all four arm servos at their middle (90 degrees)
 * for assembly, and nudge each joint to check its range.
 * ESP32-S3, Arduino core 3.x, no libraries.
 *
 * Wiring (see docs/wiring.svg):
 *   servo brown  -> adapter GND  AND  ESP32 GND   (grounds must be shared)
 *   servo red    -> adapter +5V                   (NOT the ESP32 5V/3V3 pin)
 *   servo yellow -> ESP32 GPIO below              (orange on some servos)
 *
 *   1 base -> GPIO42   2 shoulder -> GPIO41   3 elbow -> GPIO47   4 gripper -> GPIO21
 *
 * Every servo goes to 90 at power-up and stays there. You can plug them in
 * one at a time or all together. Open Serial Monitor at 115200 baud:
 *   1..4  pick a servo         c  center it (90)
 *   +  -  move it 5 degrees    a / b  go to 45 / 135
 *   s     slow sweep 0..180..90 (only with no arm attached!)
 *   C     center all four
 */

const int  PINS[4]  = {42, 41, 47, 21};
const char *NAME[4] = {"base", "shoulder", "elbow", "gripper"};
const int  PWM_BITS = 14;   // 50 Hz, 14-bit -> 20000 us / 16384 steps

int angle[4] = {90, 90, 90, 90};
int sel = 0;

void writeAngle(int i, int deg)
{
    deg = constrain(deg, 0, 180);
    angle[i] = deg;
    int us = map(deg, 0, 180, 500, 2500);              // MG90S / SG90 range
    uint32_t duty = (uint32_t)us * ((1u << PWM_BITS) - 1) / 20000u;
    ledcWrite(PINS[i], duty);
    Serial.printf("%d %-8s %3d deg (%d us)\n", i + 1, NAME[i], deg, us);
}

void setup()
{
    Serial.begin(115200);
    delay(300);
    for (int i = 0; i < 4; i++) {
        ledcAttach(PINS[i], 50, PWM_BITS);
        writeAngle(i, 90);
    }
    Serial.println("servo_center: all at 90. Keys: 1-4 pick, c, + -, a, b, s, C");
}

void loop()
{
    if (!Serial.available()) {
        return;
    }
    char k = Serial.read();
    if (k >= '1' && k <= '4') {
        sel = k - '1';
        Serial.printf("selected %d %s (at %d)\n", sel + 1, NAME[sel], angle[sel]);
    }
    if (k == 'c') writeAngle(sel, 90);
    if (k == 'a') writeAngle(sel, 45);
    if (k == 'b') writeAngle(sel, 135);
    if (k == '+') writeAngle(sel, angle[sel] + 5);
    if (k == '-') writeAngle(sel, angle[sel] - 5);
    if (k == 'C') for (int i = 0; i < 4; i++) writeAngle(i, 90);
    if (k == 's') {
        for (int d = angle[sel]; d <= 180; d += 2) { writeAngle(sel, d); delay(15); }
        for (int d = 180; d >= 0; d -= 2)          { writeAngle(sel, d); delay(15); }
        for (int d = 0; d <= 90; d += 2)           { writeAngle(sel, d); delay(15); }
    }
}
