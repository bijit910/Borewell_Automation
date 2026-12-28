#!/usr/bin/env python3
"""Draws the BBPL panel wiring PDFs from the wire lists.

To change a wire colour:
  1. Open panel_1_wires.csv or panel_2_wires.csv (Excel, LibreOffice or a text editor).
  2. Change the Colour column (names below, two-colour as Green/Yellow, or #RRGGBB).
     The Wire number can be changed too. Do not change From / To.
  3. Save as CSV and run:   python3 make_drawings.py

Needs matplotlib:  python3 -m pip install matplotlib
"""
import csv
import re
import sys
from pathlib import Path

import matplotlib
matplotlib.use("pdf")
import matplotlib.pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages
from matplotlib.patches import Circle, Rectangle

HERE = Path(__file__).resolve().parent
REV, DATE = "C", "28-12-2026"
COLOURS = {"black": "#111111", "brown": "#7b3f00", "red": "#d81e1e", "orange": "#f07d00",
           "yellow": "#f2c500", "green": "#12903b", "blue": "#1c55d0", "violet": "#8a2be2",
           "grey": "#8a8a8a", "white": "#ffffff", "pink": "#ff8fb8"}

PANELS = {
    1: dict(fm=["FM1", "FM2", "FM3", "FM4", None],
            uart="WT32 to HMI uses the UART_2 connector (GPIO44 / GPIO43)."),
    2: dict(fm=["FM5", "FM6", "FM7", "FM8", "FM9"],
            uart="WT32 to HMI uses the I2C connector (GPIO8 / GPIO9) as a UART. The WT32 waits 20 s before using it."),
}


def split_colour(text, where):
    out = []
    for part in text.split("/"):
        p = part.strip().lower().replace("gray", "grey")
        if p in COLOURS:
            out.append(COLOURS[p])
        elif re.fullmatch(r"#[0-9a-f]{6}", p):
            out.append(p)
        else:
            sys.exit(f"{where}: unknown colour '{text}'. Use {', '.join(COLOURS)}, "
                     "two of them as Green/Yellow, or #RRGGBB.")
    return out[:2]


def load(path):
    wires = {}
    with open(path, newline="", encoding="utf-8-sig") as f:
        for n, r in enumerate(csv.DictReader(f), 2):
            r = {k: (v or "").strip() for k, v in r.items() if k}
            if not any(r.values()):
                continue
            key = (r["From"], r["To"])
            if key in wires:
                sys.exit(f"{path.name} line {n}: {key[0]} -> {key[1]} is listed twice")
            r["rgb"] = split_colour(r["Colour"], f"{path.name} line {n}")
            wires[key] = r
    return wires


