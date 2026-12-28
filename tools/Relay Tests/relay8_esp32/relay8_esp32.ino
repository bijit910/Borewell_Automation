/*
 * ESP32 DevKit (ESP32-WROOM-32) - 8-channel relay module from the serial monitor
 * -----------------------------------------------------------------------------
 *   int1 = GPIO23   int2 = GPIO22   int3 = GPIO21   int4 = GPIO19
 *   int5 = GPIO18   int6 = GPIO25   int7 = GPIO26   int8 = GPIO27
 *
 * Active-LOW relay module: LOW = relay ON, HIGH = relay OFF (default).
 *
 * Serial monitor, 115200 baud:
 *   int4          -> int4 ON, all others OFF
 *   int4,int3     -> int4 and int3 ON, all others OFF
 *   off           -> all OFF
 */

#define RELAY_ON  LOW
#define RELAY_OFF HIGH

const uint8_t RELAY_PIN[] = {23, 22, 21, 19, 18, 25, 26, 27};   // int1 .. int8
const uint8_t NUM_RELAYS  = sizeof(RELAY_PIN);

void setup()
{
  // Set the OFF level right away so the relays stay off.
  for (uint8_t i = 0; i < NUM_RELAYS; i++) {
    pinMode(RELAY_PIN[i], OUTPUT);
    digitalWrite(RELAY_PIN[i], RELAY_OFF);
  }

  Serial.begin(115200);
  Serial.println("\nReady. Type e.g. int4  or  int4,int3  or  off");
}

// Applies one command. A wrong entry rejects the whole line: relays unchanged.
void applyCommand(String cmd)
{
  cmd.toLowerCase();
  cmd.replace(" ", "");

  bool on[NUM_RELAYS] = {false};

  if (cmd != "off") {
    int start = 0;
    while (start <= (int)cmd.length()) {
      int comma = cmd.indexOf(',', start);
      if (comma < 0) comma = cmd.length();
      String part = cmd.substring(start, comma);

      int i = -1;
      if (part.length() == 4 && part.startsWith("int"))
        i = part[3] - '1';

      if (i < 0 || i >= NUM_RELAYS) {
        Serial.println("Invalid: \"" + part + "\" (use int1..int8 or off)");
        return;
      }
      on[i] = true;
      start = comma + 1;
    }
  }

  Serial.print("ON:");
  bool any = false;
  for (uint8_t i = 0; i < NUM_RELAYS; i++) {
    digitalWrite(RELAY_PIN[i], on[i] ? RELAY_ON : RELAY_OFF);
    if (on[i]) {
      Serial.printf(" int%u", i + 1);
      any = true;
    }
  }
  Serial.println(any ? "" : " none");
}

void loop()
{
  if (Serial.available()) {
    // Returns at newline, or after 1 s if the monitor sends no line ending.
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.length()) applyCommand(line);
  }
}
