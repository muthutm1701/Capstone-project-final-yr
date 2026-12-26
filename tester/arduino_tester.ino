/*
 * arduino_tester.ino - power-cut tester for the NUCLEO-F446RE (handoff Phase 6).
 *
 * Hardware (verify every pin against your modules and UM1724 before wiring):
 *   RELAY_PIN (D7) -> relay module IN. Relay contacts + INA219 shunt in series
 *                     across the NUCLEO's JP6 (IDD) pins, jumper removed, so only
 *                     the MCU loses power; ST-LINK and its COM port stay alive.
 *                     Wire through COM + NC: relay idle = MCU powered.
 *   INA219         -> A4 (SDA), A5 (SCL), 5V, GND. Address 0x40 (A0/A1 open).
 *   TRACE_PIN (D2) <- STM32 PA8 (Arduino D7 on the NUCLEO): high while the
 *                     STM32 erases/programs flash. Optional, for ARM mode.
 *                     3.3 V into a 5 V Uno is marginal (VIH ~3.0 V): use a
 *                     74HCT buffer if it is unreliable.
 *   GND            -> NUCLEO GND (common ground is required).
 *
 * Serial 115200, one command per line, every command answers one line:
 *   PING             -> PONG
 *   ON / OFF         -> OK ON / OK OFF          (power the MCU / cut it)
 *   PULSE <ms>       -> OK PULSE <ms>           (OFF, wait, ON)
 *   ARM <delay_us>   -> ARMED, later CUT <us>   (cut <delay_us> after the next
 *                                                 rising edge on TRACE_PIN)
 *   DISARM           -> OK DISARM
 *   READ             -> V=<mV> I=<uA> P=<uW> E=<uJ> T=<ms since RESETE>
 *   RESETE           -> OK RESETE               (zero the energy integral)
 */
#include <Wire.h>

#define RELAY_PIN      7
#define TRACE_PIN      2          /* must be an external-interrupt pin on the Uno */
#define CUT_LEVEL      LOW        /* pin level that energises the relay = cuts power.
                                     Most 5 V relay modules are active-LOW. */
#define INA219_ADDR    0x40
#define SHUNT_MILLIOHM 100        /* the common INA219 breakout uses a 0.1 ohm shunt */

static bool     powered = true;
static volatile bool     edge_seen = false;
static volatile uint32_t edge_us = 0;
static bool     armed = false;
static uint32_t arm_delay_us = 0;

static double   energy_uj = 0;     /* integral of P dt since RESETE */
static uint32_t energy_t0_ms = 0;
static uint32_t last_sample_us = 0;
static long     last_mv = 0, last_ua = 0;

static void power(bool on)
{
    digitalWrite(RELAY_PIN, on ? !CUT_LEVEL : CUT_LEVEL);
    powered = on;
}

static void on_trace_edge()
{
    if (!edge_seen) {
        edge_us = micros();
        edge_seen = true;
    }
}

static int16_t ina_read(uint8_t reg)
{
    Wire.beginTransmission(INA219_ADDR);
    Wire.write(reg);
    if (Wire.endTransmission() != 0)
        return 0;
    Wire.requestFrom((uint8_t)INA219_ADDR, (uint8_t)2);
    if (Wire.available() < 2)
        return 0;
    uint16_t v = (uint16_t)Wire.read() << 8;
    v |= (uint16_t)Wire.read();
    return (int16_t)v;
}

/* INA219 registers (TI datasheet): 0x01 shunt voltage, LSB 10 uV (signed);
 * 0x02 bus voltage, bits 15..3, LSB 4 mV. Current = Vshunt / Rshunt. */
static void ina_sample()
{
    long shunt_10uv = ina_read(0x01);
    long bus_mv = ((uint16_t)ina_read(0x02) >> 3) * 4L;
    last_ua = shunt_10uv * 10L * 1000L / SHUNT_MILLIOHM;   /* uV / mohm = mA*1000 = uA */
    last_mv = bus_mv;
}

void setup()
{
    pinMode(RELAY_PIN, OUTPUT);
    power(true);
    pinMode(TRACE_PIN, INPUT);
    Serial.begin(115200);
    Wire.begin();
    Wire.beginTransmission(INA219_ADDR);           /* config: 32 V range, +-320 mV, */
    Wire.write(0x00);                              /* 12-bit, continuous (0x399F)   */
    Wire.write(0x39);
    Wire.write(0x9F);
    Wire.endTransmission();
    energy_t0_ms = millis();
    last_sample_us = micros();
    Serial.println(F("TESTER READY"));
}

static void handle(String cmd)
{
    cmd.trim();
    if (cmd == "PING") {
        Serial.println(F("PONG"));
    } else if (cmd == "ON") {
        power(true);
        Serial.println(F("OK ON"));
    } else if (cmd == "OFF") {
        power(false);
        Serial.println(F("OK OFF"));
    } else if (cmd.startsWith("PULSE ")) {
        long ms = cmd.substring(6).toInt();
        power(false);
        delay(ms);
        power(true);
        Serial.print(F("OK PULSE "));
        Serial.println(ms);
    } else if (cmd.startsWith("ARM ")) {
        arm_delay_us = (uint32_t)cmd.substring(4).toInt();
        noInterrupts();
        edge_seen = false;
        interrupts();
        armed = true;
        attachInterrupt(digitalPinToInterrupt(TRACE_PIN), on_trace_edge, RISING);
        Serial.println(F("ARMED"));
    } else if (cmd == "DISARM") {
        armed = false;
        detachInterrupt(digitalPinToInterrupt(TRACE_PIN));
        Serial.println(F("OK DISARM"));
    } else if (cmd == "READ") {
        Serial.print(F("V="));  Serial.print(last_mv);
        Serial.print(F(" I=")); Serial.print(last_ua);
        Serial.print(F(" P=")); Serial.print(last_mv * last_ua / 1000L);
        Serial.print(F(" E=")); Serial.print((long)energy_uj);
        Serial.print(F(" T=")); Serial.println(millis() - energy_t0_ms);
    } else if (cmd == "RESETE") {
        energy_uj = 0;
        energy_t0_ms = millis();
        Serial.println(F("OK RESETE"));
    } else if (cmd.length()) {
        Serial.print(F("ERR unknown command: "));
        Serial.println(cmd);
    }
}

void loop()
{
    static String line;

    /* triggered cut: TRACE_PIN rose, wait the requested delay, then cut */
    if (armed && edge_seen && (uint32_t)(micros() - edge_us) >= arm_delay_us) {
        power(false);
        armed = false;
        detachInterrupt(digitalPinToInterrupt(TRACE_PIN));
        Serial.print(F("CUT "));
        Serial.println(micros() - edge_us);
    }

    /* energy integration, about every 2 ms */
    uint32_t now = micros();
    if ((uint32_t)(now - last_sample_us) >= 2000u) {
        ina_sample();
        double dt_s = (now - last_sample_us) / 1e6;
        energy_uj += (double)last_mv * (double)last_ua / 1000.0 * dt_s;  /* uW * s = uJ */
        last_sample_us = now;
    }

    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\n') {
            handle(line);
            line = "";
        } else if (c != '\r' && line.length() < 40) {
            line += c;
        }
    }
}
