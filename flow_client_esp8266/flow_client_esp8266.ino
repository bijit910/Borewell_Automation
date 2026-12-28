/*
 * ESP8266 Flowmeter client - WT32-ETH01 UDP client + HTTP(S) server forwarder
 * ---------------------------------------------------------------------------
 * Data source (settings web page, factory default DEF_USE_MAX485):
 * Modbus (1)     : flow + volume are READ from the flowmeter(s) over Modbus RTU
 *                  through a MAX485 (MagFlow 2400 manual, Appendix 5; the
 *                  manual's 2001/2007/2009 are PLC style = real address + 1).
 *                  Real addresses, holding registers, 32-bit values are
 *                  LOW WORD FIRST: flow rate float @2000 (0x07D0), total =
 *                  integer long @2006 (0x07D6) + fraction float @2008 (0x07D8),
 *                  flow unit code @0x0000, total unit code @0x0010).
 * Simulator (0)  : SIMULATOR - flow + volume are generated on the board
 *                  (port of flow_client_threshold_10s.py, PC / Tkinter).
 *
 *  - Every INTERVAL_MS sends a 17-byte UDP packet to the WT32-ETH01:
 *        uint8   slave_id      (flowmeter ID)
 *        float32 flow_rate     (m3/h)
 *        float32 volume        (m3)
 *        uint32  utc_epoch     (0 until the clock is synced)
 *        uint32  seq
 *    (little-endian, packed - identical to the Python "<BffII" layout)
 *  - Queues the same sample and POSTs it as JSON to the server URL
 *    (http:// or https://).
 *
 * SETTINGS WEB PAGE  (login: admin / admin password, default "bbpl@1234")
 *   http://<board-IP>/        when connected to the router / hotspot
 *   http://192.168.4.1/       via the board's own setup hotspot
 *                             "BBPL-Flow-<id>" (password SETUP_AP_PASS), which
 *                             is switched on whenever Wi-Fi is not connected.
 *   Settings: Wi-Fi SSID + password, flowmeter ID, Modbus address,
 *   DHCP or static IP, WT32 UDP IP + port, server URL, admin password.
 *   Saved in flash (EEPROM emulation); the board restarts after saving.
 *
 * TIME
 *   Synced from the internet (NTP) as soon as Wi-Fi gets an IP - on every
 *   (re)connection - and then kept by the ESP8266 clock, which keeps counting
 *   while the internet is away (SNTP re-syncs every hour while online).
 *   Packets carry the UTC epoch (the WT32 / HMI / server convert to IST);
 *   the serial log and web page show IST.
 *
 * MAX485 wiring (NodeMCU, change the RS485_* defines if needed):
 *   PCB wiring: MAX485 RO -> RX (GPIO3)   MAX485 DI -> TX (GPIO1)
 *   MAX485 DE + RE (tied) -> D0 (GPIO16)
 *   Modbus uses the hardware UART (Serial), so in MAX485 mode the log goes
 *   to Serial1 = D4 (GPIO2, TX only): USB-TTL adapter RX on D4, 115200.
 *   Simulator mode logs on USB Serial as before.
 *   MAX485 A/B -> flowmeter A/B,  common GND.
 *   Use a 3.3 V-compatible RS-485 module, or level-shift RO to 3.3 V.
 *   Library: "ModbusMaster" by Doc Walker (Library Manager).
 *
 * Board : NodeMCU 1.0 (ESP-12E) or Generic ESP8266 module
 * Core  : ESP8266 Arduino core 3.x
 * Log   : 115200 baud (USB in simulator mode, D4 in MAX485 mode)
 *
 * Flash one board per meter (NUM_METERS = 1), OR one board that handles
 * several meters (NUM_METERS = 5 -> flowmeter IDs id..id+4, Modbus
 * addresses addr..addr+4).
 */

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <WiFiUdp.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <ESP8266HTTPClient.h>
#include <EEPROM.h>
#include <time.h>
#include <coredecls.h>      // settimeofday_cb()

// ============================ CONFIGURATION ===============================
#include <ModbusMaster.h>
static Print* LOG = &Serial;   // log output; -> Serial1 (D4) in MAX485 mode
// ---- RS-485 / Modbus (settings of 01_OnlyFlow.ino / 02_Flow_Unit.ino)
// MAX485 RO -> RX, DI -> TX (hardware UART0 = Serial)
#define RS485_DE_RE_PIN   D0      // MAX485 DE + RE
#define MODBUS_BAUD       9600    // 8E1
#define MODBUS_GAP_MS     100     // idle gap before every Modbus request (as in 01/02 sketches)
#define REG_FLOW_UNIT     0x0000  // int, index into FLOW_RATE_UNITS
#define REG_TOTAL_UNIT    0x0010  // int, index into TOTAL_FLOW_UNITS
// MagFlow 2400 manual Appendix 5 lists PLC-style addresses (real + 1): flow rate 2001,
// total integer 2007, total fraction 2009. The real protocol addresses are one lower
// (verified by a register scan of the meter). 32-bit values are LOW WORD FIRST.
#define REG_FLOW          2000    // 0x07D0, float (2 registers), flow rate
#define REG_TOTAL_INT     2006    // 0x07D6, long  (2 registers), total flow integer part
#define REG_TOTAL_FRAC    2008    // 0x07D8, float (2 registers), total flow fractional part

