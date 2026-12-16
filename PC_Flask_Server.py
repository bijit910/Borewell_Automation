#!/usr/bin/env python3
"""
Flow Server - PC side HTTP receiver
-----------------------------------
- Binds HTTP 0.0.0.0:5000
      * Accepts POST /api/flow  with JSON body
          { slave_id, flow_rate, volume, utc, seq, timestamp }
        exactly as sent by flow_client.py's HttpForwarder
      * Accepts POST /api/limits from the WT32-ETH01 (interlock-limit audit)
          { flowmeter_id, max_flow, max_volume, old_max_flow, old_max_volume,
            changed_by, gateway_ip, utc }
        GET /api/limits returns the current limit of every flowmeter + history
- SQLite database (DB_FILE, stdlib sqlite3) with two tables:
      flow_samples      every flow + volume sample received
      interlock_limits  every interlock-limit change + time it was received
- Prints every received sample to console
- Auto-detects the server's own LAN IP and prints the exact URL
  clients should POST to (handy when the PC is on DHCP)
- Dashboard on :8080 (dashboard.html: live flowmeter cards, flow + volume
  trend charts, interlock limits, audit log, light/dark) fed by
  GET /api/dashboard?range=<seconds>; /data keeps the old live JSON
- Flowmeter groups (dashboard is shown group-wise), managed from the
  dashboard or via the API on :8080:
      GET /api/groups | POST /api/groups {name, flowmeters:[ids]}
      PUT /api/groups/<id> {name, flowmeters} | DELETE /api/groups/<id>
  A flowmeter belongs to at most one group. First run creates
  Group 1 = FM1..4 and Group 2 = FM5..9 (DEFAULT_GROUPS).
- No UDP, no CSV
"""

import json
import os
import socket
import sqlite3
import threading
import time
from urllib.parse import parse_qs, urlsplit
from datetime import datetime, timezone, timedelta
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# ---------------------------------------------------------------------------
API_PORT       = 5000      # flow_client.py POSTs here
DASHBOARD_PORT = 8080      # browser opens this
IST            = timezone(timedelta(hours=5, minutes=30))
DB_FILE        = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "bbpl_flow.db")
DASHBOARD_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "dashboard.html")
STALE_S        = 15        # no sample for this long -> flowmeter shown offline
MAX_GROUP_SIZE = 8         # dashboard has 8 distinguishable series colours
DEFAULT_GROUPS = [("Group 1", [1, 2, 3, 4]), ("Group 2", [5, 6, 7, 8, 9])]

# ---------------------------------------------------------------------------
# Shared state (thread-safe)
# ---------------------------------------------------------------------------
lock  = threading.Lock()
slots = {}    # slave_id -> dict
db    = None  # sqlite3 connection, opened in main(); use only under `lock`

SCHEMA = """
CREATE TABLE IF NOT EXISTS flow_samples (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    slave_id         INTEGER NOT NULL,
    flow_rate        REAL    NOT NULL,
    volume           REAL    NOT NULL,
    utc              INTEGER,
    seq              INTEGER,
    client_timestamp TEXT,
    source_ip        TEXT,
    received_at      TEXT    NOT NULL,
    ts               INTEGER             -- event time (UTC epoch) for charts
);
CREATE TABLE IF NOT EXISTS interlock_limits (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    flowmeter_id     INTEGER NOT NULL,
    max_flow         REAL    NOT NULL,
    max_volume       REAL    NOT NULL,
    old_max_flow     REAL,
    old_max_volume   REAL,
    changed_by       TEXT,
    gateway_ip       TEXT,
    source_ip        TEXT,
    device_utc       INTEGER,
    received_at      TEXT    NOT NULL
);
CREATE TABLE IF NOT EXISTS flowmeter_groups (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    name             TEXT    NOT NULL UNIQUE,
    created_at       TEXT    NOT NULL
);
CREATE TABLE IF NOT EXISTS group_members (
    flowmeter_id     INTEGER PRIMARY KEY,     -- one group per flowmeter
    group_id         INTEGER NOT NULL
                     REFERENCES flowmeter_groups(id) ON DELETE CASCADE
);
"""


