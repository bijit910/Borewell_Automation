/*
 * WT32-ETH01 UDP gateway + Waveshare ESP32-S3 SD-card bridge
 * -----------------------------------------------------------
 * This is the replacement WT32 sketch. It uses the same UART data format as
 * the Waveshare ESP32-S3 SD logger plus ACK/NACK replies for reliable replay.
 *
 * WT32 -> Waveshare UART (GPIO17 TX, GPIO5 RX):
 *   FLOW,timestamp,F1,F2,F3,F4,F5,status
 *
 * For a WT32 UDP FlowPacket, the five fields are mapped as follows:
 *   F1 = flow_rate
 *   F2 = volume
 *   F3 = client-generated utc_epoch
 *   F4 = sequence number
 *   F5 = slave_id
 *
 * This preserves the existing Waveshare SD logger data format. When status
 * is 0, the Waveshare board stores the row. When
 * status changes to 1, it returns its unsent rows as:
 *   DATA,timestamp,F1,F2,F3,F4,F5
 *
 * WT32 parses each returned DATA row and posts it to the PC cloud server.
 * A DATA row is acknowledged to the Waveshare only after the HTTP POST
 * succeeds.  This prevents the SD logger from marking data as sent while
 * the Flask server is unavailable.
 *
 * Serial commands:
 *   0       internet unavailable; subsequent flow data is sent to SD
 *   1       internet available; asks SD board to return unsent data
 *   1 <id>  retain the original local-generator command
 *   stop    stop the original local generator
 *
 * Live HTTP ownership:
 *   The Python client posts live samples directly to Flask. WT32 does not
 *   duplicate those live HTTP posts; it posts only DATA rows replayed from
 *   the SD card. This keeps UDP reception responsive and avoids duplicates.
 *
 * Note: The original sketch used "0" to stop the local generator. In this
 * bridge sketch, "0" is reserved for the requested internet-status signal;
 * use "stop" when the local generator must be stopped.
 *
 * Interlock limits (peak flow + max volume per flowmeter):
 *   Web page : http://<WT32-IP>/limits          (change needs login)
 *   API      : GET  /api/limits                  -> JSON of current limits
 *              POST /api/limits  id=<5..9>&max_flow=<m3/h>&max_volume=<m3>
 *              (HTTP Basic auth LIMITS_USER / LIMITS_PASS; 0 = check off)
 *   WT32 -> HMI  "LIMIT,id,max_flow,max_volume"  HMI saves /LIMITS.CFG on SD,
 *   applies it at once and answers "LIMIT_OK,..." (or "LIMIT_ERR,id,reason").
 *   Every confirmed change is POSTed to Flask SERVER_LIMITS_PATH for the
 *   audit log, retried until the server accepts it.
 *   WT32 -> HMI  "LIMITS?"  HMI -> "LIMITS,id,max_flow,max_volume" (cache).
 */

#include <ETH.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <WiFi.h>         // WiFiClient (works over Ethernet too)
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <HardwareSerial.h>
#include <time.h>
#include <Preferences.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"

// ---------------- LAN8720 pins for WT32-ETH01 ----------------
#define ETH_PHY_TYPE   ETH_PHY_LAN8720
#define ETH_PHY_ADDR   1
#define ETH_PHY_MDC    23
#define ETH_PHY_MDIO   18
#define ETH_PHY_POWER  16
#define ETH_CLK_MODE   ETH_CLOCK_GPIO0_IN

// ---------------- UART to Waveshare ESP32-S3 -----------------
#define WAVESHARE_UART_RX 5    // WT32 RXD2 <- Waveshare UART TX
#define WAVESHARE_UART_TX 17   // WT32 TXD2 -> Waveshare UART RX
#define WAVESHARE_BAUD     115200

// The Waveshare shares GPIO8/GPIO9 between its I2C bus (display/SD setup) and
// this UART. If GPIO17 idles high while the Waveshare is still doing I2C, the
// display fails to start. So the UART is NOT started until this delay after
// power-up; until then GPIO17 stays an unconfigured (high-impedance) input.
#define WAVESHARE_UART_START_DELAY_MS 20000UL

// ---------------- Network config ------------------------------
// Factory default is DHCP (find the WT32 with tools/find_flow_clients.py).
// The /settings page can switch to a static IP; the values below are the
// static defaults. Serial command "factory" erases the saved values.
static bool      use_static_ip = false;
static IPAddress local_ip (192, 168, 0, 172);
static IPAddress gateway  (192, 168, 0, 1);
static IPAddress subnet   (255, 255, 255, 0);
static IPAddress dns1     (192, 168, 0, 1);
static IPAddress dns2     (8, 8, 8, 8);

// ---------------- PC flow_server (HTTP) ----------------------
// Base URL of the PC server: "http://..." or "https://..." (no trailing "/").
static const char*     DEFAULT_SERVER_BASE_URL = "http://192.168.0.242:5000";
String                 server_base_url = DEFAULT_SERVER_BASE_URL;   // from /settings
static const char*     SERVER_PATH = "/api/flow";
static const char*     SERVER_LIMITS_PATH = "/api/limits";   // limit audit log

// ---------------- Interlock limits web page / API --------------
static const char* LIMITS_USER = "admin";       // HTTP Basic auth for changes
static const char* LIMITS_PASS = "bbpl@1234";   // >>> change before deployment <<<
// Flowmeter IDs of this panel: FIRST_FM_ID .. FIRST_FM_ID + NUM_FLOWMETERS - 1.
// The real IDs go to the HMI and the server; arrays use id - FIRST_FM_ID.
#define FIRST_FM_ID           5
#define NUM_FLOWMETERS        5
#define LIMIT_MAX_VALUE       1.0e9f
#define LIMIT_ACK_TIMEOUT_MS  5000UL    // HMI must confirm a change within this
#define LIMITS_RETRY_MS       5000UL    // ask HMI for limits until they are known
#define LIMITS_REFRESH_MS     60000UL   // then re-read them this often
#define AUDIT_RETRY_MS        5000UL
#define AUDIT_QUEUE_LENGTH    16