#define NUM_METERS      1     // meters handled by this board (IDs id..id+N-1)

// ---- Factory defaults (used until the web page saves its own settings)
#define DEF_WIFI_SSID   "BENGAL BEVERAGES/WTP-2.4G"
#define DEF_WIFI_PASS   "admin@007"
#define DEF_SLAVE_ID    5                 // flowmeter ID sent to WT32 / server
#define DEF_MODBUS_ADDR 2                 // Modbus address of the (first) meter
#define DEF_WT32_IP     "192.168.0.172"
#define DEF_WT32_PORT   4210
#define DEF_SERVER_URL  "http://192.168.0.242:5000/api/flow"   // "" = HTTP off
#define DEF_ADMIN_PASS  "bbpl@1234"       // web page login (user "admin")
#define DEF_USE_MAX485  0                 // data source: 1 = Modbus via MAX485, 0 = simulator

// ---- Setup hotspot (when the router / hotspot cannot be reached)
static const char*    SETUP_AP_PASS        = "bbpl1234";   // min. 8 characters
static const uint32_t SETUP_AP_AFTER_MS    = 30000;        // offline this long -> AP on

static const uint16_t LOCAL_UDP_PORT = 4211;     // source port + discovery replies
static const uint32_t INTERVAL_MS    = 5000;     // must be >= 200

static const uint16_t HTTP_TIMEOUT_MS        = 1500;  // http://  (blocks loop at most this long)
static const uint16_t HTTPS_TIMEOUT_MS       = 5000;  // https:// (TLS handshake is slow)
static const uint32_t HTTP_RETRY_BACKOFF_MS  = 5000;  // pause after a failed connect
#define HTTP_QUEUE_SIZE 128

// ---- Time: NTP servers, IST (UTC+5:30, no DST) for display
static const char* NTP_SERVER_1 = "pool.ntp.org";
static const char* NTP_SERVER_2 = "time.google.com";
static const char* TZ_IST       = "IST-5:30";

// ---- Threshold-safe generation (simulator only)
static const float    FLOW_THRESHOLD        = 25.0f;
static const uint32_t MIN_THRESHOLD_HOLD_MS = 10000;
static const uint8_t  CHANGE_PROBABILITY_PCT = 35;

// Simulator only (data source 0):
// 0 = volume is random 0..399.9 on every sample (same as the Python script)
// 1 = volume is a running total that only increases, like a real totalizer
//     (needed for meaningful max-volume interlock tests)
#define VOLUME_TOTALIZER 1
// ==========================================================================

// ---------------------------------------------------------------------------
// Settings stored in flash
#define CONFIG_MAGIC 0xB8B1C0F2UL     // change when the struct layout changes

struct ClientConfig {
  uint32_t magic;
  char     ssid[33];
  char     pass[65];
  uint8_t  slave_id;
  uint8_t  modbus_addr;
  uint8_t  static_ip;                 // 0 = DHCP, 1 = static
  char     ip[16];
  char     gateway[16];
  char     subnet[16];
  char     dns[16];
  char     wt32_ip[16];
  uint16_t wt32_port;
  char     server_url[128];
  char     admin_pass[33];
  uint8_t  use_max485;                // data source: 1 = Modbus, 0 = simulator
};

static ClientConfig cfg;

struct __attribute__((packed)) FlowPacket {
  uint8_t  slave_id;
  float    flow_rate;
  float    volume;
  uint32_t utc;
  uint32_t seq;
};
static_assert(sizeof(FlowPacket) == 17, "UDP packet must be 17 bytes");

struct Meter {
  uint8_t  id;
  bool     isHigh;
  uint32_t stateStartedMs;
  uint32_t nextSendMs;
  uint32_t seq;
  float    volume;       // simulator totalizer
  float    lastFlow;     // last sample, shown on the web page
  float    lastVolume;
  bool     hasLast;
};

struct HttpSample {
  uint8_t  id;
  float    flow;
  float    volume;
  uint32_t seq;
  uint32_t utc;
};

static Meter             meters[NUM_METERS];
static WiFiUDP           udp;
static IPAddress         serverIp;
static ESP8266WebServer  web(80);

