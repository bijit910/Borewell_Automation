/*
 * ESP32 interlock relay driver (threshold-code receiver)
 * ------------------------------------------------------
 * ESP32 version of ESP8266/ESP8266.ino, same behaviour.
 * Board: ESP32 DevKit (ESP32-WROOM-32), "ESP32 Dev Module"
 *
 * Waveshare ESP32-S3 GPIO6 (TX) -> ESP32 D33 / GPIO33 (hardware UART2 RX)
 * Common GND                    -> ESP32 GND
 *
 * Pin map:
 *   D23 = relay 1   D22 = relay 2   D21 = relay 3   D19 = relay 4   D18 = relay 5
 *   Same sketch on both panels:
 *     relay   1    2    3    4    5
 *     Panel 1 FM1  FM2  FM3  FM4  (D18 unused)
 *     Panel 2 FM5  FM6  FM7  FM8  FM9
 *   D25 = RED pilot lamp relay   (any flowmeter in interlock)
 *   D26 = GREEN pilot lamp relay (no flowmeter in interlock)
 *   D33 = data from Waveshare HMI (input)
 *
 * All outputs drive LOW-LEVEL-TRIGGER relay modules: LOW = relay ON.
 * A flowmeter relay is switched ON while that flowmeter is over its limit.
 * Until the first code arrives every relay and both lamps stay OFF.
 * If the HMI link is lost, the outputs keep their last state.
 *
 * Received line (one per change, repeated every 5 s):
 *     "X"       no flowmeter data -> every relay and both lamps OFF
 *     "0"       no interlock      -> all FM relays + red OFF, green ON
 *     "1,2,4"   these relays interlocked -> their relays + red ON, green OFF
 *
 * Log: USB serial monitor @ 115200.
 */

#include <Arduino.h>
#include <driver/gpio.h>

static const uint8_t  WAVESHARE_RX_PIN = 33;   // D33
static const uint32_t WAVESHARE_BAUD   = 9600;

static const uint8_t NUM_RELAYS = 5;           // Panel 1 never sends 5
static const uint8_t FM_RELAY_PIN[NUM_RELAYS] = {23, 22, 21, 19, 18};
static const uint8_t RED_LAMP_PIN   = 25;
static const uint8_t GREEN_LAMP_PIN = 26;

#define RELAY_ON  LOW                          // low-level trigger relays
#define RELAY_OFF HIGH

HardwareSerial waveshareSerial(2);
String inputLine;
String lastLine;

static void setOutput(uint8_t pin, bool on)
{
  digitalWrite(pin, on ? RELAY_ON : RELAY_OFF);
}

// Loads the OFF level before the pin becomes an output, so no relay clicks at
// boot. (On the ESP32, digitalWrite() is ignored until pinMode() has run.)
static void initOutput(uint8_t pin)
{
  gpio_set_level((gpio_num_t)pin, RELAY_OFF);
  pinMode(pin, OUTPUT);
  digitalWrite(pin, RELAY_OFF);
}

// line = "X", "0" or comma separated relay numbers 1..5.
// Bad line -> false, outputs unchanged.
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

  bool on[NUM_RELAYS] = {false};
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
  for (uint8_t i = 0; i < NUM_RELAYS; ++i)
    initOutput(FM_RELAY_PIN[i]);
  initOutput(RED_LAMP_PIN);
  initOutput(GREEN_LAMP_PIN);

  Serial.begin(115200);
  delay(300);

  // RX only: TX (-1) is not used.
  waveshareSerial.begin(WAVESHARE_BAUD, SERIAL_8N1, WAVESHARE_RX_PIN, -1);
  // Keep the line idle (HIGH) if the HMI wire is disconnected.
  gpio_pullup_en((gpio_num_t)WAVESHARE_RX_PIN);

  Serial.println();
  Serial.printf("ESP32 interlock relay driver ready (%u relays)\n",
                (unsigned)NUM_RELAYS);
  Serial.println("Input: Waveshare GPIO6 -> D33/GPIO33 UART2 RX @ 9600");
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