class Sheet:
    def __init__(self, panel, wires, used, title, no, total, notes, k=1.0):
        self.wires, self.used, self.name = wires, used, f"panel_{panel}_wires.csv"
        self.fig = plt.figure(figsize=(16.54, 11.69))            # A3 landscape
        self.ax = ax = self.fig.add_axes([0, 0, 1, 1])
        ax.set_xlim(0, 1400 * k); ax.set_ylim(990 * k, 0); ax.axis("off")
        ax.add_patch(Rectangle((20 * k, 20 * k), 1360 * k, 950 * k, fill=False, lw=1.2))
        ax.add_patch(Rectangle((900 * k, 870 * k), 480 * k, 100 * k, fill=False, lw=1.2))
        ax.plot([900 * k, 1380 * k], [924 * k, 924 * k], "k", lw=.8)
        self.text(915 * k, 888 * k, f"BBPL PANEL {panel} - WIRING DIAGRAM", 15, weight="bold")
        self.text(915 * k, 911 * k, title, 11)
        self.text(915 * k, 940 * k, f"Sheet {no} of {total}    Rev {REV}    {DATE}", 10)
        self.text(915 * k, 958 * k, f"Colours and wire numbers from {self.name}", 9)
        for i, t in enumerate(notes):
            self.text(35 * k, (958 - 16 * (len(notes) - 1 - i)) * k, t, 9,
                      color="#c00000" if t.startswith("CHECK") else "black")

    def text(self, x, y, s, size=10, ha="left", **kw):
        self.ax.text(x, y, s, fontsize=size, ha=ha, va="center", **kw)

    def box(self, x, y, w, h, title, sub=""):
        self.ax.add_patch(Rectangle((x, y), w, h, fc="#f7f9fb", ec="k", lw=1.2, zorder=2))
        self.text(x + w / 2, y - 14, title, 12, "center", weight="bold")
        if sub:
            self.text(x + w / 2, y + h / 2, sub, 9.5, "center", zorder=4)

    def pin(self, x, y, label, side):
        """side = where the label sits, seen from the pin."""
        self.ax.add_patch(Circle((x, y), 4, fc="w", ec="k", lw=1, zorder=5))
        self.text(x + (9 if side == "right" else -9), y, label, 9.5,
                  "left" if side == "right" else "right", zorder=6)

    def dot(self, x, y):
        self.ax.add_patch(Circle((x, y), 4, fc="k", zorder=5))

    def wire(self, a, b, pts, *labels, lw=2.8, size=9.5):
        """labels: (x, y) or (x, y, rotation); None = no label; nothing given = above the longest horizontal run."""
        w = self.wires.get((a, b))
        if w is None:
            sys.exit(f"{self.name}: wire {a} -> {b} is missing")
        self.used.add((a, b))
        xs, ys = zip(*pts)
        self.ax.plot(xs, ys, color="#333333", lw=lw + 1.4, solid_capstyle="butt", zorder=3)
        self.ax.plot(xs, ys, color=w["rgb"][0], lw=lw, solid_capstyle="butt", zorder=3)
        if len(w["rgb"]) == 2:
            self.ax.plot(xs, ys, color=w["rgb"][1], lw=lw, dashes=(3, 3), zorder=3)
        if not labels:
            q = max(zip(pts, pts[1:]), key=lambda p: abs(p[0][0] - p[1][0]))
            labels = [((q[0][0] + q[1][0]) / 2, q[0][1] - 11)]
        for x, y, *rot in filter(None, labels):
            self.text(x, y, f"{w['Wire']} {w['Colour']}", size, "center", zorder=6,
                      rotation=rot[0] if rot else 0, bbox=dict(fc="w", ec="none", pad=.5))