// Array index of a flowmeter ID of this panel, -1 if not ours.
// Macro, not a function: Arduino puts its generated prototypes before the
// first function, which must stay below the struct definitions.
#define fmIndex(id) (((id) >= FIRST_FM_ID && (id) < FIRST_FM_ID + NUM_FLOWMETERS) ? (int)(id) - FIRST_FM_ID : -1)

// ---------------- UDP receiver -------------------------------
static const uint16_t UDP_PORT = 4210;

// ---------------- Local flowmeter defaults -------------------
#define DEFAULT_LOCAL_ID  (FIRST_FM_ID + 3)
#define SEND_INTERVAL_MS  5000UL
#define IST_OFFSET_SEC    19800

// ---------------- Packet (UDP RX only) ------------------------
#pragma pack(push, 1)
struct FlowPacket {
  uint8_t  slave_id;
  float    flow_rate;
  float    volume;
  uint32_t utc_epoch;
  uint32_t seq;
};
#pragma pack(pop)

// ---------------- Slot table ---------------------------------
struct Slot {
  bool     used    = false;
  uint8_t  id      = 0;
  float    flow    = 0;
  float    volume  = 0;
  uint32_t utc     = 0;
  uint32_t seq     = 0;
  uint32_t last_rx = 0;
  IPAddress from;
};

static const int MAX_SLOTS = 16;
Slot slots[MAX_SLOTS];

// ---------------- Globals ------------------------------------
WiFiUDP udp;
WebServer http(80);
HardwareSerial WaveshareSerial(2);

struct ReplayRecord {
  uint8_t  id;
  float    flow;
  float    volume;
  uint32_t utc;
  uint32_t seq;
};

static const UBaseType_t REPLAY_QUEUE_LENGTH = 8;
QueueHandle_t replay_queue = nullptr;
SemaphoreHandle_t waveshare_tx_mutex = nullptr;

bool        waveshare_uart_ready = false;   // set once the delayed UART start ran
bool        internet_available = true;
bool        local_running      = false;
uint8_t     local_id           = DEFAULT_LOCAL_ID;
uint32_t    last_send          = 0;
uint32_t    seq_local          = 0;
String      cmd_buf            = "";
String      waveshare_line     = "";

// ---------------- Interlock limits ---------------------------
// The HMI SD card (/LIMITS.CFG) is the master copy; this is a cache.
struct LimitCache {
  bool  known;
  float max_flow;
  float max_volume;
};
LimitCache limit_cache[NUM_FLOWMETERS];

struct LimitRequest {          // change sent to the HMI, waiting for LIMIT_OK
  bool     active;
  uint32_t sent_ms;
  char     by[48];             // who asked (client IP + user), for the audit
};
LimitRequest limit_req[NUM_FLOWMETERS];

struct AuditRecord {
  uint8_t  id;
  bool     old_known;
  float    old_flow;
  float    old_volume;
  float    new_flow;
  float    new_volume;
  uint32_t utc;
  char     by[48];
};
// ponytail: RAM queue, survives Flask outages but not a WT32 reboot; move to
// NVS if audit records must survive a power cut before they are delivered.
QueueHandle_t audit_queue = nullptr;
uint32_t      last_limits_request_ms = 0;
bool          limits_requested_once  = false;
String        limits_msg = "";         // one-shot message for the /limits page

// ============================================================
// Gateway helpers

Slot* findSlot(uint8_t id) {
  for (int i = 0; i < MAX_SLOTS; ++i) {
    if (slots[i].used && slots[i].id == id) return &slots[i];
  }
  return nullptr;
}

Slot* allocSlot(uint8_t id) {
  Slot* s = findSlot(id);
  if (s) return s;

  for (int i = 0; i < MAX_SLOTS; ++i) {
    if (!slots[i].used) {
      slots[i].used = true;
      slots[i].id = id;
      return &slots[i];
    }
  }
  return nullptr;
}

