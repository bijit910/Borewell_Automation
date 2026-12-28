/*
 * ESP8266 (NodeMCU) - 8-channel relay module controlled from the serial monitor
 * ---------------------------------------------------------------------------
 *   D0 = int8   D1 = int7   D2 = int6   D4 = int5
 *   D5 = int4   D6 = int3   D7 = int2   (int1 not used)
 *
 *   int2 is on D7, not RX: RX receives the commands from the serial monitor.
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

const uint8_t FIRST_INPUT = 2;                                  // int2
const uint8_t RELAY_PIN[] = {D7, D6, D5, D4, D2, D1, D0};       // int2 .. int8
const uint8_t NUM_RELAYS  = sizeof(RELAY_PIN);

void setup()
{
  // Write OFF before switching to output so no relay clicks at boot.
  for (uint8_t i = 0; i < NUM_RELAYS; i++) {
    digitalWrite(RELAY_PIN[i], RELAY_OFF);
    pinMode(RELAY_PIN[i], OUTPUT);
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
        i = part[3] - '0' - FIRST_INPUT;

      if (i < 0 || i >= NUM_RELAYS) {
        Serial.println("Invalid: \"" + part + "\" (use int2..int8 or off)");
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
      Serial.printf(" int%u", i + FIRST_INPUT);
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