def layout(S, p, n):
    """Door and inside of the panel. Coordinates follow the original panel drawing."""
    s = S("Panel layout and wiring", [
        "X1:1-3 are joined as 0 V (208) and X1:4-6 as + (207). Lamps: relay ON = lamp ON, so both use the NO contact.",
        p["uart"],
        "Remove the VCC / JD-VCC jumper on the relay board, or 5 V reaches the ESP32. FM relay (R1 to R5) load wiring is not defined.",
        "CHECK: SMPS output must be 5 V DC with 1 = + and 2 = 0 V, and the relay board must have a separate JD-VCC pin.",
        "CHECK: lamps are fed from the SMPS output but return to mains N2. Do not energise until this is corrected.",
        "CHECK: no protective earth is shown."], k=1819 / 1400)
    D = 38                                              # original y minus this = sheet y

    def W(a, b, pts, *labels):
        s.wire(a, b, [(x, y - D) for x, y in pts], *[q and (q[0], q[1] - D, *q[2:]) for q in labels], lw=1.9, size=6.8)

    def T(x, y, t, size=8, ha="center", **kw):
        s.text(x, y - D, t, size, ha, zorder=6, **kw)

    def B(x0, y0, x1, y1, title="", tx=None, ty=None, rot=0, lw=1.1, size=14):
        s.ax.add_patch(Rectangle((x0, y0 - D), x1 - x0, y1 - y0, fc="none", ec="k", lw=lw, zorder=2))
        if title:
            T(tx or (x0 + x1) / 2, ty or (y0 + y1) / 2, title, size, rotation=rot)

    def P(x, y, t, w=17, size=7):
        s.ax.add_patch(Rectangle((x - w / 2, y - 8.5 - D), w, 17, fc="w", ec="k", lw=.9, zorder=5))
        T(x, y, t, size)

    def dot(x, y):
        s.dot(x, y - D)

    B(95, 138, 970, 1143, lw=2.4); T(528, 122, "PANEL DOOR", 14)
    B(1035, 138, 1759, 1143, lw=2.4); T(1397, 122, "PANEL INSIDE", 14)

    # ---- door: WT32
    B(132, 178, 262, 392, "WT32-ETH01", 178, 285, 270)
    for i, t in enumerate(("5V", "GND", "", "", "IO5", "IO17")):
        P(268, 216 + 17.4 * i, str(i + 1)); T(254, 216 + 17.4 * i, t, 7.5, "right")
    T(282, 279, "RX", 6.5, "left"); T(282, 312, "TX", 6.5, "left")
    P(528, 338, "1"); P(545, 338, "2"); T(512, 338, "J1", 9)
    W("WT32:IO5", "J1:2", [(277, 286), (545, 286), (545, 329)], (400, 286))
    W("WT32:IO17", "J1:1", [(277, 303), (528, 303), (528, 329)], (400, 303))
    W("WT32:VCC", "X1:5", [(277, 216), (589, 216), (589, 380), (831, 380), (831, 538), (985, 538)], (430, 216), (900, 538))
    W("WT32:GND", "X1:1", [(277, 233), (615, 233), (615, 397), (935, 397), (935, 469), (985, 469)], (430, 233))

    # ---- door: ESP32 (replaces the NodeMCU)
    B(815, 150, 922, 366, "ESP32", 838, 240, 270)
    fm = p["fm"]
    for i, (pin, use) in enumerate((("D23", fm[0]), ("D22", fm[1]), ("D21", fm[2]), ("D19", fm[3]), ("D18", fm[4] or "spare"),
                                    ("D25", "RED"), ("D26", "GREEN"), ("3V3", "RELAY VCC"), ("D16", "HMI DATA"))):
        P(931, 165 + 22 * i, pin, 27, 6.5); T(914, 165 + 22 * i, use, 7, "right")
    P(805, 330, "VIN", 27, 6.5); P(805, 350, "GND", 27, 6.5)
    W("ESP32:VIN", "X1:6", [(791, 330), (776, 330), (776, 556), (985, 556)], (900, 556))
    W("ESP32:GND", "X1:3", [(791, 350), (788, 350), (788, 503), (985, 503)], (900, 503))

    # ---- door: Waveshare HMI
    B(346, 424, 710, 662, "WAVESHARE HMI", 528, 546)
    P(345, 476, "1"); P(345, 493, "2"); T(358, 476, "VCC", 7.5, "left"); T(358, 493, "GND", 7.5, "left")
    P(345, 589, "1"); P(345, 606, "2"); T(358, 589, "TX  GPIO43", 7.5, "left"); T(358, 606, "RX  GPIO44", 7.5, "left")
    T(450, 598, "UART_2", 7.5, "left")
    P(710, 485, "1"); P(710, 502, "2"); T(698, 485, "SDA  GPIO8", 7.5, "right"); T(698, 502, "SCL  GPIO9", 7.5, "right")
    T(612, 494, "I2C", 7.5, "right")
    P(718, 589, "1"); T(704, 589, "GPIO6", 7.5, "right")
    W("WS:VCC", "X1:4", [(336, 476), (321, 476), (321, 415), (805, 415), (805, 521), (985, 521)], (455, 415), (900, 521))
    W("WS:GND", "X1:2", [(336, 493), (310, 493), (310, 406), (820, 406), (820, 485), (985, 485)], (560, 406), (900, 485))
    if n == 1:
        W("J1:1", "WS:RX", [(528, 347), (528, 363), (277, 363), (277, 606), (336, 606)], (400, 363))
        W("J1:2", "WS:TX", [(545, 347), (545, 389), (293, 389), (293, 589), (336, 589)], (400, 389))
    else:
        W("J1:1", "WS:RX", [(528, 347), (528, 363), (736, 363), (736, 485), (719, 485)], (675, 363))
        W("J1:2", "WS:TX", [(545, 347), (545, 389), (760, 389), (760, 502), (719, 502)], (675, 389))
    W("WS:GPIO6", "ESP32:D16", [(727, 589), (870, 589), (870, 430), (957, 430), (957, 341), (945, 341)], (797, 589))

    # ---- X1 / X2 connector between door and inside
    for i, y in enumerate((469, 485.5, 503, 521, 538, 556)):
        P(993.5, y, str(i + 1))
    P(1023, 503, "2"); P(1023, 521, "1"); T(993, 453, "X1", 9); T(1023, 488, "X2", 9)
    W("X1:3", "X1:2", [(1007, 503), (1007, 485.5)], None); W("X1:2", "X1:1", [(1007, 485.5), (1007, 469)], None)
    W("X2:2", "X1:3", [(1014, 503), (1002, 503)], None)
    W("X1:4", "X1:5", [(1007, 521), (1007, 538)], None); W("X1:5", "X1:6", [(1007, 538), (1007, 556)], None)
    W("X2:1", "X1:4", [(1014, 521), (1002, 521)], None)
    T(1003, 575, "+  (207)", 7); T(1003, 440, "0 V  (208)", 7)

    # ---- inside: SMPS, MCB, ACS
    B(1186, 173, 1264, 294, "SMPS"); B(1325, 173, 1411, 285, "MCB"); B(1481, 173, 1637, 294, "ACS", ty=222)
    T(1559, 246, "EB / DG changeover", 7.5)
    P(1217, 173, "1"); P(1234, 173, "2"); T(1217, 188, "+", 8); T(1234, 188, "0V", 7)
    P(1217, 294, "2"); P(1234, 294, "1"); T(1203, 311, "L2", 7.5); T(1252, 311, "N2", 7.5)
    P(1360, 173, "1"); P(1377, 173, "2"); T(1360, 188, "L", 7.5); T(1377, 188, "N", 7.5)
    P(1364, 285, "1"); P(1381, 285, "2"); T(1348, 302, "L2", 7.5); T(1398, 302, "N2", 7.5)
    P(1550, 173, "2"); P(1567, 173, "1"); T(1550, 188, "L", 7.5); T(1567, 188, "N", 7.5)
    for x, a, b in ((1507, "EBL", "DGL"), (1593, "EBN", "DGN")):
        P(x, 294, "2"); P(x + 17, 294, "1"); T(x - 5, 311, a, 7.5); T(x + 25, 311, b, 7.5)
    T(1559, 328, "incoming EB and DG supply", 7.5)
    W("ACS:N", "MCB:N", [(1567, 164), (1567, 146), (1377, 146), (1377, 164)], (1500, 146))
    W("ACS:L", "MCB:L", [(1550, 164), (1550, 157), (1360, 157), (1360, 164)], (1430, 157))
    W("MCB:L2", "SMPS:L2", [(1364, 294), (1364, 348), (1217, 348), (1217, 303)], (1300, 348))
    W("MCB:N2", "SMPS:N2", [(1381, 294), (1381, 335), (1234, 335), (1234, 303)], (1300, 335)); dot(1234, 335)

    # ---- inside: SMPS output to START, EMS and X2
    W("SMPS:2", "X2:2", [(1234, 164), (1234, 146), (1046, 146), (1046, 503), (1032, 503)], (1130, 146))
    W("SMPS:1", "EMS:1", [(1217, 164), (1217, 157), (1060, 157), (1060, 917), (614, 917), (614, 934)], (780, 917))
    W("EMS:1", "START:1", [(614, 917), (458, 917), (458, 934)], (536, 917)); dot(614, 917)
    W("START:3", "X2:1", [(458, 1054), (458, 1091), (1046, 1091), (1046, 521), (1032, 521)], (780, 1091))

    # ---- door: lamps and push buttons
    for x, y, t, a, b in ((458, 812, "GREEN", "N2", "L4"), (614, 812, "RED", "N2", "L5"),
                          (458, 994, "START", "1", "3"), (614, 994, "EMS", "1", "L1")):
        s.ax.add_patch(Circle((x, y - D), 53, fc={"GREEN": "#d4f5dc", "RED": "#ffd6d6"}.get(t, "none"), ec="k", lw=1.1, zorder=2))
        T(x, y, t, 13); P(x, y - 60, "1"); P(x, y + 51, "1"); T(x + 26, y - 66, a, 10); T(x + 28, y + 57, b, 10)
    W("SMPS:N2", "RED:N2", [(1234, 335), (1234, 693), (614, 693), (614, 743)], (780, 693), (1234, 590, 90)); dot(614, 693)
    W("RED:N2", "GREEN:N2", [(614, 693), (458, 693), (458, 743)], (536, 693))
    W("R6:NO", "RED:L5", [(1290, 1053), (1290, 1134), (1074, 1134), (1074, 649), (892, 649), (892, 884), (614, 884), (614, 872)], (780, 880), (1002, 649))
    W("R7:NO", "GREEN:L4", [(1216, 1053), (1216, 1124), (1086, 1124), (1086, 675), (916, 675), (916, 898), (458, 898), (458, 872)], (536, 898), (1002, 675))
    W("EMS:L1", "R7:COM", [(614, 1054), (614, 1074), (937, 1074), (937, 707), (1100, 707), (1100, 1108), (1233, 1108), (1233, 1053)], (780, 1074), (1002, 707))
    W("R7:COM", "R6:COM", [(1233, 1108), (1307, 1108), (1307, 1053)], (1266, 1108)); dot(1233, 1108)

    # ---- J2 and relay board
    B(1126, 857, 1741, 1043, "8-CHANNEL RELAY", 1590, 930)
    jx = [1420 - 17.4 * i for i in range(8)]            # J2:1 .. J2:8 = relay header pins 2 .. 9
    for i, x in enumerate(jx):
        P(x, 597, str(i + 1))
    T(1280, 597, "J2", 9)
    use = [f or "spare" for f in fm] + ["RED", "GREEN", "spare"]
    for i, t in enumerate(["GND"] + [f"IN{j + 1} {u}" for j, u in enumerate(use)] + ["VCC"]):
        P(1437.4 - 17.4 * i, 865, str(i + 1)); T(1437.4 - 17.4 * i, 908, t, 7, rotation=90)
    P(1180, 865, "JD", 20, 6.5); T(1180, 900, "JD-VCC", 7, rotation=90)
    door = [("D23", 1), ("D22", 2), ("D21", 3), ("D19", 4), ("D18", 5), ("D25", 6), ("D26", 7), ("3V3", 8)]
    for i, (pin, j) in enumerate(door):
        if pin == "D18" and not fm[4]:
            continue
        y, lx, ly = 165 + 22 * i, 1172 - 13 * i, 372 + 12 * i
        W(f"ESP32:{pin}", f"J2:{j}", [(945, y), (lx, y), (lx, ly), (jx[j - 1], ly), (jx[j - 1], 588)], (1002, y))
        if j < 8:
            W(f"J2:{j}", f"REL:IN{j}", [(jx[j - 1], 606), (jx[j - 1], 856)], (jx[j - 1], 655 if j % 2 else 715, 90))
    W("J2:8", "REL:VCC", [(jx[7], 606), (jx[7], 780), (1280.8, 780), (1280.8, 856)], (jx[7], 715, 90))
    W("X1:1", "REL:GND", [(1002, 469), (1437.4, 469), (1437.4, 856)], (1140, 469), (1437.4, 715, 90))
    W("X1:6", "REL:JD-VCC", [(1002, 556), (1180, 556), (1180, 856)], (1120, 556), (1180, 775, 90))

    # ---- relay contacts
    for i in range(8):
        x = 1697 - 78 * i if i < 6 else (1233 if i == 6 else 1160)
        if i == 5:
            x = 1307
        T(x + 12, 1027, f"R{i + 1} {use[i]}", 7.5)
        for dx, t, nm in ((-17, "3", "NO"), (0, "2", "COM"), (17, "1", "NC")):
            P(x + dx, 1044, t); T(x + dx * 1.35, 1060 if dx else 1069, nm, 6.5, bbox=dict(fc="w", ec="none", pad=.2))
    return s


