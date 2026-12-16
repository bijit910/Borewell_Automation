# BBPL Borewell Automation

This repository contains the ESP8266, ESP32-S3, WT32-ETH01, and PC
components used to collect, display, relay, and archive borewell flowmeter
data. The system supports five flowmeters (IDs `1` through `5`) and carries
both flow rate and cumulative/total volume.

## System overview

```text
Flowmeter / Modbus device
        |
        | RS-485
        v
ESP8266 or ESP32-S3                      Python/Flask PC
flowmeter reader/simulator               192.168.0.242:5000
        |                                         ^
        | UDP port 4210                          |
        v                                         |
WT32-ETH01 gateway <----------------> HTTP /api/flow
        |
        | UART at 115200 baud
        v
Waveshare ESP32-S3-Touch-LCD-7 HMI
        |
        | SD card and GPIO6 threshold output
        v
ESP8266 relay/interlock receiver
```

The normal live data path is:

1. A flowmeter sender creates a flow and volume sample.
2. The WT32-ETH01 receives the 17-byte UDP packet on port `4210`.
3. The WT32 updates its dashboard and sends a `FLOW` line to the HMI.
4. The HMI updates the LCD and, if internet is unavailable, stores the line
   on the SD card.
5. When internet is restored, the HMI replays unsent rows and the WT32 posts
   them to the Flask server.

## Repository layout

| Path | Purpose |
|---|---|
| `01_OnlyFlow.ino` | ESP32-S3/Modbus example that reads a flow value |
| `02_Flow_Unit.ino` | ESP32-S3/Modbus example that reads flow and total flow plus units |
| `ESP8266/ESP8266.ino` | ESP8266 interlock relay driver (threshold-code receiver) |
| `flow_client_esp8266/flow_client_esp8266.ino` | ESP8266 flowmeter client: MAX485/Modbus reader or simulator, UDP + HTTP(S), settings web page |
| `Panel 1/WT32_ETH01/WT32_ETH01.ino` | WT32-ETH01 gateway using dedicated HMI UART pins |
| `Panel 1/waveshare_v7_gfx_ui/waveshare_v7_gfx_ui.ino` | Waveshare 800x480 HMI, UART 44/43, SD logger, and LCD |
| `Panel 2/WT32_ETH01_with_20s_delay/WT32_ETH01_with_20s_delay.ino` | WT32-ETH01 gateway variant with a delayed UART start |
| `Panel 2/waveshare_v7_gfx_ui_i2c/waveshare_v7_gfx_ui_i2c.ino` | HMI variant sharing UART and I2C pins GPIO8/GPIO9 |
| `PC_Flask_Server.py` | Live-data + interlock-limit API, SQLite database, browser dashboard |
| `test_PC_Flask_Server.py` | Self-check for the server (`python test_PC_Flask_Server.py`) |
| `Requirements.txt` | Python packages required for the Flask server |

## UDP protocol

UDP packets are 17 bytes and use little-endian packing:

```text
uint8  slave_id
float  flow_rate
float  volume
uint32 utc_epoch
uint32 seq
```

This is a C-compatible 17-byte packet:

```cpp
struct FlowPacket {
  uint8_t  slave_id;
  float    flow_rate;
  float    volume;
  uint32_t utc_epoch;
  uint32_t seq;
};
```

The gateway listens on UDP port `4210`.

## UART protocol

The WT32 and HMI exchange newline-terminated text at `115200` baud:

```text
FLOW,<timestamp>,<F1>,<F2>,<F3>,<F4>,<F5>,<status>
```

For WT32 UDP packets, the fields have the following meaning:

- `F1`: flow rate
- `F2`: volume
- `F3`: UTC epoch
- `F4`: packet sequence
- `F5`: flowmeter/slave ID
- `status=0`: internet unavailable; HMI stores the packet
- `status=1`: internet available; HMI may replay stored packets

The HMI replay format is:

```text
DATA,<timestamp>,<F1>,<F2>,<F3>,<F4>,<F5>
```

Each replayed row is acknowledged by the WT32 only after the Flask HTTP POST
succeeds.

## HMI wiring and panel variants

### Panel 1

- WT32 GPIO17 TX -> HMI GPIO44 RX
- HMI GPIO43 TX -> WT32 GPIO5 RX
- HMI SD pins: MOSI GPIO11, SCK GPIO12, MISO GPIO13
- SD CS: CH422G EXIO4

The `Panel 1` HMI uses dedicated UART pins and the WT32 UART in this variant
starts normally.

### Panel 2/I2C-shared variant

- WT32 GPIO17 TX -> HMI GPIO8/SDA RX
- HMI GPIO9/SCL TX -> WT32 GPIO5 RX
- HMI I2C: SDA GPIO8, SCL GPIO9
- HMI SD pins: MOSI GPIO11, SCK GPIO12, MISO GPIO13
- SD CS: CH422G EXIO4

