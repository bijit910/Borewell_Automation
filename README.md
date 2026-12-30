<p align="center"><img src="docs/banner.svg" alt="BBPL Borewell Automation" width="100%"></p>

<p align="center">
  <a href="#quick-start">Quick start</a> ·
  <a href="#wiring">Wiring</a> ·
  <a href="#interlock">Interlock</a> ·
  <a href="#web-pages-and-api">Web and API</a> ·
  <a href="#known-limits">Known limits</a>
</p>

Reads borewell flowmeters, shows them live on a panel display and a web dashboard, and switches relays and pilot lamps when a flowmeter goes over its limit.

## How it works

<p align="center"><img src="docs/data-flow.svg" alt="Flowmeter to flow client to WT32 gateway to HMI to ESP32 interlock, with the PC server receiving live, replayed and limit data" width="100%"></p>

| | Panel 1 | Panel 2 |
|---|---|---|
| Flowmeter IDs | 1–4 | 5–9 |
| WT32 to HMI UART | HMI GPIO44 / 43 | HMI GPIO8 / 9, shared with I2C |
| WT32 UART start | Immediate | After 20 s, so the display can start |

## Project files

| Path | Runs on | Purpose |
|---|---|---|
| `flow_client_esp8266/` | ESP8266 | Reads the meter, or simulates one |
| `Panel 1/`, `Panel 2/` | WT32-ETH01, Waveshare 7" | Gateway and HMI for each panel |
| `esp32_interlock/` | ESP32 | Relays and pilot lamps |
| `PC_Flask_Server.py`, `dashboard.html` | PC | API, database, dashboard |
| `wiring/` | PC | Panel drawings and their editable wire lists |
| `tools/find_flow_clients.py` | PC | Finds the boards on the network |

<details>
<summary><b>Test tools and the earlier interlock</b></summary>

