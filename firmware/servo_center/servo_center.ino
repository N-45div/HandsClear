/*
 * servo_center.ino - set a servo to its middle (90 degrees) before assembly,
 * and check that it moves. ESP32 / ESP32-S3, Arduino core 3.x, no libraries.
 *
 * Wiring (one servo at a time):
 *   servo brown  -> adapter GND  AND  ESP32 GND   (grounds must be shared)
 *   servo red    -> adapter +5V                   (NOT the ESP32 5V/3V3 pin)
 *   servo yellow -> ESP32 GPIO SERVO_PIN    (orange on some servos)
 *
 * Open Serial Monitor at 115200 baud. The servo goes to 90 and stays there.
 *   c = center (90)   a = 45   b = 135   s = slow sweep 0..180..90
 * Then fit the horn with the arm joint in its neutral position, unplug,
 * and do the next servo.
 */

const int SERVO_PIN = 21;   // free on most ESP32-S3 boards; change if needed
const int PWM_BITS  = 14;   // 50 Hz, 14-bit -> 20000 us / 16384 steps

void writeAngle(int deg)
{
    deg = constrain(deg, 0, 180);
    int us = map(deg, 0, 180, 500, 2500);              // MG90S / SG90 range
    uint32_t duty = (uint32_t)us * ((1u << PWM_BITS) - 1) / 20000u;
    ledcWrite(SERVO_PIN, duty);
    Serial.printf("angle %d deg (%d us)\n", deg, us);
}

void setup()
{
    Serial.begin(115200);
    delay(300);
    ledcAttach(SERVO_PIN, 50, PWM_BITS);
    writeAngle(90);
    Serial.println("servo_center: holding 90. Keys: c=90 a=45 b=135 s=sweep");
}

void loop()
{
    if (!Serial.available()) {
        return;
    }
    char k = Serial.read();
    if (k == 'c') writeAngle(90);
    if (k == 'a') writeAngle(45);
    if (k == 'b') writeAngle(135);
    if (k == 's') {
        for (int d = 90; d <= 180; d += 2) { writeAngle(d); delay(15); }
        for (int d = 180; d >= 0; d -= 2)  { writeAngle(d); delay(15); }
        for (int d = 0; d <= 90; d += 2)   { writeAngle(d); delay(15); }
    }
}