Because GPIO8/GPIO9 serve both UART and CH422G I2C during HMI startup, the
`WT32_ETH01_with_20s_delay` variant delays starting its UART for 20 seconds.
Keep this delay paired with the I2C-based HMI sketch. In both panel variants,
connect all grounds together.

### ESP8266 interlock relay driver

The HMI transmits threshold codes from GPIO6 at `9600` baud (on every change
and repeated every 5 s so a restarted ESP8266 resynchronises):

```text
Waveshare GPIO6 -> ESP8266 D3/GPIO0
Waveshare GND    -> ESP8266 GND
```

Pins (low-level-trigger relays, LOW = relay ON). Set `#define PANEL 1` or `2`:

| Pin | Panel 1 | Panel 2 |
|---|---|---|
| D0 | Flowmeter 1 relay | Flowmeter 1 relay |
| D1 | Flowmeter 2 relay | Flowmeter 2 relay |
| D2 | Flowmeter 3 relay | Flowmeter 3 relay |
| D4 | Flowmeter 4 relay | Flowmeter 4 relay |
| D5 | Flowmeter 5 relay | not used |
| D3 | data from HMI (input) | data from HMI (input) |
| D7 | Red pilot lamp (any interlock) | Red pilot lamp |
| D8 | Green pilot lamp (no interlock) | Green pilot lamp |

A flowmeter relay is ON while that flowmeter is in interlock. Boot-strap
pins: D3/GPIO0 and D4/GPIO2 must be high and D8/GPIO15 low at power-up.

The issue-mask bit mapping is:

| Code bit | Flowmeter |
|---|---|
| bit 4 | FM1 |
| bit 3 | FM2 |
| bit 2 | FM3 |
| bit 1 | FM4 |
| bit 0 | FM5 |

## Interlock limits

Flowmeter IDs per panel (`FIRST_FM_ID`, `NUM_FLOWMETERS` / `NUM_SENSORS` at
the top of each WT32 and HMI sketch):

- Panel 1: FM1-FM4 -> HMI cards 1-4, relays D0, D1, D2, D4
- Panel 2: FM5-FM9 -> HMI cards 1-5, relays D0, D1, D2, D4, D5

Set the "Flowmeter ID" on each flowmeter ESP8266 accordingly. IDs must be
unique across the plant so the server can tell the panels apart. The Modbus
address of the meter itself is separate and can be anything.

A flowmeter is in interlock when `flow > peak flow` OR `volume > max volume`
(a limit of `0` switches that check off). Defaults: peak flow 25 m3/h, max
volume off.

1. Open `http://<WT32-IP>/limits` (or use the API: `GET /api/limits`,
   `POST /api/limits` with `id`, `max_flow`, `max_volume`; HTTP Basic auth,
   `LIMITS_USER` / `LIMITS_PASS` in the WT32 sketch - change the password).
2. The WT32 sends `LIMIT,<id>,<max_flow>,<max_volume>` to the HMI.
3. The HMI saves `/LIMITS.CFG` on the SD card, re-evaluates the interlock at
   once with the latest flow/volume and answers `LIMIT_OK,...`.
4. The WT32 POSTs the confirmed change (old and new values, who changed it)
   to `/api/limits` on the PC server, retrying until it is stored.

## WT32 network settings

`http://<WT32-IP>/settings` (same login as the limits page) sets the WT32's
static IP, gateway, subnet mask, DNS 1/2 and the PC server base URL
(`http://` or `https://`). Values are saved in the WT32 flash and applied
after the automatic restart. Factory defaults: IP `192.168.0.172`, gateway
`192.168.0.1`, server `http://192.168.0.242:5000`. If the WT32 cannot be
reached after a change, type `factory` on its USB serial monitor (115200) to
erase the saved values. Give each panel's WT32 its own IP.

## PC Flask server

The server uses the standard library HTTP server in
`PC_Flask_Server.py`; it does not require Flask despite the filename/comments.

It provides:

- `POST /api/flow` at port `5000`
- `GET /api/flow` at port `5000`
- Dashboard at `http://<PC-IP>:8080/` (`dashboard.html`, keep it next to the
  script): live card per flowmeter (flow, volume, status Normal / Over limit /
  Offline, its limits), flow and volume trend charts (15 min to 7 days, hover
  for values, data tables), current interlock limits and the audit log,
  light/dark theme. No internet or extra packages needed.
- Dashboard data: `GET /api/dashboard?range=<seconds>` at port `8080`
- Flowmeter groups: the dashboard is shown group-wise. Use **Manage groups**
  on the dashboard to create, rename or delete groups and allocate flowmeters
  (one group per flowmeter, up to 8 per group). Defaults on first run:
  Group 1 = FM1-4, Group 2 = FM5-9. API on port `8080`: `GET/POST /api/groups`,
  `PUT/DELETE /api/groups/<id>` with `{"name": "...", "flowmeters": [1, 2]}`.
  Flowmeters that send data but are in no group appear under "Not in a group".
- JSON dashboard data at `http://<PC-IP>:8080/data`

Example POST body:

```json
{
  "slave_id": 1,
  "flow_rate": 24.5,
  "volume": 123.4,
  "utc": 1760000000,
  "seq": 42,
  "timestamp": "1760000000"
}
```

It also provides `POST /api/limits` (interlock-limit audit from the WT32) and
`GET /api/limits` (current limits + history).

Data is stored in SQLite `bbpl_flow.db` next to the script:

- `flow_samples`: every flow + volume sample with received time
- `interlock_limits`: every limit change (new + old values, changed by,
  gateway IP, device UTC) with received time (IST)

## ESP8266 flowmeter client

`flow_client_esp8266_previous/` keeps the version from before the MagFlow 2400
register fix (decimal 2001/2009) for comparison or rollback.

`flow_client_esp8266/flow_client_esp8266.ino`:

- Data source **1 (Modbus)**: reads flow (float, register `0x2001`) and total
  volume (integer part long `0x2007` + fractional part float `0x2009`, per the
  MagFlow 2400 manual Appendix 5, where addresses are hex) over Modbus RTU via a MAX485 (RO D6, DI D7, DE+RE D5,
  9600 8E1). Needs the `ModbusMaster` library.
- Data source **0 (Simulated)**: generates flow and volume.
- The data source is chosen on the settings web page (factory default
  `DEF_USE_MAX485` = 0).

Settings web page at `http://<board-IP>/` (user `admin`, default password
`bbpl@1234`): Wi-Fi SSID/password (router or phone hotspot), flowmeter ID,
Modbus address, data source (0 = simulated, 1 = Modbus), DHCP or static IP, WT32 UDP IP and port, server URL
(`http://` or `https://`) and the admin password. Settings are kept in flash.
If Wi-Fi is not connected for 30 s the board opens the hotspot
`BBPL-Flow-<id>` (password `bbpl1234`) with the page at `http://192.168.4.1/`.

Time is synced from the internet as soon as Wi-Fi connects (on every
reconnection) and then kept by the board clock. Packets carry the UTC epoch;
logs and the page show IST.

The `01_OnlyFlow.ino` and `02_Flow_Unit.ino` sketches are Modbus RTU examples
for ESP32-S3 RS-485. Their current addresses are:

- flow unit code: register `0x0000`
- flow rate unit/value: register `2001`
- total unit code: register `0x0010`
- total volume/value: register `2009`

These test sketches read decimal 2001/2009 (0x07D1/0x07D9). The MagFlow 2400
manual lists the registers in hex (0x2001, 0x2007, 0x2009), and `0x2009` is
only the fractional part of the total; the flow client follows the manual.

## Arduino IDE setup

Use the following board settings for the Waveshare ESP32-S3:

- Board: `ESP32S3 Dev Module`
- PSRAM: `OPI PSRAM`
- Flash size: `16MB`
- USB CDC On Boot: `Enabled`
- Library: `GFX Library for Arduino`

WT32-ETH01 sketches require ESP32 board support and Ethernet support. The
ESP8266 sketches require ESP8266 board support.

Power and ground requirements:

- Program each board through USB while debugging.
- Common the grounds of WT32, Waveshare, ESP8266, and RS-485 equipment.
- Do not power RS-485 and logic wiring through incompatible voltage rails.

## Running the PC server

Python 3:

```bash
python3 PC_Flask_Server.py
```

Optional package setup:

```bash
python3 -m pip install -r Requirements.txt
```

The server auto-detects the LAN IP and prints the exact API and dashboard
URLs. The API and dashboard ports are fixed at `5000` and `8080`.

## Flash and startup order

1. Flash the ESP8266 threshold receiver, if relay decoding is in use.
2. Flash the selected Waveshare HMI variant:
   - `Panel 1/waveshare_v7_gfx_ui/waveshare_v7_gfx_ui.ino`
   - `Panel 2/waveshare_v7_gfx_ui_i2c/waveshare_v7_gfx_ui_i2c.ino`
3. Flash the matching WT32 variant.
4. Start `PC_Flask_Server.py`.
5. Verify the WT32 and HMI UART connection.
6. Flash the ESP8266 flowmeter client and set it up on its settings web page
   (Wi-Fi, IDs, IPs, server URL, data source 1 = Modbus / 0 = simulated).

## Current data storage

The HMI stores unsent live rows in `/DATALOG.CSV` on the SD card. Typical
columns are:

```text
Timestamp,F1,F2,F3,F4,F5,Sent
```

- `F1`: flow
- `F2`: volume
- `F3`: UTC epoch
- `F4`: sequence
- `F5`: flowmeter ID
- `Sent`: acknowledgement state



## Current implementation status

Implemented: flow + volume transport (Modbus or simulator), HMI display,
SD-card offline buffering of flow + volume, replay after internet
restoration, per-flowmeter peak-flow / max-volume interlock with limits on
the HMI SD card set from the WT32 web page/API, relay outputs on the ESP8266,
and SQLite storage of samples and the interlock-limit audit log.
