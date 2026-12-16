/*
 * ESP8266 interlock relay driver (threshold-code receiver)
 * --------------------------------------------------------
 * Waveshare ESP32-S3 GPIO6 (TX) -> ESP8266 D3 / GPIO0 (software RX)
 * Common GND                     -> ESP8266 GND
 *
 * Pin map (NodeMCU):
 *   D0 = relay 1   D1 = relay 2   D2 = relay 3   D4 = relay 4   D5 = relay 5
 *   Same sketch on both panels:
 *     relay   1    2    3    4    5
 *     Panel 1 FM1  FM2  FM3  FM4  (D5 unused)
 *     Panel 2 FM5  FM6  FM7  FM8  FM9
 *   D3 = data from Waveshare HMI (input)
 *   D7 = RED pilot lamp relay  (any flowmeter in interlock)
 *   D8 = GREEN pilot lamp relay (no flowmeter in interlock)
 *
 * All outputs drive LOW-LEVEL-TRIGGER relay modules: LOW = relay ON.
 * A flowmeter relay is switched ON while that flowmeter is over its limit.
 * Until the first code arrives every relay and both lamps stay OFF.
 *
 * Boot-strap pins - check the hardware:
 *   D3/GPIO0 and D4/GPIO2 must be HIGH at power-up (idle UART line / relay
 *   input are high, so this is normally fine).
 *   D8/GPIO15 must be LOW at power-up. If the relay module's input pulls D8
 *   high the ESP8266 will not boot; drive that relay through a transistor
 *   or move the green lamp to another pin.
 *
 * Received line (one per change, repeated every 5 s):
 *     "X"       no flowmeter data -> every relay and both lamps OFF
 *     "0"       no interlock      -> all FM relays + red OFF, green ON
 *     "1,2,4"   these relays interlocked -> their relays + red ON, green OFF
 *
 * Hardware Serial (Serial) stays on the USB serial monitor @ 115200.
 */

#include <Arduino.h>
#include <SoftwareSerial.h>

static const uint8_t  WAVESHARE_RX_PIN = D3;   // GPIO0
static const uint32_t WAVESHARE_BAUD   = 9600;

static const uint8_t NUM_RELAYS = 5;           // Panel 1 never sends 5
static const uint8_t FM_RELAY_PIN[5] = {D0, D1, D2, D4, D5};
static const uint8_t RED_LAMP_PIN   = D7;
static const uint8_t GREEN_LAMP_PIN = D8;

#define RELAY_ON  LOW                          // low-level trigger relays
#define RELAY_OFF HIGH

// RX only: -1 deliberately leaves the software-UART TX side unused.
SoftwareSerial waveshareSerial(WAVESHARE_RX_PIN, -1);
String inputLine;
String lastLine;

static void setOutput(uint8_t pin, bool on)
{
  digitalWrite(pin, on ? RELAY_ON : RELAY_OFF);
}

// line = "0" or comma separated FM IDs. Bad line -> false, outputs unchanged.
bool applyLine(const String &line)
{
  if (line == "X")
  {
    for (uint8_t i = 0; i < NUM_RELAYS; ++i)
      setOutput(FM_RELAY_PIN[i], false);
    setOutput(RED_LAMP_PIN, false);
    setOutput(GREEN_LAMP_PIN, false);
    Serial.println("[RELAY] no flowmeter data: all off");
    return true;
  }

  bool on[5] = {false};
  bool anyIssue = false;
  if (line != "0")
  {
    int start = 0;
    while (start <= (int)line.length())
    {
      int comma = line.indexOf(',', start);
      if (comma < 0) comma = line.length();
      String part = line.substring(start, comma);
      long idx = part.toInt() - 1;
      if (part.length() == 0 || idx < 0 || idx >= NUM_RELAYS)
        return false;
      on[idx] = anyIssue = true;
      start = comma + 1;
    }
  }
  for (uint8_t i = 0; i < NUM_RELAYS; ++i)
    setOutput(FM_RELAY_PIN[i], on[i]);
  setOutput(RED_LAMP_PIN, anyIssue);
  setOutput(GREEN_LAMP_PIN, !anyIssue);
  Serial.printf("[RELAY] interlocked: %s\n", anyIssue ? line.c_str() : "none");
  return true;
}

void processLine()
{
  inputLine.trim();
  String line = inputLine;
  inputLine = "";
  // The HMI repeats the current line periodically; act only on changes.
  if (line.length() == 0 || line == lastLine)
    return;
  if (applyLine(line))
    lastLine = line;
  else
    Serial.printf("[RX] Bad line ignored: %s\n", line.c_str());
}

void setup()
{
  // Write the OFF level before switching to output so no relay clicks at boot.
  for (uint8_t i = 0; i < NUM_RELAYS; ++i)
  {
    digitalWrite(FM_RELAY_PIN[i], RELAY_OFF);
    pinMode(FM_RELAY_PIN[i], OUTPUT);
  }
  digitalWrite(RED_LAMP_PIN, RELAY_OFF);
  pinMode(RED_LAMP_PIN, OUTPUT);
  digitalWrite(GREEN_LAMP_PIN, RELAY_OFF);
  pinMode(GREEN_LAMP_PIN, OUTPUT);

  Serial.begin(115200);
  delay(300);

  waveshareSerial.begin(WAVESHARE_BAUD, SWSERIAL_8N1, WAVESHARE_RX_PIN, -1, false);

  Serial.println();
  Serial.printf("ESP8266 interlock relay driver ready (%u relays)\n",
                (unsigned)NUM_RELAYS);
  Serial.println("Input: Waveshare GPIO6 -> D3/GPIO0 software RX @ 9600");
}

void loop()
{
  while (waveshareSerial.available())
  {
    char c = (char)waveshareSerial.read();

    if (c == '\r')
      continue;

    if (c == '\n')
    {
      processLine();
    }
    else if (isDigit(c) || c == ',' || c == 'X')
    {
      inputLine += c;
      if (inputLine.length() > 16)
        inputLine = "";
    }
    else
    {
      inputLine = "";   // noise: drop the partial line
    }
  }
}