String fmtIST(uint32_t utc) {
  if (utc < 1600000000UL) return String("--:--:--");

  time_t t = (time_t)(utc + IST_OFFSET_SEC);
  struct tm tmv;
  gmtime_r(&t, &tmv);

  char buf[16];
  snprintf(buf, sizeof(buf), "%02d:%02d:%02d",
           tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
  return String(buf);
}

String wireTimestamp(uint32_t utc) {
  // Preserve the timestamp generated by the client device exactly. The
  // numeric UTC epoch is the authoritative event timestamp throughout the
  // UDP -> UART -> SD -> replay -> HTTP path.
  return String(utc);
}

// ============================================================
// UART protocol to the unchanged Waveshare SD logger

void sendWaveshareText(const char* text) {
  // UART not started yet (see WAVESHARE_UART_START_DELAY_MS): do not touch it.
  if (!waveshare_uart_ready) return;

  if (waveshare_tx_mutex != nullptr) {
    xSemaphoreTake(waveshare_tx_mutex, portMAX_DELAY);
  }

  WaveshareSerial.print(text);

  if (waveshare_tx_mutex != nullptr) {
    xSemaphoreGive(waveshare_tx_mutex);
  }
}

void sendFlowToWaveshare(uint8_t id, float flow, float volume,
                         uint32_t utc, uint32_t seq, uint8_t status) {
  // The existing logger expects exactly:
  // FLOW,timestamp,F1,F2,F3,F4,F5,STATUS
  // See the mapping in the file header.
  char line[128];
  snprintf(line, sizeof(line), "FLOW,%s,%.4f,%.4f,%lu,%lu,%u,%u\n",
           wireTimestamp(utc).c_str(),
           flow, volume,
           (unsigned long)utc,
           (unsigned long)seq,
           id, status);
  sendWaveshareText(line);
}

void sendInternetRestoredSignal() {
  // The existing SD sketch synchronizes on a 0 -> 1 status transition.
  // A zero-valued FLOW row with STATUS=1 is a control packet; the SD sketch
  // does not store it because it enters its status==1 branch.
  // This is only a mode-control packet; it is not a flow record and carries
  // no WT32-generated event timestamp.
  sendFlowToWaveshare(0, 0.0f, 0.0f, 0, 0, 1);
  Serial.println("[UART] Sent internet-restored signal to Waveshare.");
}

bool parseReturnedData(const String& line,
                       uint8_t& id, float& flow, float& volume,
                       uint32_t& utc, uint32_t& seq) {
  if (!line.startsWith("DATA,")) return false;

  // DATA,timestamp,F1,F2,F3,F4,F5
  String fields[7];
  int start = 0;

  for (int i = 0; i < 6; ++i) {
    int comma = line.indexOf(',', start);
    if (comma < 0) return false;
    fields[i] = line.substring(start, comma);
    start = comma + 1;
  }
  fields[6] = line.substring(start);

  if (fields[0] != "DATA") return false;

  flow = fields[2].toFloat();
  volume = fields[3].toFloat();
  utc = (uint32_t)fields[4].toInt();
  seq = (uint32_t)fields[5].toInt();
  id = (uint8_t)fields[6].toInt();

  return fields[2].length() > 0 && fields[3].length() > 0 &&
         fields[4].length() > 0 && fields[5].length() > 0 &&
         fields[6].length() > 0 && id > 0;
}

// ============================================================
// HTTP client

// POSTs a JSON body to the PC server. Returns the HTTP code (<= 0 = no answer).
int postJson(const char* path, const String& body) {
  String url = server_base_url + path;
  bool https = url.startsWith("https://");

  WiFiClient plain;
  WiFiClientSecure secure;
  // ponytail: certificate not verified (encrypted but not authenticated);
  // add secure.setCACert(...) if the server must be verified.
  if (https) secure.setInsecure();

  HTTPClient httpCli;
  bool begun = https ? httpCli.begin(secure, url) : httpCli.begin(plain, url);
  if (!begun) {
    Serial.println("[HTTP] begin() failed - check the server URL on /settings");
    return -1;
  }

  // Runs in the replay/audit tasks, so a slow server never blocks UDP/UART.
  // https needs longer for the TLS handshake.
  httpCli.setTimeout(https ? 5000 : 1500);
  httpCli.addHeader("Content-Type", "application/json");
  httpCli.addHeader("Accept", "application/json");

  int code = httpCli.POST((uint8_t*)body.c_str(), body.length());
  if (code <= 0) {
    Serial.printf("[HTTP] POST %s failed: %s\n", path,
                  httpCli.errorToString(code).c_str());
  }
  httpCli.end();
  return code;
}

bool postToServer(uint8_t id, float flow, float volume,
                  uint32_t utc, uint32_t seq) {
  String body = "{";
  body += "\"slave_id\":"  + String(id)        + ",";
  body += "\"flow_rate\":" + String(flow, 4)   + ",";
  body += "\"volume\":"    + String(volume, 4) + ",";
  body += "\"utc\":"       + String(utc)       + ",";
  body += "\"seq\":"       + String(seq)       + ",";
  // Do not use WT32 time here. This is the original client timestamp.
  body += "\"timestamp\":" + String(utc);
  body += "}";

  int code = postJson(SERVER_PATH, body);
  if (code > 0) {
    Serial.printf("[HTTP] POST id=%u seq=%lu -> %d\n",
                  id, (unsigned long)seq, code);
  }
  return code >= 200 && code < 300;
}

// ============================================================
// Interlock limits: HMI replies, audit log, web page / API

String jsonNumber(bool known, float v) {
  return known ? String(v, 3) : String("null");
}

bool postLimitAudit(const AuditRecord& r) {
  String body = "{";
  body += "\"flowmeter_id\":"   + String(r.id) + ",";
  body += "\"max_flow\":"       + String(r.new_flow, 3) + ",";
  body += "\"max_volume\":"     + String(r.new_volume, 3) + ",";
  body += "\"old_max_flow\":"   + jsonNumber(r.old_known, r.old_flow) + ",";
  body += "\"old_max_volume\":" + jsonNumber(r.old_known, r.old_volume) + ",";
  body += "\"changed_by\":\""  + String(r.by) + "\",";
  body += "\"gateway_ip\":\""  + ETH.localIP().toString() + "\",";
  body += "\"utc\":"            + String(r.utc);
  body += "}";

  int code = postJson(SERVER_LIMITS_PATH, body);
  Serial.printf("[AUDIT] FM%u limit change -> %d\n", r.id, code);
  return code >= 200 && code < 300;
}

// Delivers audit records in order; a record leaves the queue only after the
// server stored it.
void auditHttpTask(void*) {
  AuditRecord r;
  for (;;) {
    if (xQueuePeek(audit_queue, &r, portMAX_DELAY) != pdTRUE) continue;
    if (postLimitAudit(r)) xQueueReceive(audit_queue, &r, 0);
    else vTaskDelay(pdMS_TO_TICKS(AUDIT_RETRY_MS));
  }
}

// "LIMIT_OK,id,f,v" (change confirmed) or "LIMITS,id,f,v" (cache refresh).
void handleLimitReply(const String& line) {
  int c1 = line.indexOf(',');
  int c2 = line.indexOf(',', c1 + 1);
  int c3 = line.indexOf(',', c2 + 1);
  if (c1 < 0 || c2 < 0 || c3 < 0) return;

  int id = line.substring(c1 + 1, c2).toInt();
  int k = fmIndex(id);
  if (k < 0) return;
  float f = line.substring(c2 + 1, c3).toFloat();
  float v = line.substring(c3 + 1).toFloat();

  LimitCache& c = limit_cache[k];

  if (line.startsWith("LIMIT_OK,")) {
    LimitRequest& q = limit_req[k];
    AuditRecord r = {};
    r.id = (uint8_t)id;
    r.old_known  = c.known;
    r.old_flow   = c.max_flow;
    r.old_volume = c.max_volume;
    r.new_flow   = f;
    r.new_volume = v;
    uint32_t now = (uint32_t)time(nullptr);
    r.utc = now >= 1600000000UL ? now : 0;
    // A late confirmation (after the timeout) is still a real change: log it.
    strncpy(r.by, q.by[0] ? q.by : "unknown", sizeof(r.by) - 1);
    q.active = false;

    if (audit_queue == nullptr || xQueueSend(audit_queue, &r, 0) != pdTRUE)
      Serial.println("[AUDIT] Queue full - limit change NOT logged on server!");

    limits_msg = "Flowmeter " + String(id) + ": new limits saved on HMI and active.";
    Serial.printf("[LIMITS] FM%d confirmed by HMI: max_flow=%.3f max_volume=%.3f\n",
                  id, f, v);
  }

  c.known = true;
  c.max_flow = f;
  c.max_volume = v;
}

// Strict number parser for user input: whole text must be a number >= 0.
bool parseLimitArg(const String& s, float& out) {
  if (s.length() == 0) return false;
  char* end = nullptr;
  out = strtof(s.c_str(), &end);
  return end != nullptr && *end == '\0' && isfinite(out) &&
         out >= 0.0f && out <= LIMIT_MAX_VALUE;
}

// Sends one limit change to the HMI. Returns "" when sent, else the reason.
String requestLimitChange(int id, const String& flowArg, const String& volArg) {
  int k = fmIndex(id);
  if (k < 0) return "flowmeter id must be " + String(FIRST_FM_ID) + ".." +
                    String(FIRST_FM_ID + NUM_FLOWMETERS - 1);

  float f, v;
  if (!parseLimitArg(flowArg, f) || !parseLimitArg(volArg, v))
    return "max_flow and max_volume must be numbers >= 0 (0 = check off)";

  LimitRequest& q = limit_req[k];
  if (q.active) return "previous change of this flowmeter is still waiting for the HMI";

  q.active = true;
  q.sent_ms = millis();
  snprintf(q.by, sizeof(q.by), "%s (%s)",
           http.client().remoteIP().toString().c_str(), LIMITS_USER);

  char line[80];
  snprintf(line, sizeof(line), "LIMIT,%d,%.3f,%.3f\n", id, f, v);
  sendWaveshareText(line);
  Serial.printf("[LIMITS] FM%d change requested by %s: %s", id, q.by, line);
  return "";
}

// Called from loop(): request timeouts + keeping the cache filled.
void serviceLimits() {
  uint32_t now = millis();
  bool all_known = true;

  for (int i = 0; i < NUM_FLOWMETERS; ++i) {
    if (!limit_cache[i].known) all_known = false;

    LimitRequest& q = limit_req[i];
    if (q.active && now - q.sent_ms > LIMIT_ACK_TIMEOUT_MS) {
      q.active = false;   // keep q.by: a late LIMIT_OK is still audited
      limits_msg = "Flowmeter " + String(i + FIRST_FM_ID) +
                   ": HMI did not confirm the change - check the HMI link and retry.";
      Serial.printf("[LIMITS] FM%d: no confirmation from HMI\n", i + FIRST_FM_ID);
    }
  }

  uint32_t wait = all_known ? LIMITS_REFRESH_MS : LIMITS_RETRY_MS;
  if (!limits_requested_once || now - last_limits_request_ms >= wait) {
    limits_requested_once = true;
    last_limits_request_ms = now;
    sendWaveshareText("LIMITS?\n");
  }
}

bool limitsAuthorized() {
  if (http.authenticate(LIMITS_USER, LIMITS_PASS)) return true;
  http.requestAuthentication();
  return false;
}

void handleLimitsPage() {
  bool any_pending = false;
  for (int i = 0; i < NUM_FLOWMETERS; ++i) any_pending |= limit_req[i].active;

  String h;
  h += F("<!doctype html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>");
  if (any_pending) h += F("<meta http-equiv='refresh' content='2;url=/limits'>");
  h += F("<title>Interlock limits</title><style>"
         "body{font-family:system-ui,Arial;margin:24px;background:#f4f6f8}"
         ".row{background:#fff;padding:12px;margin:8px 0;border-radius:6px;"
         "box-shadow:0 1px 3px rgba(0,0,0,.1)}"
         "input{width:110px;margin:0 12px 0 4px}"
         ".msg{background:#fff8e1;padding:8px;border-radius:4px}"
         ".pend{color:#b36b00;font-weight:bold}"
         "code{background:#eef;padding:1px 5px;border-radius:3px}"
         "</style></head><body>"
         "<h1>Interlock limits</h1><p><a href='/'>&larr; Live data</a></p>");

  if (limits_msg.length()) {
    h += "<p class='msg'>" + limits_msg + "</p>";
    limits_msg = "";
  }

  h += F("<p>A flowmeter is interlocked when flow &gt; peak flow OR volume &gt; "
         "max volume. Enter 0 to switch a check off. Saving needs the login.</p>");

  for (int i = 0; i < NUM_FLOWMETERS; ++i) {
    const LimitCache& c = limit_cache[i];
    String id = String(i + FIRST_FM_ID);
    h += "<form class='row' method='post' action='/limits'>";
    h += "<b>Flowmeter " + id + "</b> &nbsp; current: ";
    h += c.known ? (String(c.max_flow, 3) + " m&sup3;/h, " +
                    String(c.max_volume, 3) + " m&sup3;")
                 : String("unknown (waiting for HMI)");
    if (limit_req[i].active) h += " <span class='pend'>saving...</span>";
    h += "<br><input type='hidden' name='id' value='" + id + "'>";
    h += "Peak flow (m&sup3;/h)<input type='number' step='any' min='0' "
         "name='max_flow' required value='" + (c.known ? String(c.max_flow, 3) : String("")) + "'>";
    h += "Max volume (m&sup3;)<input type='number' step='any' min='0' "
         "name='max_volume' required value='" + (c.known ? String(c.max_volume, 3) : String("")) + "'>";
    h += "<button type='submit'>Save</button></form>";
  }

  h += F("<p>API: <code>GET /api/limits</code> &nbsp; "
         "<code>POST /api/limits id=5&amp;max_flow=25&amp;max_volume=5000</code> "
         "(HTTP Basic auth)</p></body></html>");
  http.send(200, "text/html", h);
}

void handleLimitsForm() {
  if (!limitsAuthorized()) return;
  int id = http.arg("id").toInt();
  String err = requestLimitChange(id, http.arg("max_flow"), http.arg("max_volume"));
  limits_msg = err.length() ? "Not changed: " + err
                            : "Flowmeter " + String(id) + ": sent to HMI, waiting for confirmation...";
  http.sendHeader("Location", "/limits");
  http.send(303, "text/plain", "");
}

void handleLimitsApiGet() {
  String j = "[";
  for (int i = 0; i < NUM_FLOWMETERS; ++i) {
    const LimitCache& c = limit_cache[i];
    if (i) j += ",";
    j += "{\"id\":" + String(i + FIRST_FM_ID) +
         ",\"known\":" + (c.known ? "true" : "false") +
         ",\"max_flow\":" + jsonNumber(c.known, c.max_flow) +
         ",\"max_volume\":" + jsonNumber(c.known, c.max_volume) +
         ",\"pending\":" + (limit_req[i].active ? "true" : "false") + "}";
  }
  j += "]";
  http.send(200, "application/json", j);
}

void handleLimitsApiPost() {
  if (!limitsAuthorized()) return;
  String err = requestLimitChange(http.arg("id").toInt(),
                                  http.arg("max_flow"), http.arg("max_volume"));
  if (err.length())
    http.send(400, "application/json", "{\"ok\":false,\"error\":\"" + err + "\"}");
  else
    http.send(202, "application/json",
              "{\"ok\":true,\"status\":\"sent to HMI; GET /api/limits shows it once confirmed\"}");
}

// ============================================================
// Network settings page (/settings): static IP + server URL, saved in NVS

static const char* NET_PREFS = "wt32net";

// Discovery: tools/find_flow_clients.py broadcasts "BBPL_DISCOVER" to UDP 4211;
// the WT32 answers with its panel, MAC and IP mode (same as the flow clients).
static const uint16_t DISCOVERY_PORT = 4211;
WiFiUDP discovery;

void serviceDiscovery() {
  if (discovery.parsePacket() <= 0) return;
  char buf[16] = {0};
  discovery.read(buf, sizeof(buf) - 1);
  if (strncmp(buf, "BBPL_DISCOVER", 13) != 0) return;
  char reply[80];
  snprintf(reply, sizeof(reply), "WT32-FM%d-%d,%s,%s", FIRST_FM_ID,
           FIRST_FM_ID + NUM_FLOWMETERS - 1, ETH.macAddress().c_str(),
           use_static_ip ? "STATIC" : "DHCP");
  discovery.beginPacket(discovery.remoteIP(), discovery.remotePort());
  discovery.write((const uint8_t*)reply, strlen(reply));
  discovery.endPacket();
}
uint32_t restart_at_ms = 0;    // != 0: restart pending after saving settings

void loadIp(Preferences& p, const char* key, IPAddress& ip) {
  IPAddress v;
  if (p.isKey(key) && v.fromString(p.getString(key, ""))) ip = v;
}

// Replaces the factory defaults with the values saved on /settings.
void loadNetSettings() {
  Preferences p;
  if (!p.begin(NET_PREFS, true)) return;     // nothing saved yet
  use_static_ip = p.getBool("static", p.isKey("ip"));   // older saves: IP saved = static
  loadIp(p, "ip",   local_ip);
  loadIp(p, "gw",   gateway);
  loadIp(p, "mask", subnet);
  loadIp(p, "dns1", dns1);
  loadIp(p, "dns2", dns2);
  if (p.isKey("url")) server_base_url = p.getString("url", DEFAULT_SERVER_BASE_URL);
  p.end();
}

String htmlEscape(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '"') o += "&quot;";
    else if (c == '\'') o += "&#39;";
    else o += c;
  }
  return o;
}

