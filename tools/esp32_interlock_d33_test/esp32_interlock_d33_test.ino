// TEST COPY of esp32_interlock (HMI data on D33) that records restarts in flash,
// so it can run in the panel without a laptop and be read over USB afterwards.
// USB serial 115200: 'r' = print the record, 'c' = clear it.
// The on-board LED (GPIO2) blinks 3 times at every start, then toggles once per
// received line. The USB log (115200) shows the restart reason and every line.

/*
 * ESP32 interlock relay driver (threshold-code receiver)
 * ------------------------------------------------------
 * ESP32 version of ESP8266/ESP8266.ino, same behaviour.
 * Board: ESP32 DevKit (ESP32-WROOM-32), "ESP32 Dev Module"
 *
 * Waveshare ESP32-S3 GPIO6 (TX) -> ESP32 D16 / GPIO16 (hardware UART2 RX)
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
 *   D16 = data from Waveshare HMI (input)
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
#include <esp_system.h>
#include <Preferences.h>

struct Record
{
  uint32_t starts[16];     // number of starts per restart reason
  uint32_t longestS;       // longest run without a restart
  uint32_t bytes, lines;   // received from the HMI
  uint8_t  raw[48];        // last received bytes
} rec;
Preferences prefs;

static void saveRecord() { prefs.putBytes("rec", &rec, sizeof(rec)); }

static void printRecord()
{
  Serial.println("[RECORD] 1 power on, 3 software, 4 crash, 5-7 watchdog, 9 supply dip");
  for (int i = 0; i < 16; ++i)
    if (rec.starts[i])
      Serial.printf("[RECORD] reason %d: %lu starts\n", i, (unsigned long)rec.starts[i]);
  Serial.printf("[RECORD] longest run %lu s, %lu bytes, %lu lines, last bytes:",
                (unsigned long)rec.longestS, (unsigned long)rec.bytes, (unsigned long)rec.lines);
  for (uint32_t i = 0; i < sizeof(rec.raw) && i < rec.bytes; ++i)
  {
    uint32_t n = rec.bytes < sizeof(rec.raw) ? rec.bytes : sizeof(rec.raw);
    if (i < n) Serial.printf(" %02X", rec.raw[(rec.bytes - n + i) % sizeof(rec.raw)]);
  }
  Serial.println();
}

static const uint8_t LED_PIN = 2;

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
  if (line.length())
  {
    rec.lines++;
    digitalWrite(LED_PIN, !digitalRead(LED_PIN));
    Serial.printf("[RX] %lu ms: \"%s\"\n", millis(), line.c_str());
  }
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

  prefs.begin("diag", false);
  if (prefs.getBytesLength("rec") == sizeof(rec))
    prefs.getBytes("rec", &rec, sizeof(rec));
  rec.starts[(int)esp_reset_reason() & 15]++;
  saveRecord();                       // first, before anything can restart us

  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  for (uint8_t i = 0; i < 6; ++i)
  {
    digitalWrite(LED_PIN, i % 2 == 0);
    delay(150);
  }
  // 1 power on, 3 software, 4 crash, 5-7 watchdog, 9 brownout (supply dip)
  Serial.printf("\n[BOOT] restart reason %d\n", (int)esp_reset_reason());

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
  static uint32_t lastSaveMs = 0;
  uint32_t every = millis() < 10000 ? 1000 : 10000;
  if (millis() - lastSaveMs >= every)
  {
    lastSaveMs = millis();
    if (millis() / 1000 > rec.longestS) rec.longestS = millis() / 1000;
    saveRecord();
  }
  if (Serial.available())
  {
    char k = Serial.read();
    if (k == 'r') printRecord();
    if (k == 'c') { rec = Record(); saveRecord(); Serial.println("[RECORD] cleared"); }
  }

  while (waveshareSerial.available())
  {
    char c = (char)waveshareSerial.read();
    rec.raw[rec.bytes++ % sizeof(rec.raw)] = c;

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