static HttpSample httpQ[HTTP_QUEUE_SIZE];
static uint16_t   qHead = 0, qTail = 0, qCount = 0;
static uint32_t   httpRetryAtMs = 0;

static WiFiEventHandler gotIpHandler;
static volatile bool    wifiJustConnected = false;
static volatile bool    timeSyncedEvent   = false;
static bool             timeSynced        = false;
static uint32_t         wifiDownSinceMs   = 0;
static bool             apActive          = false;
static uint32_t         restartAtMs       = 0;   // != 0: restart pending (after saving)

// ---------------------------------------------------------------------------
// Settings
static void copyStr(char* dst, size_t n, const char* src) {
  strncpy(dst, src, n - 1);
  dst[n - 1] = '\0';
}

static void setDefaults() {
  memset(&cfg, 0, sizeof(cfg));
  cfg.magic = CONFIG_MAGIC;
  copyStr(cfg.ssid, sizeof(cfg.ssid), DEF_WIFI_SSID);
  copyStr(cfg.pass, sizeof(cfg.pass), DEF_WIFI_PASS);
  cfg.slave_id    = DEF_SLAVE_ID;
  cfg.modbus_addr = DEF_MODBUS_ADDR;
  cfg.static_ip   = 0;
  copyStr(cfg.ip,      sizeof(cfg.ip),      "192.168.0.50");
  copyStr(cfg.gateway, sizeof(cfg.gateway), "192.168.0.1");
  copyStr(cfg.subnet,  sizeof(cfg.subnet),  "255.255.255.0");
  copyStr(cfg.dns,     sizeof(cfg.dns),     "8.8.8.8");
  copyStr(cfg.wt32_ip, sizeof(cfg.wt32_ip), DEF_WT32_IP);
  cfg.wt32_port = DEF_WT32_PORT;
  copyStr(cfg.server_url, sizeof(cfg.server_url), DEF_SERVER_URL);
  copyStr(cfg.admin_pass, sizeof(cfg.admin_pass), DEF_ADMIN_PASS);
  cfg.use_max485 = DEF_USE_MAX485;
}

static void loadConfig() {
  EEPROM.begin(sizeof(ClientConfig));
  EEPROM.get(0, cfg);
  if (cfg.magic != CONFIG_MAGIC) {
    LOG->println("No saved settings - using factory defaults");
    setDefaults();
    return;
  }
  // Guarantee termination even if flash was corrupted.
  cfg.ssid[32] = cfg.pass[64] = cfg.ip[15] = cfg.gateway[15] = cfg.subnet[15] = '\0';
  cfg.dns[15] = cfg.wt32_ip[15] = cfg.server_url[127] = cfg.admin_pass[32] = '\0';
}

static bool saveConfig() {
  EEPROM.put(0, cfg);
  return EEPROM.commit();
}

// ---------------------------------------------------------------------------
// Time
static uint32_t currentUtc() {
  time_t t = time(nullptr);
  if (t < 1600000000) return 0;          // clock not valid yet (same rule as Python)
  return (uint32_t)t;
}

static String istNow() {
  time_t t = time(nullptr);
  if (t < 1600000000) return "not synced";
  struct tm tmv;
  localtime_r(&t, &tmv);                 // TZ is IST
  char buf[32];
  strftime(buf, sizeof(buf), "%d-%m-%Y %H:%M:%S IST", &tmv);
  return String(buf);
}

// (Re)starting SNTP sends a request at once, so time is synced immediately
// after every Wi-Fi (re)connection. Between syncs the system clock counts on.
static void startTimeSync() {
  configTime(TZ_IST, NTP_SERVER_1, NTP_SERVER_2);
}

// ---------------------------------------------------------------------------
static HardwareSerial& rs485 = Serial;   // RX/TX pins = MAX485 RO/DI
static ModbusMaster   modbus;

static const char* FLOW_RATE_UNITS[]  = {"m3/h","m3/m","m3/s","L/h","L/m","L/s",
                                         "USG/h","USG/m","USG/s","kg/h","kg/m",
                                         "kg/s","t/h","t/m","t/s"};
static const char* TOTAL_FLOW_UNITS[] = {"L","m3","USG","kg","t"};

static void rs485Transmit() { digitalWrite(RS485_DE_RE_PIN, HIGH); }
static void rs485Receive()  { digitalWrite(RS485_DE_RE_PIN, LOW);  }

// MagFlow 2400 holding registers: 32-bit values are LOW word first.
static bool readFloat(uint16_t reg, float& out) {
  modbus.clearResponseBuffer();
  if (modbus.readHoldingRegisters(reg, 2) != modbus.ku8MBSuccess) return false;
  union { uint32_t i; float f; } u;
  u.i = ((uint32_t)modbus.getResponseBuffer(1) << 16) | modbus.getResponseBuffer(0);
  out = u.f;
  return !isnan(out) && !isinf(out);
}