void addSettingsField(String& h, const char* label, const char* name, const String& v) {
  h += "<label>"; h += label;
  h += "<input name='"; h += name; h += "' value='"; h += htmlEscape(v); h += "'></label>";
}

void sendSettingsPage(const String& msg) {
  String h;
  h += F("<!doctype html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<title>WT32 network settings</title><style>"
         "body{font-family:system-ui,Arial;margin:24px;background:#f4f6f8;max-width:560px}"
         "fieldset{background:#fff;border:1px solid #ddd;border-radius:6px;margin:10px 0}"
         "label{display:block;margin:8px 0 2px}input{width:100%;padding:6px;box-sizing:border-box}"
         ".msg{background:#fff8e1;padding:8px;border-radius:4px}"
         "button{padding:10px 20px;margin-top:8px}</style></head><body>"
         "<h1>WT32 network settings</h1><p><a href='/'>&larr; Live data</a></p>");
  if (msg.length()) h += "<p class='msg'>" + msg + "</p>";

  // In DHCP mode the fields show the current lease, so switching to static
  // keeps the address the WT32 has now unless it is edited.
  bool st = use_static_ip;
  h += "<form method='post' action='/settings'><fieldset><legend>Ethernet</legend>";
  h += "<input type='radio' name='static' value='0'"; h += st ? "" : " checked";
  h += "> DHCP &nbsp; <input type='radio' name='static' value='1'"; h += st ? " checked" : "";
  h += "> Static IP (fields below)";
  addSettingsField(h, "IP address",  "ip",   (st ? local_ip : ETH.localIP()).toString());
  addSettingsField(h, "Gateway",     "gw",   (st ? gateway  : ETH.gatewayIP()).toString());
  addSettingsField(h, "Subnet mask", "mask", (st ? subnet   : ETH.subnetMask()).toString());
  addSettingsField(h, "DNS 1",       "dns1", (st ? dns1     : ETH.dnsIP(0)).toString());
  addSettingsField(h, "DNS 2",       "dns2", (st ? dns2     : ETH.dnsIP(1)).toString());
  h += "</fieldset><fieldset><legend>PC server</legend>";
  addSettingsField(h, "Server base URL (http:// or https://, without /api/...)",
                   "url", server_base_url);
  h += F("</fieldset><button type='submit'>Save and restart</button></form>"
         "<p>After a restart the WT32 answers on the new IP. If it cannot be "
         "reached, send <code>factory</code> on its USB serial monitor (115200) "
         "to go back to the factory defaults.</p></body></html>");
  http.send(200, "text/html", h);
}