def open_db(path=DB_FILE):
    conn = sqlite3.connect(path, check_same_thread=False)
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA foreign_keys = ON")
    conn.executescript(SCHEMA)
    # Databases from the previous version have no event-time column.
    cols = [r[1] for r in conn.execute("PRAGMA table_info(flow_samples)")]
    if "ts" not in cols:
        conn.execute("ALTER TABLE flow_samples ADD COLUMN ts INTEGER")
        conn.execute("UPDATE flow_samples SET ts = CASE WHEN utc >= 1600000000 "
                     "THEN utc ELSE CAST(strftime('%s', received_at) AS INTEGER) END")
    conn.execute("CREATE INDEX IF NOT EXISTS idx_flow_samples_ts ON flow_samples(ts)")
    # Default groups only once, so deleting all groups later is respected.
    if conn.execute("PRAGMA user_version").fetchone()[0] < 1:
        for name, fms in DEFAULT_GROUPS:
            save_group(conn, None, name, fms)
        conn.execute("PRAGMA user_version = 2")
    if conn.execute("PRAGMA user_version").fetchone()[0] < 2:
        # Panel split moved FM5 to Panel 2: move it to "Group 2" if the
        # first-run groups are still in use (user-made groups are left alone).
        conn.execute("UPDATE group_members SET group_id = (SELECT id FROM "
                     "flowmeter_groups WHERE name = 'Group 2') WHERE flowmeter_id = 5 "
                     "AND group_id = (SELECT id FROM flowmeter_groups WHERE name = 'Group 1') "
                     "AND EXISTS (SELECT 1 FROM flowmeter_groups WHERE name = 'Group 2')")
        conn.execute("PRAGMA user_version = 2")
    conn.commit()
    return conn


def now_ist():
    return datetime.now(IST).isoformat(timespec="seconds")


def ist_str(utc_epoch):
    if utc_epoch < 1_600_000_000:
        return "--:--:--"
    return datetime.fromtimestamp(utc_epoch, IST).strftime("%H:%M:%S")


def update_slot(slave_id, flow, volume, utc, seq, timestamp, src_ip):
    now = time.time()
    # Event time: the device's UTC when its clock is synced, so rows replayed
    # from the HMI SD card after an outage are charted where they happened.
    ts = utc if utc >= 1_600_000_000 else int(now)
    with lock:
        if db is not None:
            db.execute(
                "INSERT INTO flow_samples (slave_id, flow_rate, volume, utc, "
                "seq, client_timestamp, source_ip, received_at, ts) "
                "VALUES (?,?,?,?,?,?,?,?,?)",
                (slave_id, flow, volume, utc, seq, timestamp, src_ip,
                 now_ist(), ts))
            db.commit()
        prev = slots.get(slave_id)
        if prev is not None and prev["ts"] > ts:
            return          # a replayed older row must not overwrite live values
        slots[slave_id] = {
            "id":      slave_id,
            "flow":    flow,
            "volume":  volume,
            "utc":     utc,
            "seq":     seq,
            "timestamp": timestamp,
            "src":     src_ip,
            "ts":      ts,
            "rx":      now,
        }


# ---------------------------------------------------------------------------
# Interlock limits
# ---------------------------------------------------------------------------
def parse_limit_payload(payload):
    """Validates a WT32 limit-audit body. Raises KeyError/TypeError/ValueError."""
    def num(v, allow_none=False):
        if v is None and allow_none:
            return None
        f = float(v)
        if not 0.0 <= f <= 1e9:          # also rejects NaN
            raise ValueError("limit out of range")
        return f

    fid = int(payload["flowmeter_id"])
    if not 1 <= fid <= 255:
        raise ValueError("flowmeter_id out of range")
    return {
        "flowmeter_id":   fid,
        "max_flow":       num(payload["max_flow"]),
        "max_volume":     num(payload["max_volume"]),
        "old_max_flow":   num(payload.get("old_max_flow"), True),
        "old_max_volume": num(payload.get("old_max_volume"), True),
        "changed_by":     str(payload.get("changed_by", ""))[:64],
        "gateway_ip":     str(payload.get("gateway_ip", ""))[:45],
        "utc":            int(payload.get("utc", 0)) & 0xFFFFFFFF,
    }