def client(S, p):
    ids = ", ".join(f for f in p["fm"] if f)
    s = S("Flow client (one set per flowmeter)", [
        f"Build one set for each of {ids}. Meter settings: Modbus RTU, 9600 baud, 8E1, m3/h and m3.",
        "Use a 3.3 V compatible RS-485 module. In Modbus mode the log is on D4 (115200), not USB.",
        "Unplug the RX and TX wires while uploading the sketch over USB.",
        "CHECK: confirm the A and B terminal names in the flowmeter manual. Swap A and B if there is no reply."])
    s.box(110, 200, 210, 400, "ESP8266 NodeMCU"); s.box(620, 200, 230, 400, "MAX485 MODULE")
    s.box(1130, 200, 190, 400, "FLOWMETER", "MagFlow 2400")
    for i, (a, b) in enumerate((("RX", "RO"), ("TX", "DI"), ("D0", "DE+RE"), ("3V3", "VCC"), ("GND", "GND"))):
        y = 245 + i * 75
        s.pin(320, y, a, "left"); s.pin(620, y, b, "right")
        s.wire(f"FC:{a}", f"MAX485:{b}", [(324, y), (616, y)])
    for y, n in ((245, "A"), (320, "B"), (545, "GND ")):
        n = n.strip(); s.pin(850, y, n, "left"); s.pin(1130, y, n, "right")
        s.wire(f"MAX485:{n}", f"FM:{n}", [(854, y), (1126, y)])
    return s