| Path | Purpose |
|---|---|
| `tools/interlock_sim_esp8266/` | Stands in for the HMI to test the interlock board |
| `tools/Relay Tests/` | Switch 8 relays from the serial monitor or `relay_control.py` |
| `tools/flowmeter_twin_esp8266/` | Simulated Modbus meter (see [Known limits](#known-limits)) |
| `ESP8266_interlock/` | Earlier ESP8266 version of the interlock board |

</details>

## Quick start

1. **Start the server** (Python 3, no extra packages), then open `http://<PC-IP>:8080/`:
   ```bash
   python3 PC_Flask_Server.py
   ```
2. **Flash the panel:** the ESP32 interlock, then the HMI and WT32 sketches from the same `Panel` folder.
3. **Set up the WT32:** find it with `python3 tools/find_flow_clients.py`, then set a static IP and the server URL at `http://<WT32-IP>/settings`.
4. **Set up each flow client:** open its IP, or join its `BBPL-Flow-<id>` hotspot and open `http://192.168.4.1/`. Set the Wi-Fi, flowmeter ID, WT32 IP and server URL.
5. **Select Modbus** as the data source. New boards start in **simulator** mode and send made-up values.

> [!IMPORTANT]
> Change the default passwords in the sketches before deployment.

<details>
<summary><b>Arduino IDE settings</b></summary>

| Board | Setting | Library |
|---|---|---|
| Flow client | NodeMCU 1.0 | ModbusMaster |
| Interlock | ESP32 Dev Module | – |
| WT32-ETH01 | ESP32 core with Ethernet | – |
| Waveshare HMI | ESP32S3 Dev Module, OPI PSRAM, 16 MB flash, USB CDC On Boot enabled | GFX Library for Arduino |

</details>

## Wiring

Join the grounds of all connected boards. Panel drawings: [Panel 1](wiring/BBPL_Panel_1_wiring_ESP32.pdf), [Panel 2](wiring/BBPL_Panel_2_wiring_ESP32.pdf). To change a wire colour, edit `wiring/panel_1_wires.csv` or `wiring/panel_2_wires.csv`, then run `python3 wiring/make_drawings.py` (needs matplotlib).

**Interlock board** ([full pin mapping](esp32_interlock_pin_mapping.txt))

| ESP32 | Connects to | Panel 1 | Panel 2 |
|---|---|---|---|
| D23 | Relay 1 | FM1 | FM5 |
| D22 | Relay 2 | FM2 | FM6 |
| D21 | Relay 3 | FM3 | FM7 |
| D19 | Relay 4 | FM4 | FM8 |
| D18 | Relay 5 | – | FM9 |
| D25 | Red lamp relay | Any interlock | Any interlock |
| D26 | Green lamp relay | No interlock | No interlock |
| D33 | HMI GPIO6 | Data in | Data in |

> [!WARNING]
> Remove the relay board's `JD-VCC` jumper before connecting an external 5 V supply, or 5 V can reach the ESP32.

<details>
<summary><b>WT32, HMI and flow client wiring</b></summary>

| From | To (Panel 1) | To (Panel 2) |
|---|---|---|
| WT32 GPIO17 (TX) | HMI GPIO44 | HMI GPIO8 |
| WT32 GPIO5 (RX) | HMI GPIO43 | HMI GPIO9 |

| Flow client | MAX485 |
|---|---|
| RX | RO |
| TX | DI |
| D0 | DE + RE |

In Modbus mode the flow client's log is on D4 at 115200 baud, not USB.

</details>

## Interlock

A flowmeter trips when **flow > peak flow** or **volume > max volume**. A limit of `0` turns that check off. The defaults are 25 m³/h and no volume limit.

Change limits at `http://<WT32-IP>/limits`. The HMI saves them to its SD card and applies them at once, and the server records who changed what.

| HMI sends | Relays | Red | Green |
|---|---|---|---|
| `X` (no flowmeter data) | All off | Off | Off |
| `0` (no interlock) | All off | Off | On |
| `1,2,4` (relay numbers) | 1, 2, 4 on | On | Off |

## Web pages and API

| Address | Use |
|---|---|
| `http://<PC-IP>:8080/` | Dashboard: live values, trends, limits, groups |
| `http://<PC-IP>:5000/api/flow` | `POST` a sample, `GET` the latest values |
| `http://<PC-IP>:5000/api/limits` | `POST` a limit change, `GET` limits and history |
| `http://<WT32-IP>/` | Gateway status |
| `http://<WT32-IP>/limits` | Interlock limits |
| `http://<WT32-IP>/settings` | Network and server settings |

<details>
<summary><b>Protocols and registers</b></summary>

**UDP** to WT32 port 4210, 17 bytes, little-endian: `uint8 id`, `float flow`, `float volume`, `uint32 utc`, `uint32 seq`

**UART** between WT32 and HMI, 115200 baud:

```text
FLOW,<time>,<flow>,<volume>,<utc>,<seq>,<id>,<status>    status 0 = store on SD, 1 = online
DATA,<time>,<flow>,<volume>,<utc>,<seq>,<id>             replayed from SD
```

**Modbus**, 9600 8E1, 32-bit values low word first:

| Value | Address (decimal) | Type |
|---|---|---|
| Flow rate | 2000 | float |
| Total, whole part | 2006 | long |
| Total, fraction | 2008 | float |

The MagFlow 2400 manual lists these one higher. Set the meter to m³/h and m³.

**Sample sent to the server:**

```json
{"slave_id": 1, "flow_rate": 24.5, "volume": 123.4, "utc": 1760000000, "seq": 42, "timestamp": "1760000000"}
```

</details>

## Known limits

- **Offline logging is started by hand.** Type `0` in the WT32's serial monitor to store to SD, and `1` to replay. The WT32 does not detect an outage itself.
- **Replay can duplicate samples** that the flow client also queued and sent.
- **If the HMI cable is lost,** the interlock board keeps its last state.
- **`flowmeter_twin_esp8266`** still uses an older register map and doesn't match the current flow client.

## Tests

```bash
python3 test_PC_Flask_Server.py
```