def insert_limit(conn, rec):
    conn.execute(
        "INSERT INTO interlock_limits (flowmeter_id, max_flow, max_volume, "
        "old_max_flow, old_max_volume, changed_by, gateway_ip, source_ip, "
        "device_utc, received_at) VALUES (?,?,?,?,?,?,?,?,?,?)",
        (rec["flowmeter_id"], rec["max_flow"], rec["max_volume"],
         rec["old_max_flow"], rec["old_max_volume"], rec["changed_by"],
         rec["gateway_ip"], rec["source_ip"], rec["utc"], now_ist()))
    conn.commit()


def current_limits(conn):
    """Latest limit row per flowmeter."""
    rows = conn.execute(
        "SELECT * FROM interlock_limits WHERE id IN "
        "(SELECT MAX(id) FROM interlock_limits GROUP BY flowmeter_id) "
        "ORDER BY flowmeter_id").fetchall()
    return [dict(r) for r in rows]


def limit_history(conn, n=50):
    rows = conn.execute("SELECT * FROM interlock_limits ORDER BY id DESC "
                        "LIMIT ?", (n,)).fetchall()
    return [dict(r) for r in rows]


# ---------------------------------------------------------------------------
# Flowmeter groups
# ---------------------------------------------------------------------------
def list_groups(conn):
    groups = [{"id": r["id"], "name": r["name"], "flowmeters": []}
              for r in conn.execute("SELECT id, name FROM flowmeter_groups ORDER BY id")]
    by_id = {g["id"]: g for g in groups}
    for fid, gid in conn.execute("SELECT flowmeter_id, group_id FROM group_members "
                                 "ORDER BY flowmeter_id"):
        by_id[gid]["flowmeters"].append(fid)
    return groups


def parse_group_payload(payload):
    """Validates {name, flowmeters}. Raises ValueError/KeyError/TypeError."""
    name = str(payload["name"]).strip()
    if not 1 <= len(name) <= 40:
        raise ValueError("name must be 1-40 characters")
    fms = payload.get("flowmeters", [])
    if not isinstance(fms, list):
        raise TypeError("flowmeters must be a list")
    fms = sorted({int(f) for f in fms})
    if any(not 1 <= f <= 255 for f in fms):
        raise ValueError("flowmeter IDs must be 1-255")
    if len(fms) > MAX_GROUP_SIZE:
        raise ValueError(f"a group can hold at most {MAX_GROUP_SIZE} flowmeters")
    return name, fms


def save_group(conn, gid, name, fms):
    """Create (gid None) or update a group. A flowmeter moved here leaves its
    old group. Returns the group id; raises LookupError / IntegrityError."""
    with conn:                                     # one transaction
        if gid is None:
            gid = conn.execute("INSERT INTO flowmeter_groups (name, created_at) "
                               "VALUES (?, ?)", (name, now_ist())).lastrowid
        elif conn.execute("UPDATE flowmeter_groups SET name = ? WHERE id = ?",
                          (name, gid)).rowcount == 0:
            raise LookupError("group not found")
        conn.execute("DELETE FROM group_members WHERE group_id = ?", (gid,))
        conn.executemany("INSERT OR REPLACE INTO group_members (flowmeter_id, group_id) "
                         "VALUES (?, ?)", [(f, gid) for f in fms])
    return gid


def delete_group(conn, gid):
    with conn:
        if conn.execute("DELETE FROM flowmeter_groups WHERE id = ?", (gid,)).rowcount == 0:
            raise LookupError("group not found")


