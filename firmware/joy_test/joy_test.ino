/*
 * joy_test.ino - check a joystick module on the ESP32-S3 before the real firmware.
 * Arduino core 3.x, no libraries. Prints the stick 10 times a second.
 *
 * Wiring (joystick A, female-female jumpers):
 *   GND  -> ESP32 GND
 *   +5V  -> ESP32 3V3   (NOT 5V: ESP32 pins take 3.3 V max)
 *   VRx  -> GPIO1       VRy -> GPIO2       SW -> GPIO38
 *
 * Joystick B: move VRx to GPIO14, VRy to GPIO3, SW to GPIO39 and change
 * the three pin numbers below (or flash as-is and swap the wires).
 *
 * Expected: about 1800-2100 at rest, near 0 and 4095 at the ends,
 * SW reads 1 normally and 0 while the stick is pressed down.
 */

const int PIN_X  = 1;
const int PIN_Y  = 2;
const int PIN_SW = 38;

void setup()
{
    Serial.begin(115200);
    delay(300);
    analogReadResolution(12);                 // 0..4095
    analogSetAttenuation(ADC_11db);           // full 0..3.3 V range
    pinMode(PIN_SW, INPUT_PULLUP);            // switch pulls to GND when pressed
    Serial.println("joy_test: move the stick, press it down");
}

void loop()
{
    int x  = analogRead(PIN_X);
    int y  = analogRead(PIN_Y);
    int sw = digitalRead(PIN_SW);
    Serial.printf("X %4d   Y %4d   SW %d%s\n", x, y, sw, sw ? "" : "  <- pressed");
    delay(100);
}
