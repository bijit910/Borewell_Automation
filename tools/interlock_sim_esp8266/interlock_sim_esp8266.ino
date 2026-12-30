/*
 * ESP8266 (NodeMCU) - HMI simulator for esp32_interlock.ino
 * ---------------------------------------------------------
 * Sends what you type in the serial monitor to the ESP32, in the same format
 * as the Waveshare HMI (9600 baud, repeated every 5 s).
 *
 *   NodeMCU D6  -> ESP32 D33
 *   NodeMCU GND -> ESP32 GND
 *
 * Serial monitor, 115200 baud:
 *   1        relay 1 interlocked (1..5)
 *   1,2,4    several relays interlocked
 *   0        no interlock (green lamp)
 *   X        no flowmeter data (everything off)
 * Text is sent as typed, so wrong values can be used to test that the ESP32
 * ignores them.
 */

#include <SoftwareSerial.h>

static const uint8_t  TX_PIN    = D6;
static const uint32_t RESEND_MS = 5000;     // same as the HMI

SoftwareSerial link;
String   current;                           // "" = nothing sent yet
uint32_t lastSentMs = 0;

void sendCurrent()
{
  link.print(current + "\r\n");
  lastSentMs = millis();
}

void setup()
{
  Serial.begin(115200);
  link.begin(9600, SWSERIAL_8N1, -1, TX_PIN);   // TX only
  Serial.println("\nHMI simulator ready. Type 1..5 (e.g. 1,2,4), 0 or X");
}

void loop()
{
  if (Serial.available())
  {
    // Returns at newline, or after 1 s if the monitor sends no line ending.
    String line = Serial.readStringUntil('\n');
    line.replace(" ", "");
    line.trim();
    line.toUpperCase();
    if (line.length())
    {
      current = line;
      sendCurrent();
      Serial.println("Sent: " + current);
    }
  }

  if (current.length() && millis() - lastSentMs >= RESEND_MS)
    sendCurrent();
}