# ---------------------------------------------------------------------------
# LAN IP detection (UDP trick: no packets actually leave the machine)
# ---------------------------------------------------------------------------
def detect_lan_ip():
    """
    Return the machine's primary LAN IPv4 address.
    Uses a UDP socket connect() to a public address — this sets the
    OS routing decision without sending a single byte. Works fine
    with DHCP and behind NAT.
    """
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except Exception:
        return "127.0.0.1"
    finally:
        s.close()


# ---------------------------------------------------------------------------
# HTTP API handler  ->  POST /api/flow, /api/limits
# ---------------------------------------------------------------------------
class QuietDisconnectHandler(BaseHTTPRequestHandler):
    """Suppress normal client disconnects such as Windows error 10053."""

    def handle(self):
        try:
            super().handle()
        except (BrokenPipeError, ConnectionResetError,
                ConnectionAbortedError, TimeoutError):
            pass

    # ---- helpers --------------------------------------------------------
    def _send_json(self, code, obj):
        body = json.dumps(obj).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _read_json(self):
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = 0
        if length <= 0:
            return None
        raw = self.rfile.read(length)
        try:
            return json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            return None


class ApiHandler(QuietDisconnectHandler):
    server_version = "FlowApi/1.0"
    protocol_version = "HTTP/1.0"

    # ---- routes ---------------------------------------------------------
    def do_POST(self):
        path = self.path.rstrip("/")
        if path == "/api/limits":
            self._post_limits()
            return
        if path != "/api/flow":
            self._send_json(404, {"ok": False, "error": "not found"})
            return

        payload = self._read_json()
        if not isinstance(payload, dict):
            self._send_json(400, {"ok": False, "error": "invalid JSON"})
            return

        try:
            sid    = int(payload["slave_id"]) & 0xFF
            flow   = float(payload["flow_rate"])
            volume = float(payload["volume"])
            utc    = int(payload.get("utc", 0)) & 0xFFFFFFFF
            seq    = int(payload.get("seq", 0)) & 0xFFFFFFFF
            if "timestamp" not in payload:
                raise ValueError("missing client timestamp")
            timestamp = str(payload["timestamp"]).strip()
            if not timestamp:
                raise ValueError("empty client timestamp")
        except (KeyError, TypeError, ValueError) as e:
            self._send_json(400, {"ok": False, "error": f"bad fields: {e}"})
            return

        src_ip = self.client_address[0]
        try:
            update_slot(sid, flow, volume, utc, seq, timestamp, src_ip)
        except sqlite3.Error as e:
            # Not 2xx -> WT32 replay keeps the SD row and retries later.
            self._send_json(500, {"ok": False, "error": f"database: {e}"})
            return

        tag = "  (WT32)" if sid == 4 else ""
        print(f"[EVENT timestamp={timestamp}] HTTP id={sid}  "
              f"flow={flow:6.2f}  vol={volume:7.2f}  "
              f"seq={seq:6d}  from {src_ip}{tag}", flush=True)

        self._send_json(200, {"ok": True, "seq": seq})

    def _post_limits(self):
        payload = self._read_json()
        if not isinstance(payload, dict):
            self._send_json(400, {"ok": False, "error": "invalid JSON"})
            return
        try:
            rec = parse_limit_payload(payload)
        except (KeyError, TypeError, ValueError) as e:
            self._send_json(400, {"ok": False, "error": f"bad fields: {e}"})
            return

        rec["source_ip"] = self.client_address[0]
        try:
            with lock:
                insert_limit(db, rec)
        except sqlite3.Error as e:
            # Not 2xx -> the WT32 keeps the audit record and retries.
            self._send_json(500, {"ok": False, "error": f"database: {e}"})
            return

        print(f"[LIMIT] FM{rec['flowmeter_id']}  "
              f"max_flow {rec['old_max_flow']} -> {rec['max_flow']}  "
              f"max_volume {rec['old_max_volume']} -> {rec['max_volume']}  "
              f"by {rec['changed_by']} via {rec['source_ip']}", flush=True)
        self._send_json(200, {"ok": True})

    def do_GET(self):
        path = self.path.rstrip("/")
        if path == "/api/flow":
            with lock:
                rows = [
                    {
                        "slave_id":  s["id"],
                        "flow_rate": s["flow"],
                        "volume":    s["volume"],
                        "utc":       s["utc"],
                        "timestamp": s["timestamp"],
                        "seq":       s["seq"],
                        "source":    s["src"],
                    }
                    for s in sorted(slots.values(), key=lambda x: x["id"])
                ]
            self._send_json(200, {"ok": True, "items": rows})
        elif path == "/api/limits":
            with lock:
                body = {"ok": True, "current": current_limits(db),
                        "history": limit_history(db)}
            self._send_json(200, body)
        else:
            self._send_json(404, {"ok": False, "error": "not found"})

    def log_message(self, fmt, *args):
        pass