static int readUnitCode(uint16_t reg) {
  modbus.clearResponseBuffer();
  if (modbus.readHoldingRegisters(reg, 1) != modbus.ku8MBSuccess) return -1;
  return modbus.getResponseBuffer(0);
}

// Total = integer part (long @2006) + fractional part (float @2008).
// Both are read in ONE request (2006..2009) so the parts cannot come from
// either side of a rollover; meters that refuse a 4-register read get 2 reads.
static uint32_t words32(uint8_t i) {
  return ((uint32_t)modbus.getResponseBuffer(i + 1) << 16) | modbus.getResponseBuffer(i);  // low word first
}
static bool readTotal(float& out) {
  uint32_t ip;
  union { uint32_t i; float f; } frac;
  modbus.clearResponseBuffer();
  if (modbus.readHoldingRegisters(REG_TOTAL_INT, 4) == modbus.ku8MBSuccess) {
    ip = words32(0);
    frac.i = words32(2);
  } else {
    delay(MODBUS_GAP_MS);
    modbus.clearResponseBuffer();
    if (modbus.readHoldingRegisters(REG_TOTAL_INT, 2) != modbus.ku8MBSuccess) return false;
    ip = words32(0);
    delay(MODBUS_GAP_MS);
    if (!readFloat(REG_TOTAL_FRAC, frac.f)) return false;
  }
  if (isnan(frac.f) || isinf(frac.f)) return false;
  out = (float)((double)(int32_t)ip + frac.f);
  return true;
}

// Reads flow rate + total volume of one meter. false = no valid answer.
static bool readMeter(uint8_t index, float& flow, float& volume) {
  modbus.begin(cfg.modbus_addr + index, rs485);
  delay(MODBUS_GAP_MS);
  if (!readFloat(REG_FLOW, flow)) return false;
  delay(MODBUS_GAP_MS);
  return readTotal(volume);
}

// The whole system assumes m3/h and m3: warn if a meter is set differently.
// ponytail: warning only, add unit conversion if meters cannot be set to m3/h + m3.
static void checkUnits(uint8_t index) {
  modbus.begin(cfg.modbus_addr + index, rs485);
  delay(MODBUS_GAP_MS);
  int fu = readUnitCode(REG_FLOW_UNIT);
  delay(MODBUS_GAP_MS);
  int tu = readUnitCode(REG_TOTAL_UNIT);
  LOG->printf("Modbus addr %u: flow unit=%s total unit=%s\n",
                (unsigned)(cfg.modbus_addr + index),
                (fu >= 0 && fu < 15) ? FLOW_RATE_UNITS[fu] : "?",
                (tu >= 0 && tu < 5)  ? TOTAL_FLOW_UNITS[tu] : "?");
  if (fu != 0 || tu != 1)
    LOG->println("  WARNING: meter is not set to m3/h and m3");
}

static float randomFloat(float lo, float hi) {
  return lo + (hi - lo) * ((float)random(0, 1000001) / 1000000.0f);
}

// Returns the next flow value; enforces the minimum dwell time per side.
static float nextFlow(Meter& m, uint32_t now, bool& changed) {
  changed = false;
  if ((now - m.stateStartedMs) >= MIN_THRESHOLD_HOLD_MS &&
      random(0, 100) < (long)CHANGE_PROBABILITY_PCT) {
    m.isHigh = !m.isHigh;
    m.stateStartedMs = now;
    changed = true;
  }
  if (m.isHigh) return randomFloat(FLOW_THRESHOLD + 0.1f, 50.0f);
  return randomFloat(0.0f, FLOW_THRESHOLD - 0.1f);
}

// ---------------------------------------------------------------------------
static bool qPush(const HttpSample& s) {
  if (qCount >= HTTP_QUEUE_SIZE) return false;
  httpQ[qTail] = s;
  qTail = (qTail + 1) % HTTP_QUEUE_SIZE;
  qCount++;
  return true;
}

static void qPop() {
  if (qCount == 0) return;
  qHead = (qHead + 1) % HTTP_QUEUE_SIZE;
  qCount--;
}

static bool httpEnabled() { return cfg.server_url[0] != '\0'; }