void handleSettingsPage() {
  if (!limitsAuthorized()) return;
  sendSettingsPage("");
}

void handleSettingsSave() {
  if (!limitsAuthorized()) return;

  static const char* keys[]  = {"ip", "gw", "mask", "dns1", "dns2"};
  static const char* names[] = {"IP address", "Gateway", "Subnet mask", "DNS 1", "DNS 2"};
  bool st = http.arg("static") == "1";
  IPAddress ips[5];
  for (int i = 0; st && i < 5; ++i) {
    if (!ips[i].fromString(http.arg(keys[i])) || http.arg(keys[i]).length() > 15) {
      sendSettingsPage(String("Not saved: ") + names[i] + " is not a valid IP address.");
      return;
    }
  }

  String url = http.arg("url");
  url.trim();
  while (url.endsWith("/")) url.remove(url.length() - 1);
  if (url.length() > 120 ||
      !(url.startsWith("http://") || url.startsWith("https://")) ||
      url.indexOf(' ') >= 0) {
    sendSettingsPage("Not saved: server URL must start with http:// or https://");
    return;
  }

  Preferences p;
  if (!p.begin(NET_PREFS, false)) {
    sendSettingsPage("Not saved: settings storage unavailable.");
    return;
  }
  bool ok = true;
  ok &= p.putBool("static", st) > 0;
  for (int i = 0; st && i < 5; ++i) ok &= p.putString(keys[i], ips[i].toString()) > 0;
  ok &= p.putString("url", url) > 0;
  p.end();
  if (!ok) {
    sendSettingsPage("Not saved: settings write failed.");
    return;
  }

  http.send(200, "text/html",
            "<!doctype html><meta charset='utf-8'><p>Saved. The WT32 restarts now "
            "and will answer on " + (st ? "http://" + ips[0].toString() + "/" :
            String("a DHCP address (find it with find_flow_clients.py)")) + "</p>");
  Serial.printf("[SETTINGS] Saved: ip=%s url=%s - restarting\n",
                st ? ips[0].toString().c_str() : "DHCP", url.c_str());
  restart_at_ms = millis() + 1500;       // let the reply leave first
}