def schedule(S, wires):
    s = S("Wire schedule", ["Kept = as in the original panel.  Changed = new end point.  New = added wire.  Link = joined at the X1 / X2 connector.",
                            "Colours of new wires are suggestions. Change them in the CSV file."])
    rows = list(wires.values()); half = (len(rows) + 1) // 2
    for c, part in enumerate((rows[:half], rows[half:])):
        x = 45 + c * 680
        for dx, t in ((0, "Wire"), (60, "Colour"), (215, "From"), (360, "To"), (510, "Status")):
            s.text(x + dx, 55, t, 11, weight="bold")
        s.ax.plot([x, x + 610], [70, 70], "k", lw=1)
        for i, r in enumerate(part):
            y = 88 + i * 26
            s.text(x, y, r["Wire"])
            for k, col in enumerate(r["rgb"]):
                w = 26 / len(r["rgb"])
                s.ax.add_patch(Rectangle((x + 60 + k * w, y - 7), w, 14, fc=col, ec="k", lw=.6))
            s.text(x + 95, y, r["Colour"]); s.text(x + 215, y, r["From"]); s.text(x + 360, y, r["To"])
            s.text(x + 510, y, r.get("Status", ""))
    return s


def main():
    plt.rcParams.update({"pdf.fonttype": 42, "font.family": "DejaVu Sans"})
    for n, p in PANELS.items():
        wires, used, no = load(HERE / f"panel_{n}_wires.csv"), set(), [0]

        def S(title, notes, k=1.0):
            no[0] += 1
            return Sheet(n, wires, used, title, no[0], 3, notes, k)
        sheets = [layout(S, p, n), client(S, p), schedule(S, wires)]
        extra = set(wires) - used
        if extra:
            sys.exit(f"panel_{n}_wires.csv: From/To not on the drawing: {sorted(extra)}")
        out = HERE / f"BBPL_Panel_{n}_wiring_ESP32.pdf"
        with PdfPages(out) as pdf:
            for s in sheets:
                pdf.savefig(s.fig)
                plt.close(s.fig)
        print(f"{out.name}: {len(sheets)} sheets, {len(wires)} wires")


if __name__ == "__main__":
    main()