// Sends at most one queued sample per call so UDP timing is not starved.
static void serviceHttp() {
  if (!httpEnabled() || qCount == 0) return;
  if (WiFi.status() != WL_CONNECTED) return;

  uint32_t now = millis();
  if ((int32_t)(now - httpRetryAtMs) < 0) return;      // backing off

  const HttpSample& s = httpQ[qHead];

  char body[160];
  snprintf(body, sizeof(body),
           "{\"slave_id\":%u,\"flow_rate\":%.4f,\"volume\":%.4f,"
           "\"utc\":%lu,\"seq\":%lu,\"timestamp\":%lu}",
           (unsigned)s.id, (double)s.flow, (double)s.volume,
           (unsigned long)s.utc, (unsigned long)s.seq, (unsigned long)s.utc);

  bool https = strncmp(cfg.server_url, "https://", 8) == 0;
  WiFiClient plain;
  BearSSL::WiFiClientSecure secure;
  // ponytail: certificate not verified (encrypted but not authenticated);
  // add setTrustAnchors()/setFingerprint() if the server must be verified.
  if (https) secure.setInsecure();

  HTTPClient http;
  http.setTimeout(https ? HTTPS_TIMEOUT_MS : HTTP_TIMEOUT_MS);
  http.setUserAgent("FlowClient/2.0");

  bool begun = https ? http.begin(secure, cfg.server_url)
                     : http.begin(plain, cfg.server_url);
  if (!begun) {
    LOG->println("HTTP begin() failed - check the server URL");
    httpRetryAtMs = millis() + HTTP_RETRY_BACKOFF_MS;
    return;
  }
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Accept", "application/json");

  int code = http.POST((uint8_t*)body, strlen(body));
  String err = (code <= 0) ? HTTPClient::errorToString(code) : String();
  http.end();

  if (code > 0) {
    // Server answered (any status): sample is done, as in the PC client.
    LOG->printf("HTTP FM%u seq=%lu -> %d\n", (unsigned)s.id,
                  (unsigned long)s.seq, code);
    qPop();
  } else {
    // Could not reach the server: keep the sample and retry after a pause.
    LOG->printf("HTTP unreachable (%s); %u sample(s) queued\n",
                  err.c_str(), (unsigned)qCount);
    httpRetryAtMs = millis() + HTTP_RETRY_BACKOFF_MS;
  }
}

// ---------------------------------------------------------------------------
static void sendSample(Meter& m, uint32_t now) {
  float flow, volume;
  if (cfg.use_max485) {
    uint8_t index = (uint8_t)(m.id - cfg.slave_id);
    if (!readMeter(index, flow, volume)) {
      LOG->printf("Modbus FM%u (addr %u) read failed - sample skipped\n",
                    (unsigned)m.id, (unsigned)(cfg.modbus_addr + index));
      return;
    }
  } else {
    bool changed;
    flow = nextFlow(m, now, changed);
    if (changed) {
      LOG->printf("FM%u threshold state changed to %s\n", (unsigned)m.id,
                    m.isHigh ? "HIGH (>25)" : "NORMAL (<=25)");
    }

#if VOLUME_TOTALIZER
    m.volume += flow * ((float)INTERVAL_MS / 1000.0f) / 3600.0f;
    volume = m.volume;
#else
    volume = randomFloat(0.0f, 399.9f);
#endif
  }

  m.lastFlow = flow;
  m.lastVolume = volume;
  m.hasLast = true;

  if (WiFi.status() != WL_CONNECTED) {
    LOG->println("Wi-Fi down - sample skipped");
    return;
  }

  FlowPacket pkt;
  pkt.slave_id  = m.id;
  pkt.flow_rate = flow;
  pkt.volume    = volume;
  pkt.utc       = currentUtc();
  pkt.seq       = ++m.seq;

  udp.beginPacket(serverIp, cfg.wt32_port);
  udp.write((const uint8_t*)&pkt, sizeof(pkt));
  bool ok = udp.endPacket();

  LOG->printf("UDP  FM%u seq=%lu flow=%6.2f m3/h  vol=%7.2f m3  %s%s\n",
                (unsigned)m.id, (unsigned long)pkt.seq,
                (double)flow, (double)volume, istNow().c_str(),
                ok ? "" : "  [send failed]");

  if (httpEnabled()) {
    HttpSample hs = { m.id, flow, volume, pkt.seq, pkt.utc };
    if (!qPush(hs)) {
      LOG->println("HTTP queue full; UDP sample was still sent");
    }
  }
}

// ---------------------------------------------------------------------------
// Settings web page
static String htmlEscape(const char* s) {
  String o;
  for (; *s; ++s) {
    switch (*s) {
      case '&':  o += "&amp;";  break;
      case '<':  o += "&lt;";   break;
      case '>':  o += "&gt;";   break;
      case '"':  o += "&quot;"; break;
      case '\'': o += "&#39;";  break;
      default:   o += *s;
    }
  }
  return o;
}

static bool webAuthorized() {
  if (web.authenticate("admin", cfg.admin_pass)) return true;
  web.requestAuthentication();
  return false;
}

static void addField(String& h, const char* label, const char* name,
                     const String& value, const char* type = "text",
                     const char* hint = "") {
  h += "<label>"; h += label;
  h += "<input type='"; h += type; h += "' name='"; h += name;
  h += "' value='"; h += value; h += "'></label>";
  if (hint[0]) { h += "<small>"; h += hint; h += "</small>"; }
}