void sendReplayReply(uint8_t id, uint32_t seq, bool ok) {
  char line[64];
  if (ok) {
    snprintf(line, sizeof(line), "ACK,%u,%lu\n",
             id, (unsigned long)seq);
  } else {
    snprintf(line, sizeof(line), "NACK,%u,%lu\n",
             id, (unsigned long)seq);
  }
  sendWaveshareText(line);
}

void replayHttpTask(void*) {
  ReplayRecord record;

  for (;;) {
    if (xQueueReceive(replay_queue, &record, portMAX_DELAY) != pdTRUE) {
      continue;
    }

    bool ok = postToServer(record.id, record.flow, record.volume,
                           record.utc, record.seq);
    sendReplayReply(record.id, record.seq, ok);

    if (!ok) {
      Serial.printf("[REPLAY] HTTP failed; DATA retained on SD id=%u seq=%lu\n",
                    record.id, (unsigned long)record.seq);
    }
  }
}

void processWaveshareUART() {
  if (!waveshare_uart_ready) return;

  while (WaveshareSerial.available()) {
    char c = (char)WaveshareSerial.read();

    if (c == '\n') {
      waveshare_line.trim();

      if (waveshare_line.startsWith("DATA,")) {
        uint8_t id;
        float flow;
        float volume;
        uint32_t utc;
        uint32_t seq;

        if (parseReturnedData(waveshare_line, id, flow, volume, utc, seq)) {
          Serial.printf("[SD->WT32] DATA id=%u flow=%.2f vol=%.2f seq=%lu\n",
                        id, flow, volume, (unsigned long)seq);

          ReplayRecord record = {id, flow, volume, utc, seq};
          if (replay_queue == nullptr ||
              xQueueSend(replay_queue, &record, 0) != pdTRUE) {
            Serial.println("[REPLAY] Queue full; returning NACK.");
            sendReplayReply(id, seq, false);
          } else {
            Serial.println("[REPLAY] Queued for HTTP delivery.");
          }
        } else {
          Serial.print("[UART] Invalid DATA packet: ");
          Serial.println(waveshare_line);
        }
      } else if (waveshare_line.startsWith("LIMIT_OK,") ||
                 waveshare_line.startsWith("LIMITS,")) {
        handleLimitReply(waveshare_line);
      } else if (waveshare_line.startsWith("LIMIT_ERR,")) {
        int id = waveshare_line.substring(10).toInt();
        if (fmIndex(id) >= 0) limit_req[fmIndex(id)].active = false;
        limits_msg = "HMI rejected the change (" + waveshare_line + ").";
        Serial.print("[LIMITS] ");
        Serial.println(waveshare_line);
      } else if (waveshare_line.startsWith("END_OFFLINE_DATA")) {
        if (waveshare_line.indexOf("INCOMPLETE") >= 0)
          Serial.println("[SD->WT32] Offline-data replay incomplete; rows retained.");
        else
          Serial.println("[SD->WT32] Offline-data replay finished.");
      } else if (waveshare_line.length() > 0) {
        Serial.print("[WAVESHARE] ");
        Serial.println(waveshare_line);
      }

      waveshare_line = "";
    } else if (c != '\r') {
      waveshare_line += c;
      if (waveshare_line.length() > 220) {
        Serial.println("[ERROR] Waveshare UART line too long.");
        waveshare_line = "";
      }
    }
  }
}

// Starts the Waveshare UART once WAVESHARE_UART_START_DELAY_MS has elapsed
// since power-up. Called from loop(), so Ethernet/NTP/UDP/HTTP start normally
// in the meantime. Until then GPIO17 is left untouched (high impedance).
void startWaveshareUartIfDue() {
  if (waveshare_uart_ready) return;
  if (millis() < WAVESHARE_UART_START_DELAY_MS) return;

  WaveshareSerial.begin(
    WAVESHARE_BAUD,
    SERIAL_8N1,
    WAVESHARE_UART_RX,
    WAVESHARE_UART_TX
  );
  waveshare_uart_ready = true;

  Serial.println("[UART] Waveshare UART started after startup delay.");
  Serial.println("[UART] Waveshare link: WT32 GPIO17 TX -> Waveshare RX");
  Serial.println("[UART]                  WT32 GPIO5 RX <- Waveshare TX");

  // Initialize the SD logger's status state. This is harmless if its status
  // is already 1, and allows it to replay any rows left from a prior boot.
  // It must be sent here (not at the end of setup) because the UART did not
  // exist earlier and the packet would have been lost.
  if (internet_available) {
    sendInternetRestoredSignal();
  }
}

// ============================================================
// Existing HTTP dashboard

