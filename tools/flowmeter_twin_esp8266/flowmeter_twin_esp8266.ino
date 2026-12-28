/*
 * Flowmeter twin - ESP8266 + MAX485 that pretends to be a MagFlow 2400.
 * Used to test a flow client's MAX485 / Modbus path without a real meter.
 *
 * Modbus RTU slave, 9600 8E1, function 0x03 (read holding registers):
 *   0x0000          flow unit  = 0 (m3/h)
 *   0x0010          total unit = 1 (m3)
 *   0x2001..0x2002  flow rate, float, high word first
 *   0x2007..0x2008  total integer part, long, high word first
 *   0x2009..0x200A  total fractional part, float, high word first
 *   (other 0x2000..0x200A registers read as 0, anything else -> exception 02)
 *
 * Wiring (same PCB as the flow client):
 *   RX = MAX485 RO, TX = MAX485 DI, D0 = MAX485 DE + RE
 *   Modbus owns the hardware UART, so the log is on Serial1 = D4 (TX only):
 *   USB-TTL adapter RX on D4, 115200.
 *   twin A <-> client A, twin B <-> client B, GND <-> GND
 *
 * Flow sweeps 13..37 m3/h (period 2 min) so it crosses the 25 m3/h limit;
 * total integrates the flow. (No serial commands: UART0 RX is the bus.)
 *
 * Flow client config page: data source 1 (MAX485), Modbus address = TWIN_ADDR.
 */
#include <ESP8266WiFi.h>

#define RS485_DE_RE_PIN D0       // RO -> RX, DI -> TX (hardware UART0)
#define MODBUS_BAUD     9600
#define TWIN_ADDR       2        // = flow client default Modbus address
#define FRAME_GAP_US    4000     // > 3.5 characters at 9600 8E1

static HardwareSerial& rs485 = Serial;
static HardwareSerial& LOG   = Serial1;   // D4, TX only

static float    flow      = 0;
static double   total     = 1234.0;      // m3, start value so int + frac are both visible
static uint32_t lastTick  = 0;

static uint8_t  rx[64];
static uint8_t  rxLen     = 0;
static uint32_t lastByteUs = 0;

static uint16_t crc16(const uint8_t* p, uint8_t n) {
  uint16_t crc = 0xFFFF;
  while (n--) {
    crc ^= *p++;
    for (uint8_t i = 0; i < 8; i++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

static uint32_t floatBits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// Value of one register, false = not mapped.
static bool readReg(uint16_t reg, uint16_t& v) {
  uint32_t ip   = (uint32_t)(int32_t)floor(total);
  uint32_t frac = floatBits((float)(total - floor(total)));
  uint32_t fl   = floatBits(flow);
  switch (reg) {
    case 0x0000: v = 0;            return true;   // m3/h
    case 0x0010: v = 1;            return true;   // m3
    case 0x2001: v = fl >> 16;     return true;
    case 0x2002: v = fl & 0xFFFF;  return true;
    case 0x2007: v = ip >> 16;     return true;
    case 0x2008: v = ip & 0xFFFF;  return true;
    case 0x2009: v = frac >> 16;   return true;
    case 0x200A: v = frac & 0xFFFF; return true;
  }
  if (reg >= 0x2000 && reg <= 0x200A) { v = 0; return true; }
  return false;
}

static void send(uint8_t* p, uint8_t n) {
  uint16_t crc = crc16(p, n);
  p[n++] = crc & 0xFF;
  p[n++] = crc >> 8;
  digitalWrite(RS485_DE_RE_PIN, HIGH);
  rs485.write(p, n);
  rs485.flush();
  digitalWrite(RS485_DE_RE_PIN, LOW);
}

static void handleFrame() {
  if (rxLen < 8 || crc16(rx, rxLen - 2) != (rx[rxLen - 2] | (rx[rxLen - 1] << 8))) {
    LOG.printf("bad frame (%u bytes)\n", rxLen);
    return;
  }
  if (rx[0] != TWIN_ADDR) {
    LOG.printf("request for addr %u ignored (twin is %u)\n", rx[0], TWIN_ADDR);
    return;
  }
  uint8_t  out[64];
  uint16_t reg = (rx[2] << 8) | rx[3];
  uint16_t n   = (rx[4] << 8) | rx[5];
  out[0] = TWIN_ADDR;

  if (rx[1] != 0x03) {                                   // illegal function
    out[1] = rx[1] | 0x80; out[2] = 0x01; send(out, 3);
    LOG.printf("fc 0x%02X -> exception 01\n", rx[1]);
    return;
  }
  bool ok = n >= 1 && n <= 16;
  for (uint16_t i = 0; ok && i < n; i++) {
    uint16_t v = 0;
    ok = readReg(reg + i, v);
    out[3 + 2 * i] = v >> 8;
    out[4 + 2 * i] = v & 0xFF;
  }
  if (!ok) {                                             // illegal data address
    out[1] = 0x83; out[2] = 0x02; send(out, 3);
    LOG.printf("read 0x%04X x%u -> exception 02\n", reg, n);
    return;
  }
  out[1] = 0x03;
  out[2] = n * 2;
  send(out, 3 + n * 2);
  LOG.printf("read 0x%04X x%u  flow=%.3f m3/h total=%.3f m3\n", reg, n, flow, total);
}

void setup() {
  WiFi.mode(WIFI_OFF);                       // not needed
  pinMode(RS485_DE_RE_PIN, OUTPUT);
  digitalWrite(RS485_DE_RE_PIN, LOW);
  LOG.begin(115200);
  rs485.begin(MODBUS_BAUD, SERIAL_8E1);
  LOG.printf("\nFlowmeter twin, Modbus addr %u, 9600 8E1\n", TWIN_ADDR);
  lastTick = millis();
}

void loop() {
  uint32_t now = millis();
  if (now - lastTick >= 100) {
    float dt = (now - lastTick) / 1000.0f;
    lastTick = now;
    flow = 25.0f + 12.0f * sinf(2 * PI * (now / 1000.0f) / 120.0f);
    total += (double)flow * dt / 3600.0;
  }

  while (rs485.available()) {
    uint8_t b = rs485.read();
    if (rxLen < sizeof(rx)) rx[rxLen++] = b;
    lastByteUs = micros();
  }
  if (rxLen && micros() - lastByteUs > FRAME_GAP_US) {
    handleFrame();
    rxLen = 0;
  }
}