static void sendPage(const String& msg) {
  String h;
  h += F("<!doctype html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<title>Flowmeter client settings</title><style>"
         "body{font-family:system-ui,Arial;margin:16px;background:#f4f6f8;max-width:560px}"
         "fieldset{background:#fff;border:1px solid #ddd;border-radius:6px;margin:10px 0}"
         "label{display:block;margin:8px 0 2px}input{width:100%;padding:6px;box-sizing:border-box}"
         "input[type=radio]{width:auto}small{color:#666}"
         ".msg{background:#fff8e1;padding:8px;border-radius:4px}"
         "button{padding:10px 20px;margin-top:8px}</style></head><body>"
         "<h2>Flowmeter client settings</h2>");
  if (msg.length()) { h += "<p class='msg'>"; h += msg; h += "</p>"; }

  h += "<p>Wi-Fi: <b>";
  h += WiFi.status() == WL_CONNECTED ? "connected, IP " + WiFi.localIP().toString()
                                     : String("not connected");
  h += "</b><br>Time: <b>" + istNow() + "</b><br>Mode: <b>";
  h += cfg.use_max485 ? "MAX485 / Modbus" : "SIMULATOR";
  h += "</b></p><p>";
  for (uint8_t i = 0; i < NUM_METERS; i++) {
    const Meter& m = meters[i];
    h += "FM" + String(m.id) + ": ";
    h += m.hasLast ? String(m.lastFlow, 2) + " m&sup3;/h, " + String(m.lastVolume, 2) + " m&sup3;"
                   : String("no reading yet");
    h += "<br>";
  }
  h += "</p><form method='post' action='/save'>";

  h += "<fieldset><legend>Wi-Fi (router / phone hotspot)</legend>";
  addField(h, "SSID", "ssid", htmlEscape(cfg.ssid));
  addField(h, "Password", "pass", "", "password", "leave blank to keep the saved password");
  h += "</fieldset><fieldset><legend>Flowmeter</legend>";
  addField(h, "Flowmeter ID (ID sent to WT32 &amp; HMI / server)", "slave_id",
           String(cfg.slave_id), "number");
  addField(h, "Modbus slave id of the flowmeter (1-247)", "modbus_addr",
           String(cfg.modbus_addr), "number");
  h += "</fieldset><fieldset><legend>IP address of this board</legend><label>";
  h += "<input type='radio' name='static_ip' value='0'";
  h += cfg.static_ip ? "" : " checked";
  h += "> DHCP &nbsp; <input type='radio' name='static_ip' value='1'";
  h += cfg.static_ip ? " checked" : "";
  h += "> Static</label>";
  addField(h, "Static IP", "ip", htmlEscape(cfg.ip));
  addField(h, "Gateway", "gateway", htmlEscape(cfg.gateway));
  addField(h, "Subnet mask", "subnet", htmlEscape(cfg.subnet));
  addField(h, "DNS", "dns", htmlEscape(cfg.dns));
  h += "</fieldset><fieldset><legend>WT32-ETH01 (UDP)</legend>";
  addField(h, "WT32 IP", "wt32_ip", htmlEscape(cfg.wt32_ip));
  addField(h, "UDP port", "wt32_port", String(cfg.wt32_port), "number");
  h += "</fieldset><fieldset><legend>Server</legend>";
  addField(h, "Server URL (http:// or https://, blank = off)", "server_url",
           htmlEscape(cfg.server_url));
  h += "</fieldset><fieldset><legend>Data source</legend><label>";
  h += "<input type='radio' name='use_max485' value='0'";
  h += cfg.use_max485 ? "" : " checked";
  h += "> 0 = Simulated values &nbsp; <input type='radio' name='use_max485' value='1'";
  h += cfg.use_max485 ? " checked" : "";
  h += "> 1 = Modbus (MAX485)</label>";
  h += "</fieldset><fieldset><legend>Web page login</legend>";
  addField(h, "New admin password", "admin_pass", "", "password",
           "leave blank to keep; user name is admin");
  h += F("</fieldset><button type='submit'>Save and restart</button></form>"
         "</body></html>");
  web.send(200, "text/html", h);
}

static void handleRoot() {
  if (!webAuthorized()) return;
  sendPage("");
}

static bool validIp(const String& s) {
  IPAddress a;
  return s.length() > 0 && s.length() < 16 && a.fromString(s);
}