# ---------------------------------------------------------------------------
# HTTP dashboard  ->  :8080
# ---------------------------------------------------------------------------
def dashboard_payload(range_s):
    """Everything the dashboard needs in one JSON document."""
    range_s = max(300, min(int(range_s), 7 * 86400))
    bucket = max(5, range_s // 240)          # <= ~240 points per line
    now = time.time()
    with lock:
        live = [
            {
                "id":     s["id"],
                "flow":   s["flow"],
                "volume": s["volume"],
                "utc":    s["utc"],
                "seq":    s["seq"],
                "source": s["src"],
                "age_s":  round(now - s["rx"], 1),
            }
            for s in sorted(slots.values(), key=lambda x: x["id"])
        ]
        rows = db.execute(
            "SELECT slave_id, (ts / ?) * ? AS t, AVG(flow_rate), MAX(volume) "
            "FROM flow_samples WHERE ts >= ? GROUP BY slave_id, t ORDER BY t",
            (bucket, bucket, int(now) - range_s)).fetchall()
        limits = current_limits(db)
        audit = limit_history(db, 50)
        groups = list_groups(db)

    history = {}
    for sid, t, flow, volume in rows:
        history.setdefault(str(sid), []).append([t, round(flow, 4),
                                                 round(volume, 4)])
    return {
        "server_time": now,
        "range_s":     range_s,
        "bucket_s":    bucket,
        "stale_s":     STALE_S,
        "live":        live,
        "history":     history,
        "limits":      limits,
        "audit":       audit,
        "groups":      groups,
    }


def render_json():
    with lock:
        rows = [
            {
                "id":     s["id"],
                "flow":   s["flow"],
                "volume": s["volume"],
                "utc":    s["utc"],
                "timestamp": s["timestamp"],
                "seq":    s["seq"],
                "source": s["src"],
            }
            for s in sorted(slots.values(), key=lambda x: x["id"])
        ]
    return json.dumps(rows, indent=2).encode("utf-8")


class DashboardHandler(QuietDisconnectHandler):
    # injected by main() before the server starts
    lan_ip = "127.0.0.1"

    def _send(self, code, ctype, body):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        url = urlsplit(self.path)
        if url.path in ("/", "/index.html"):
            # Read on every request so the page can be edited without a restart.
            with open(DASHBOARD_FILE, "rb") as f:
                self._send(200, "text/html; charset=utf-8", f.read())
        elif url.path == "/api/dashboard":
            try:
                range_s = int(parse_qs(url.query).get("range", ["3600"])[0])
            except ValueError:
                range_s = 3600
            body = json.dumps(dashboard_payload(range_s)).encode("utf-8")
            self._send(200, "application/json", body)
        elif url.path == "/api/groups":
            with lock:
                self._send_json(200, {"ok": True, "groups": list_groups(db)})
        elif self.path == "/data":
            body = render_json()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.end_headers()

    # ---- groups: POST /api/groups, PUT/DELETE /api/groups/<id> ----------
    def _group_id(self):
        parts = urlsplit(self.path).path.rstrip("/").split("/")
        if len(parts) == 4 and parts[1:3] == ["api", "groups"] and parts[3].isdigit():
            return int(parts[3])
        return None

    def _save_group(self, gid):
        payload = self._read_json()
        try:
            if not isinstance(payload, dict):
                raise ValueError("invalid JSON")
            name, fms = parse_group_payload(payload)
            with lock:
                gid = save_group(db, gid, name, fms)
        except (KeyError, TypeError, ValueError) as e:
            self._send_json(400, {"ok": False, "error": f"bad fields: {e}"})
            return
        except LookupError as e:
            self._send_json(404, {"ok": False, "error": str(e)})
            return
        except sqlite3.IntegrityError:
            self._send_json(409, {"ok": False, "error": "a group with this name already exists"})
            return
        print(f"[GROUP] {name}: FM {fms} (from {self.client_address[0]})", flush=True)
        self._send_json(200, {"ok": True, "id": gid})

    def do_POST(self):
        if urlsplit(self.path).path.rstrip("/") == "/api/groups":
            self._save_group(None)
        else:
            self._send_json(404, {"ok": False, "error": "not found"})

    def do_PUT(self):
        gid = self._group_id()
        if gid is None:
            self._send_json(404, {"ok": False, "error": "not found"})
        else:
            self._save_group(gid)

    def do_DELETE(self):
        gid = self._group_id()
        if gid is None:
            self._send_json(404, {"ok": False, "error": "not found"})
            return
        try:
            with lock:
                delete_group(db, gid)
        except LookupError as e:
            self._send_json(404, {"ok": False, "error": str(e)})
            return
        print(f"[GROUP] deleted group {gid} (from {self.client_address[0]})", flush=True)
        self._send_json(200, {"ok": True})

    def log_message(self, fmt, *args):
        pass


# ---------------------------------------------------------------------------
class ReliableThreadingHTTPServer(ThreadingHTTPServer):
    """Keep the API responsive under concurrent WT32 replay and live client
    requests, and allow immediate restart after a process restart."""
    allow_reuse_address = True
    daemon_threads = True
    request_queue_size = 64


def main():
    global db
    db = open_db()

    lan_ip = detect_lan_ip()
    client_url = f"http://{lan_ip}:{API_PORT}/api/flow"
    dash_url   = f"http://{lan_ip}:{DASHBOARD_PORT}/"

    print("=" * 62)
    print("  Flow Server (HTTP only)")
    print("=" * 62)
    print(f"  Detected LAN IP : {lan_ip}")
    print(f"  API listening   : http://0.0.0.0:{API_PORT}/api/flow   (POST)")
    print(f"  Limits audit    : http://0.0.0.0:{API_PORT}/api/limits (POST/GET)")
    print(f"  Dashboard       : http://0.0.0.0:{DASHBOARD_PORT}/")
    print(f"  Database        : {DB_FILE}")
    print("-" * 62)
    print("  Put THIS in flow_client.py  →  HTTP URL field:")
    print(f"      {client_url}")
    print("  Open this in a browser on the LAN:")
    print(f"      {dash_url}")
    print("=" * 62)
    print("  (If the IP looks wrong, run `ipconfig` and use the")
    print("   IPv4 of the adapter connected to the flowmeter LAN.)")
    print("  Press Ctrl-C to quit.")
    print()

    # Inject IP into the dashboard handler class
    DashboardHandler.lan_ip = lan_ip

    # --- HTTP API on :5000 ---
    api = ReliableThreadingHTTPServer(("0.0.0.0", API_PORT), ApiHandler)
    threading.Thread(target=api.serve_forever, daemon=True).start()

    # --- Dashboard on :8080 ---
    httpd = ReliableThreadingHTTPServer(("0.0.0.0", DASHBOARD_PORT), DashboardHandler)

    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.")
        httpd.shutdown()
        api.shutdown()


# ---------------------------------------------------------------------------
if __name__ == "__main__":
    main()
