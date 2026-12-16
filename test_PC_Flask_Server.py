"""Self-check for PC_Flask_Server.py: python test_PC_Flask_Server.py"""
import json
import threading
import urllib.error
import urllib.request

import PC_Flask_Server as srv


def call(port, method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=data,
                                 method=method,
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def main():
    srv.db = srv.open_db(":memory:")
    api = srv.ReliableThreadingHTTPServer(("127.0.0.1", 0), srv.ApiHandler)
    port = api.server_address[1]
    threading.Thread(target=api.serve_forever, daemon=True).start()

    # flow + volume sample is stored
    code, _ = call(port, "POST", "/api/flow",
                   {"slave_id": 1, "flow_rate": 12.5, "volume": 340.25,
                    "utc": 1760000000, "seq": 7, "timestamp": "1760000000"})
    assert code == 200
    row = srv.db.execute("SELECT * FROM flow_samples").fetchone()
    assert row["volume"] == 340.25 and row["flow_rate"] == 12.5

    # limit audit: first change (old unknown), then a second change
    rec = {"flowmeter_id": 2, "max_flow": 30, "max_volume": 5000,
           "old_max_flow": None, "old_max_volume": None,
           "changed_by": "192.168.0.50 (admin)", "gateway_ip": "192.168.0.172",
           "utc": 1760000100}
    assert call(port, "POST", "/api/limits", rec)[0] == 200
    rec.update(max_flow=28, old_max_flow=30, old_max_volume=5000)
    assert call(port, "POST", "/api/limits", rec)[0] == 200

    code, body = call(port, "GET", "/api/limits")
    assert code == 200
    assert len(body["current"]) == 1 and body["current"][0]["max_flow"] == 28
    assert len(body["history"]) == 2 and body["history"][1]["old_max_flow"] is None
    assert body["current"][0]["received_at"]

    # bad audit bodies are rejected (WT32 will retry, nothing stored)
    assert call(port, "POST", "/api/limits", {"flowmeter_id": 2})[0] == 400
    assert call(port, "POST", "/api/limits", dict(rec, max_flow=-1))[0] == 400
    assert srv.db.execute("SELECT COUNT(*) FROM interlock_limits").fetchone()[0] == 2

    # dashboard payload: live card, chart history at the event time, limits
    import time
    now = int(time.time())
    call(port, "POST", "/api/flow",
         {"slave_id": 3, "flow_rate": 30.0, "volume": 10.0,
          "utc": now - 60, "seq": 1, "timestamp": str(now - 60)})
    # an older row replayed from the SD card must not replace the live value
    call(port, "POST", "/api/flow",
         {"slave_id": 3, "flow_rate": 1.0, "volume": 5.0,
          "utc": now - 600, "seq": 0, "timestamp": str(now - 600)})
    d = srv.dashboard_payload(3600)
    fm3 = [m for m in d["live"] if m["id"] == 3][0]
    assert fm3["flow"] == 30.0
    pts = d["history"]["3"]
    assert len(pts) == 2 and pts[0][0] <= now - 600 < pts[1][0]
    assert d["limits"][0]["flowmeter_id"] == 2 and len(d["audit"]) == 2
    assert "1" not in d["history"]          # FM1 sample is from 2025: out of range
    assert srv.dashboard_payload(10)["range_s"] == 300   # clamped

    api.shutdown()

    # ---- groups (dashboard port)
    dash = srv.ReliableThreadingHTTPServer(("127.0.0.1", 0), srv.DashboardHandler)
    dport = dash.server_address[1]
    threading.Thread(target=dash.serve_forever, daemon=True).start()

    g = call(dport, "GET", "/api/groups")[1]["groups"]
    assert [(x["name"], x["flowmeters"]) for x in g] == \
        [("Group 1", [1, 2, 3, 4]), ("Group 2", [5, 6, 7, 8, 9])]
    g1, g2 = g[0]["id"], g[1]["id"]

    # create a group taking FM5 from Group 1 (a flowmeter is in one group only)
    code, body = call(dport, "POST", "/api/groups", {"name": "Spare", "flowmeters": [5, 10]})
    assert code == 200
    g = {x["name"]: x["flowmeters"] for x in call(dport, "GET", "/api/groups")[1]["groups"]}
    assert g["Group 1"] == [1, 2, 3, 4] and g["Spare"] == [5, 10]

    # rename + reassign, duplicate name, validation, delete
    assert call(dport, "PUT", f"/api/groups/{g2}", {"name": "Panel 2", "flowmeters": [6, 7]})[0] == 200
    assert call(dport, "PUT", f"/api/groups/{g2}", {"name": "Spare", "flowmeters": []})[0] == 409
    assert call(dport, "POST", "/api/groups", {"name": "Big", "flowmeters": list(range(1, 10))})[0] == 400
    assert call(dport, "POST", "/api/groups", {"name": " ", "flowmeters": []})[0] == 400
    assert call(dport, "PUT", "/api/groups/999", {"name": "X", "flowmeters": []})[0] == 404
    assert call(dport, "DELETE", f"/api/groups/{body['id']}")[0] == 200
    assert srv.db.execute("SELECT COUNT(*) FROM group_members WHERE flowmeter_id = 5").fetchone()[0] == 0
    g = {x["name"]: x["flowmeters"] for x in srv.dashboard_payload(3600)["groups"]}
    assert g == {"Group 1": [1, 2, 3, 4], "Panel 2": [6, 7]}

    # deleting every group is respected on the next start (no re-seeding)
    for x in srv.list_groups(srv.db):
        srv.delete_group(srv.db, x["id"])
    srv.db.commit()
    assert srv.list_groups(srv.db) == []
    dash.shutdown()
    print("PC_Flask_Server self-check OK")


if __name__ == "__main__":
    main()