static void handleSave() {
  if (!webAuthorized()) return;

  ClientConfig n = cfg;
  String err;
  String ssid = web.arg("ssid");
  String pass = web.arg("pass");
  String url  = web.arg("server_url");
  String adm  = web.arg("admin_pass");
  long id   = web.arg("slave_id").toInt();
  long addr = web.arg("modbus_addr").toInt();
  long port = web.arg("wt32_port").toInt();
  bool st   = web.arg("static_ip") == "1";
  url.trim();

  if (ssid.length() == 0 || ssid.length() > 32)         err = "SSID must be 1-32 characters.";
  else if (pass.length() > 64 ||
           (pass.length() > 0 && pass.length() < 8))     err = "Wi-Fi password must be 8-64 characters.";
  else if (id < 1 || id + NUM_METERS - 1 > 255)          err = "Flowmeter ID out of range.";
  else if (addr < 1 || addr + NUM_METERS - 1 > 247)      err = "Modbus address must be 1-247.";
  else if (!validIp(web.arg("wt32_ip")))                 err = "WT32 IP is not a valid IP address.";
  else if (port < 1 || port > 65535)                     err = "UDP port must be 1-65535.";
  else if (url.length() >= sizeof(n.server_url) ||
           (url.length() > 0 && !url.startsWith("http://") &&
            !url.startsWith("https://")))                err = "Server URL must start with http:// or https://";
  else if (st && (!validIp(web.arg("ip")) || !validIp(web.arg("gateway")) ||
                  !validIp(web.arg("subnet")) || !validIp(web.arg("dns"))))
                                                         err = "Static IP, gateway, subnet and DNS must be valid IP addresses.";
  else if (adm.length() > 32 ||
           (adm.length() > 0 && adm.length() < 6))       err = "Admin password must be 6-32 characters.";

  if (err.length()) { sendPage("Not saved: " + err); return; }

  copyStr(n.ssid, sizeof(n.ssid), ssid.c_str());
  if (pass.length()) copyStr(n.pass, sizeof(n.pass), pass.c_str());
  n.slave_id    = (uint8_t)id;
  n.modbus_addr = (uint8_t)addr;
  n.static_ip   = st ? 1 : 0;
  n.use_max485  = web.arg("use_max485") == "1" ? 1 : 0;
  if (st) {
    copyStr(n.ip,      sizeof(n.ip),      web.arg("ip").c_str());
    copyStr(n.gateway, sizeof(n.gateway), web.arg("gateway").c_str());
    copyStr(n.subnet,  sizeof(n.subnet),  web.arg("subnet").c_str());
    copyStr(n.dns,     sizeof(n.dns),     web.arg("dns").c_str());
  }
  copyStr(n.wt32_ip, sizeof(n.wt32_ip), web.arg("wt32_ip").c_str());
  n.wt32_port = (uint16_t)port;
  copyStr(n.server_url, sizeof(n.server_url), url.c_str());
  if (adm.length()) copyStr(n.admin_pass, sizeof(n.admin_pass), adm.c_str());

  cfg = n;
  if (!saveConfig()) { sendPage("Not saved: flash write failed."); return; }

  web.send(200, "text/html",
           "<!doctype html><meta charset='utf-8'><p>Saved. The board restarts now "
           "and joins the configured Wi-Fi. Open its new address to continue.</p>");
  restartAtMs = millis() + 1500;          // let the reply leave first
  LOG->println("Settings saved - restarting");
}

// ---------------------------------------------------------------------------
// Wi-Fi: station + setup hotspot whenever the station is offline too long
static void startWifi() {
  char host[24];
  snprintf(host, sizeof(host), "FlowClient-%u", (unsigned)cfg.slave_id);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.hostname(host);
  WiFi.setAutoReconnect(true);

  if (cfg.static_ip) {
    IPAddress ip, gw, mask, dns;
    ip.fromString(cfg.ip); gw.fromString(cfg.gateway);
    mask.fromString(cfg.subnet); dns.fromString(cfg.dns);
    WiFi.config(ip, gw, mask, dns);
  }

  gotIpHandler = WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP&) {
    wifiJustConnected = true;
  });

  WiFi.begin(cfg.ssid, cfg.pass);
  wifiDownSinceMs = millis();
  LOG->printf("Connecting to \"%s\" (%s)\n", cfg.ssid,
                cfg.static_ip ? cfg.ip : "DHCP");
}

// Discovery: a PC broadcasts "BBPL_DISCOVER" to UDP 4211 (tools/find_flow_clients.py),
// every client answers to the sender with its ID, MAC and data source.
static void serviceDiscovery() {
  if (udp.parsePacket() <= 0) return;
  char buf[16] = {0};
  udp.read(buf, sizeof(buf) - 1);
  if (strncmp(buf, "BBPL_DISCOVER", 13) != 0) return;
  char reply[80];
  snprintf(reply, sizeof(reply), "FlowClient-%u,%s,%s",
           (unsigned)cfg.slave_id, WiFi.macAddress().c_str(),
           cfg.use_max485 ? "MAX485" : "SIMULATOR");
  udp.beginPacket(udp.remoteIP(), udp.remotePort());
  udp.write((const uint8_t*)reply, strlen(reply));
  udp.endPacket();
}