String pageHtml() {
  String h;
  h += F("<!doctype html><html><head><meta charset='utf-8'>"
         "<meta http-equiv='refresh' content='2'>"
         "<title>WT32 Flowmeter Gateway</title>"
         "<style>"
         "body{font-family:system-ui,Arial;margin:24px;background:#f4f6f8}"
         "h1{margin-top:0}"
         "table{border-collapse:collapse;width:100%;background:#fff;"
         "box-shadow:0 1px 3px rgba(0,0,0,.1)}"
         "th,td{padding:8px 12px;border-bottom:1px solid #e6e6e6;text-align:left}"
         "th{background:#2c3e50;color:#fff}"
         "tr:hover{background:#f0f7ff}.local{background:#fff8e1}"
         "code{background:#eef;padding:1px 5px;border-radius:3px}"
         "</style></head><body>");
  h += F("<h1>WT32 Flowmeter Gateway</h1>");
  h += "<p>IP: " + ETH.localIP().toString();
  h += " | Uptime: " + String(millis() / 1000);
  h += " s | Internet signal: <b>";
  h += internet_available ? "1 (AVAILABLE)" : "0 (UNAVAILABLE)";
  h += "</b></p>";

  h += "<p>PC server: <code>";
  h += server_base_url + SERVER_PATH + "</code> | "
       "<a href='/limits'>Interlock limits</a> | "
       "<a href='/settings'>Network settings</a></p>";

  h += F("<table><tr><th>Flowmeter</th><th>Flow (m³/h)</th>"
         "<th>Volume (m³)</th><th>IST</th><th>Seq</th>"
         "<th>Age (s)</th><th>Source</th></tr>");

  uint32_t now = millis();
  for (int i = 0; i < MAX_SLOTS; ++i) {
    Slot& s = slots[i];
    if (!s.used) continue;

    uint32_t age = (now - s.last_rx) / 1000;
    bool isLocal = (s.id == local_id);

    h += isLocal ? "<tr class='local'>" : "<tr>";
    h += "<td><b>" + String(s.id) + "</b>";
    if (isLocal) h += " (LOCAL)";
    h += "</td>";
    h += "<td>" + String(s.flow, 2) + "</td>";
    h += "<td>" + String(s.volume, 2) + "</td>";
    h += "<td>" + fmtIST(s.utc) + "</td>";
    h += "<td>" + String(s.seq) + "</td>";
    h += "<td>" + String(age) + "</td>";
    h += "<td>" + (isLocal ? String("LOCAL") : s.from.toString()) + "</td>";
    h += "</tr>";
  }

  h += F("</table></body></html>");
  return h;
}

void handleRoot() {
  http.send(200, "text/html", pageHtml());
}

void handleJson() {
  String j = "[";
  bool first = true;

  for (int i = 0; i < MAX_SLOTS; ++i) {
    Slot& s = slots[i];
    if (!s.used) continue;
    if (!first) j += ",";
    first = false;

    j += "{\"id\":" + String(s.id) +
         ",\"flow\":" + String(s.flow, 3) +
         ",\"volume\":" + String(s.volume, 3) +
         ",\"utc\":" + String(s.utc) +
         ",\"seq\":" + String(s.seq) +
         ",\"age_s\":" + String((millis() - s.last_rx) / 1000) + "}";
  }

  j += "]";
  http.send(200, "application/json", j);
}

// ============================================================
// Serial commands

void setInternetAvailability(bool available) {
  internet_available = available;

  Serial.printf("[MODE] Internet signal = %u\n", available ? 1 : 0);

  if (available) {
    sendInternetRestoredSignal();
  }
}

void startLocalGeneratorFromCommand(const String& rest) {
  long v = rest.toInt();
  if (v < 1 || v > 255) {
    Serial.println("Invalid id (must be 1..255)");
    return;
  }

  local_id = (uint8_t)v;
  if (!local_running) {
    local_running = true;
    last_send = 0;
    Serial.printf("Local state: RUNNING as flowmeter #%u\n", local_id);
  } else {
    Serial.printf("Local id changed to #%u\n", local_id);
  }
}

void handleSerialCommand(String line) {
  line.trim();
  if (line.length() == 0) return;

  // Requested internet-status signals.
  if (line == "0") {
    setInternetAvailability(false);
    return;
  }
  if (line == "1") {
    setInternetAvailability(true);
    return;
  }

  // Original local-generator command remains available as "1 <id>".
  if (line.startsWith("1 ")) {
    String rest = line.substring(1);
    rest.trim();
    startLocalGeneratorFromCommand(rest);
    return;
  }

  if (line.equalsIgnoreCase("stop")) {
    local_running = false;
    Serial.println("Local state: STOPPED");
    return;
  }

  if (line.equalsIgnoreCase("factory")) {
    Preferences p;
    p.begin(NET_PREFS, false);
    p.clear();
    p.end();
    Serial.println("Network settings erased - restarting with factory defaults.");
    delay(200);
    ESP.restart();
  }

  Serial.println("Commands: 0 | 1 | 1 <id> | stop | factory");
}

void processSerial() {
  while (Serial.available()) {
    int c = Serial.read();
    if (c == '\r') continue;

    if (c == '\n') {
      handleSerialCommand(cmd_buf);
      cmd_buf = "";
    } else {
      cmd_buf += (char)c;
      if (cmd_buf.length() > 32) cmd_buf = "";
    }
  }
}