static void serviceWifi() {
  uint32_t now = millis();

  if (wifiJustConnected) {
    wifiJustConnected = false;
    LOG->print("Wi-Fi connected, IP ");
    LOG->println(WiFi.localIP());
    startTimeSync();                         // sync IST time right away
  }

  if (WiFi.status() == WL_CONNECTED) {
    wifiDownSinceMs = now;
    if (apActive) {
      WiFi.softAPdisconnect(true);
      WiFi.mode(WIFI_STA);
      apActive = false;
      LOG->println("Setup hotspot off (Wi-Fi connected)");
    }
  } else if (!apActive && now - wifiDownSinceMs >= SETUP_AP_AFTER_MS) {
    char apName[24];
    snprintf(apName, sizeof(apName), "BBPL-Flow-%u", (unsigned)cfg.slave_id);
    WiFi.mode(WIFI_AP_STA);                   // keep trying the router meanwhile
    WiFi.softAP(apName, SETUP_AP_PASS);
    apActive = true;
    LOG->printf("Wi-Fi not connected: setup hotspot \"%s\" on, open http://%s/\n",
                  apName, WiFi.softAPIP().toString().c_str());
  }
}

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  Serial1.begin(115200);
  delay(200);
  LOG->println();

  loadConfig();

  pinMode(RS485_DE_RE_PIN, OUTPUT);
  rs485Receive();
  if (cfg.use_max485) {
    LOG = &Serial1;                                  // UART0 now belongs to Modbus
    LOG->println("ESP8266 Flowmeter client - data source 1: MAX485 / Modbus RTU");
    rs485.begin(MODBUS_BAUD, SERIAL_8E1);
    modbus.preTransmission(rs485Transmit);
    modbus.postTransmission(rs485Receive);
    for (uint8_t i = 0; i < NUM_METERS; i++) checkUnits(i);
  } else {
    LOG->println("ESP8266 Flowmeter client - data source 0: SIMULATOR");
  }
  randomSeed((uint32_t)cfg.slave_id * 7919UL);   // same seed rule as the Python script

  // ---- Time: first sync as soon as Wi-Fi has an IP (see serviceWifi)
  settimeofday_cb([]() { timeSyncedEvent = true; });
  startTimeSync();

  startWifi();

  // ---- UDP
  if (!serverIp.fromString(cfg.wt32_ip)) {
    LOG->println("ERROR: WT32 IP is not a valid IPv4 address");
  }
  udp.begin(LOCAL_UDP_PORT);

  // ---- Settings web page
  web.on("/", HTTP_GET, handleRoot);
  web.on("/save", HTTP_POST, handleSave);
  web.begin();

  // ---- Meters (staggered so several meters do not burst at the same instant)
  uint32_t now = millis();
  for (uint8_t i = 0; i < NUM_METERS; i++) {
    meters[i] = Meter();
    meters[i].id             = (uint8_t)(cfg.slave_id + i);
    meters[i].stateStartedMs = now;
    meters[i].nextSendMs     = now + (uint32_t)i * INTERVAL_MS / NUM_METERS;
  }

  LOG->printf("UDP  -> %s:%u, %u meter(s) from #%u, every %lu ms\n",
                cfg.wt32_ip, (unsigned)cfg.wt32_port, (unsigned)NUM_METERS,
                (unsigned)cfg.slave_id, (unsigned long)INTERVAL_MS);
  if (httpEnabled()) LOG->printf("HTTP -> POST %s\n", cfg.server_url);
  else               LOG->println("HTTP forwarding disabled (no server URL)");
  LOG->println("Settings page: http://<board-IP>/  (user admin)");
}

void loop() {
  uint32_t now = millis();

  serviceWifi();
  serviceDiscovery();
  web.handleClient();

  for (uint8_t i = 0; i < NUM_METERS; i++) {
    Meter& m = meters[i];
    if ((int32_t)(now - m.nextSendMs) >= 0) {
      m.nextSendMs += INTERVAL_MS;                          // fixed schedule, no drift
      if ((int32_t)(now - m.nextSendMs) > 0) {              // fell far behind: resync
        m.nextSendMs = now + INTERVAL_MS;
      }
      sendSample(m, now);
    }
  }

  serviceHttp();

  if (timeSyncedEvent) {
    timeSyncedEvent = false;
    if (currentUtc() != 0) {
      LOG->printf("Internet time synced: %s%s\n", istNow().c_str(),
                    timeSynced ? "" : " - packets now carry real UTC");
      timeSynced = true;
    }
  }

  if (restartAtMs != 0 && (int32_t)(millis() - restartAtMs) >= 0) {
    ESP.restart();
  }

  yield();
}