// ============================================================
// Setup and loop

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n=== WT32-ETH01 UDP Gateway + Waveshare SD Bridge ===");

  // NOTE: WaveshareSerial.begin() is intentionally NOT called here.
  // It is started from loop() after WAVESHARE_UART_START_DELAY_MS so that
  // GPIO17 does not drive the Waveshare's I2C data line during its startup.
  waveshare_tx_mutex = xSemaphoreCreateMutex();
  replay_queue = xQueueCreate(REPLAY_QUEUE_LENGTH, sizeof(ReplayRecord));
  if (waveshare_tx_mutex == nullptr || replay_queue == nullptr) {
    Serial.println("[FATAL] Cannot initialize UART/HTTP replay resources.");
    while (true) delay(1000);
  }
  xTaskCreate(
    replayHttpTask,
    "replay-http",
    8192,
    nullptr,
    1,
    nullptr
  );
  audit_queue = xQueueCreate(AUDIT_QUEUE_LENGTH, sizeof(AuditRecord));
  if (audit_queue == nullptr ||
      xTaskCreate(auditHttpTask, "limit-audit", 8192, nullptr, 1, nullptr) != pdPASS) {
    Serial.println("[FATAL] Cannot initialize limit audit task.");
    while (true) delay(1000);
  }
  Serial.printf("[UART] Waveshare UART will start %lu s after power-up.\n",
                (unsigned long)(WAVESHARE_UART_START_DELAY_MS / 1000UL));

  // ---- Ethernet ----
  if (!ETH.begin(ETH_PHY_TYPE, ETH_PHY_ADDR, ETH_PHY_MDC, ETH_PHY_MDIO,
                 ETH_PHY_POWER, ETH_CLK_MODE)) {
    Serial.println("ETH.begin() failed");
  }
  loadNetSettings();
  if (use_static_ip) ETH.config(local_ip, gateway, subnet, dns1, dns2);

  Serial.printf("Waiting for link (%s)", use_static_ip ? "static IP" : "DHCP");
  unsigned long t0 = millis();
  while ((!ETH.linkUp() || ETH.localIP() == IPAddress(0, 0, 0, 0)) &&
         millis() - t0 < 20000) {
    Serial.print(".");
    delay(300);
  }
  Serial.println();
  Serial.print("ETH IP : "); Serial.println(ETH.localIP());
  Serial.print("GW     : "); Serial.println(ETH.gatewayIP());
  Serial.print("Mask   : "); Serial.println(ETH.subnetMask());

  // ---- NTP (UTC) ----
  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  Serial.print("Syncing NTP");
  t0 = millis();
  while (time(nullptr) < 1600000000UL && millis() - t0 < 10000) {
    Serial.print(".");
    delay(500);
  }
  Serial.println();
  time_t now = time(nullptr);
  Serial.printf("NTP: %s\n", now > 1600000000UL ? "OK" : "FAILED (utc=0)");

  if (udp.begin(UDP_PORT)) Serial.printf("UDP RX : 0.0.0.0:%u\n", UDP_PORT);
  else Serial.println("UDP begin failed");
  discovery.begin(DISCOVERY_PORT);

  http.on("/", handleRoot);
  http.on("/data", handleJson);
  http.on("/limits", HTTP_GET, handleLimitsPage);
  http.on("/limits", HTTP_POST, handleLimitsForm);
  http.on("/api/limits", HTTP_GET, handleLimitsApiGet);
  http.on("/api/limits", HTTP_POST, handleLimitsApiPost);
  http.on("/settings", HTTP_GET, handleSettingsPage);
  http.on("/settings", HTTP_POST, handleSettingsSave);
  http.begin();
  Serial.println("HTTP   : :80");

  Serial.printf("HTTP TX: -> %s%s\n", server_base_url.c_str(), SERVER_PATH);
  Serial.println("Commands: 0=offline, 1=online, 1 <id>=start local, stop, factory");
  Serial.print("Dashboard: http://");
  Serial.println(ETH.localIP());

  // The initial "internet restored" signal is sent by
  // startWaveshareUartIfDue() once the delayed UART start has happened.
}

void loop() {
  startWaveshareUartIfDue();
  http.handleClient();
  serviceDiscovery();
  if (restart_at_ms != 0 && (int32_t)(millis() - restart_at_ms) >= 0) ESP.restart();
  processSerial();
  processWaveshareUART();
  serviceLimits();

  // ---- UDP RX from PC clients ----
  // Print a diagnostic for every datagram.  UDP sendto() succeeding on the
  // PC only proves that the PC handed the datagram to its network stack; it
  // does not prove that this WT32 received it.
  int sz = udp.parsePacket();
  if (sz > 0) {
    IPAddress sender = udp.remoteIP();
    Serial.printf("[UDP] datagram from %s:%u, %d bytes\n",
                  sender.toString().c_str(), udp.remotePort(), sz);

    if (sz != (int)sizeof(FlowPacket)) {
      // Drain an incompatible datagram so it cannot remain pending.
      uint8_t discard[64];
      while (udp.available()) udp.read(discard, sizeof(discard));
      Serial.printf("[UDP] ignored: expected exactly %u bytes\n",
                    (unsigned)sizeof(FlowPacket));
    } else {
      FlowPacket pkt;
      int n = udp.read((char*)&pkt, sizeof(pkt));

      if (n == sizeof(pkt)) {
        Slot* s = allocSlot(pkt.slave_id);
        if (s) {
          s->flow = pkt.flow_rate;
          s->volume = pkt.volume;
          s->utc = pkt.utc_epoch;
          s->seq = pkt.seq;
          s->last_rx = millis();
          s->from = udp.remoteIP();

          Serial.printf("[RX] from %s id=%u flow=%.2f vol=%.2f ist=%s seq=%lu\n",
                        s->from.toString().c_str(), pkt.slave_id,
                        pkt.flow_rate, pkt.volume,
                        fmtIST(pkt.utc_epoch).c_str(),
                        (unsigned long)pkt.seq);

        sendFlowToWaveshare(pkt.slave_id, pkt.flow_rate, pkt.volume,
                            pkt.utc_epoch, pkt.seq,
                            internet_available ? 1 : 0);
      }
      } else {
        Serial.printf("[UDP] read failed: got %d of %u bytes\n",
                      n, (unsigned)sizeof(FlowPacket));
      }
    }
  }

  // ---- Original local generator, now routed according to 0/1 status ----
  if (local_running && millis() - last_send >= SEND_INTERVAL_MS) {
    last_send = millis();
    seq_local++;

    float flow = random(0, 501) / 10.0f;
    float volume = random(0, 4000) / 10.0f;
    uint32_t utc = (uint32_t)time(nullptr);
    if (utc < 1600000000UL) utc = 0;

    Slot* s = allocSlot(local_id);
    if (s) {
      s->flow = flow;
      s->volume = volume;
      s->utc = utc;
      s->seq = seq_local;
      s->last_rx = millis();
      s->from = ETH.localIP();
    }

    sendFlowToWaveshare(local_id, flow, volume, utc, seq_local,
                        internet_available ? 1 : 0);
  }
}
