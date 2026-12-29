#!/usr/bin/env python3
"""Draws the client field wiring PDFs (outside the panel), one per unit.

Run:  python3 make_field_drawings.py      (needs matplotlib)
Texts, tag numbers and title block values are in the settings below.
"""
from pathlib import Path

import matplotlib
matplotlib.use("pdf")
import matplotlib.pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages
from matplotlib.patches import Arc, Circle, Ellipse, FancyBboxPatch, Rectangle

HERE = Path(__file__).resolve().parent
PROJECT = "Borewell Automation System"
CLIENT = "BBPL"
COMPANY = "Electro Meter Corporation"
REV, DATE = "0", "29-12-2026"

# pumps: (number, IoT box tag, flowmeter tag, contactor tag), left to right
UNITS = {
    1: dict(pumps=[(1, 1, 2, 3), (2, 4, 5, 6), (3, 7, 8, 9), (4, 10, 11, 12)], router=13, panel=14, relay=15),
    2: dict(pumps=[(5, 1, 2, 3), (6, 4, 5, 6), (7, 7, 8, 9), (8, 13, 14, 15), (9, 10, 11, 12)],
            router=16, panel=17, relay=18),
}

# 4-core cable, flowmeter to IoT box: (flowmeter terminal, IoT box terminal, colour name, drawing colour)
CORES = [("24V", "24V", "Red", "#d42020"), ("COM", "GND", "Green", "#14913a"),
         ("RS+", "RS+", "Blue", "#1f5fd0"), ("RS-", "RS-", "Yellow", "#f5c400")]

INK, MUTED, LINE = "#1d2939", "#5b6778", "#9aa5b4"
LAN = "#2e8b57"
OURS, THEIRS = "#cfe8b8", "#fbd3a4"
W, H = 1680, 1188


class Sheet:
    def __init__(self, unit, title, no, total=3):
        self.fig = plt.figure(figsize=(16.54, 11.69))                # A3 landscape
        self.ax = ax = self.fig.add_axes([0, 0, 1, 1])
        ax.set_xlim(0, W); ax.set_ylim(H, 0); ax.axis("off")
        self.rect(24, 24, W - 48, H - 48, lw=1.6)
        self.rect(24, 24, W - 48, 62, fc=INK, lw=0)
        self.text(48, 55, f"UNIT {unit}  |  {title.upper()}", 19, color="w", weight="bold")
        self.text(W - 48, 55, PROJECT, 13, "right", color="w")
        x, y = 1262, 974                                            # title block
        self.rect(x, y, W - 24 - x, H - 24 - y, lw=1.4)
        rows = [("Prepared by", COMPANY), ("Client", CLIENT), ("Title", f"Unit {unit} - {title}"),
                ("Drawing no.", f"BBPL-U{unit}-FW-{no:02d}"), ("Sheet / Rev / Date", f"{no} of {total}   /   {REV}   /   {DATE}")]
        for i, (a, b) in enumerate(rows):
            yy = y + 28 * i
            self.line([(x, yy + 28), (W - 24, yy + 28)], LINE, .8)
            self.text(x + 10, yy + 14, a, 8.5, color=MUTED)
            self.text(x + 122, yy + 14, b, 9.5, weight="bold" if i in (0, 2) else "normal")
        for i, a in enumerate(("Drawn", "Checked", "Client approval")):
            xx = x + i * 131.3
            if i:
                self.line([(xx, y + 140), (xx, H - 24)], LINE, .8)
            self.text(xx + 8, y + 152, a, 8, color=MUTED)

    def text(self, x, y, s, size=10, ha="left", color=INK, **kw):
        kw.setdefault("zorder", 8)
        self.ax.text(x, y, s, fontsize=size, ha=ha, va=kw.pop("va", "center"), color=color, **kw)

    def rect(self, x, y, w, h, fc="none", ec=INK, lw=1.2, **kw):
        self.ax.add_patch(Rectangle((x, y), w, h, fc=fc, ec=ec, lw=lw, **kw))

    def box(self, x, y, w, h, fc="w", ec=INK, lw=1.5, r=8, z=4, **kw):
        self.ax.add_patch(FancyBboxPatch((x + r, y + r), w - 2 * r, h - 2 * r, boxstyle=f"round,pad={r}",
                                         fc=fc, ec=ec, lw=lw, zorder=z, **kw))

    def line(self, pts, c=INK, lw=1.5, arrow=False, z=3, **kw):
        xs, ys = zip(*pts)
        self.ax.plot(xs, ys, color=c, lw=lw, zorder=z, solid_capstyle="butt", **kw)
        if arrow:
            self.ax.annotate("", pts[-1], pts[-2], zorder=z + 2,
                             arrowprops=dict(arrowstyle="-|>,head_width=.32,head_length=.6", color=c, lw=0, shrinkA=0, shrinkB=0))

    def term(self, x, y, t, w=34):
        """Terminal, 24 high, top edge at y."""
        self.rect(x - w / 2, y, w, 24, fc="#e7ecf2", lw=1.1, zorder=6)
        self.text(x, y + 12, t, 8.5, "center", weight="bold")

    def core(self, x, y0, y1, label="", c=INK):
        self.line([(x, y0), (x, y1)], "#333333", 3.2); self.line([(x, y0), (x, y1)], c, 2, z=3.1)
        if label:
            self.text(x, (y0 + y1) / 2 + 12, label, 8.5, "center", rotation=90, bbox=dict(fc="w", ec="none", pad=.8))

    def cable(self, x0, x1, y, name, kind):
        """Ring around the cores of one cable, with the cable number."""
        self.ax.add_patch(Ellipse(((x0 + x1) / 2, y), x1 - x0 + 26, 13, fill=False, ec=INK, lw=1.2, zorder=6))
        self.text(x1 + 20, y - 1, name, 10, weight="bold"); self.text(x1 + 20, y + 15, kind, 8.5, color=MUTED)

    def earth(self, x, y0, y):
        self.line([(x, y0), (x, y)], INK, 2)
        for i, w in enumerate((13, 8, 3)):
            self.line([(x - w, y + 5 * i), (x + w, y + 5 * i)], INK, 2)

    def wifi(self, x, y, c=INK, k=1.0):
        self.ax.add_patch(Circle((x, y), 3 * k, fc=c, ec="none", zorder=7))
        for r in (9, 16, 23):
            self.ax.add_patch(Arc((x, y), 2 * r * k, 2 * r * k, theta1=-90, theta2=0, color=c, lw=2.6 * k, zorder=7))

    def tag(self, x, y, n, ours):
        self.box(x - 14, y - 9, 28, 18, OURS if ours else THEIRS, "#7d8896", .8, 4, z=7)
        self.text(x, y, str(n), 9, "center", weight="bold", zorder=9)

    def wifi(self, x, y, c=INK, k=1.0):
        self.ax.add_patch(Circle((x, y), 3 * k, fc=c, ec="none", zorder=7))
        for r in (9, 16, 23):
            self.ax.add_patch(Arc((x, y), 2 * r * k, 2 * r * k, theta1=-90, theta2=0, color=c, lw=2.6 * k, zorder=7))

    def table(self, x, y, widths, rows, h=30, size=9):
        w = sum(widths)
        self.rect(x, y, w, h, fc=INK, lw=0, zorder=3)
        for i, r in enumerate(rows):
            yy, xx = y + i * h, x
            if i and i % 2 == 0:
                self.rect(x, yy, w, h, fc="#f2f5f8", lw=0, zorder=2)
            for cw, c in zip(widths, r):
                self.text(xx + 8, yy + h / 2, c, size, color="w" if i == 0 else INK, weight="bold" if i == 0 else "normal")
                xx += cw
            self.line([(x, yy + h), (x + w, yy + h)], LINE, .7)
        self.rect(x, y, w, h * len(rows), ec=INK, lw=1.1, zorder=4)

    def notes(self, x, y, items, title="NOTES"):
        self.text(x, y, title, 11, weight="bold")
        for i, t in enumerate(items):
            self.text(x, y + 25 + 21 * i, f"{i + 1}.", 9.2); self.text(x + 20, y + 25 + 21 * i, t, 9.2)


def field(unit, u):
    s = Sheet(unit, "Field Wiring Diagram", 1)
    n = len(u["pumps"])
    step = (W - 88) / n
    s.box(44, 748, W - 88, 132, "#f7f9fb", lw=2, r=5); s.tag(70, 739, u["panel"], True)
    for i, (k, ib, fm, ct) in enumerate(u["pumps"]):
        left = 44 + step * i
        x = left + (step - 318) / 2 + 127
        if i:
            s.line([(left, 104), (left, 736)], "#d5dbe3", 1, linestyle=(0, (4, 4)), z=1)
        pins = [x - 63 + 42 * j for j in range(4)]
        # IoT box
        s.box(x - 95, 122, 190, 84, r=5); s.text(x - 80, 146, f"IB {k}", 13, weight="bold"); s.text(x - 80, 166, "IoT box", 9, color=MUTED)
        s.tag(x - 72, 113, ib, True); s.wifi(x + 62, 160); s.text(x + 54, 153, "Wi-Fi", 8.5, "right", MUTED)
        # flowmeter
        s.box(x - 95, 338, 190, 104, r=5); s.text(x - 80, 382, f"FM {k}", 13, weight="bold"); s.text(x - 80, 401, "Flowmeter", 9, color=MUTED)
        s.text(x + 82, 382, "MagFlow 2400", 8.5, "right", MUTED); s.tag(x - 112, 349, fm, True)
        for j, (a, b, name, c) in enumerate(CORES):
            s.term(pins[j], 182, b); s.term(pins[j], 338, a)
            s.core(pins[j], 206, 338, f"{j + 1} {name}", c)
        s.cable(pins[0], pins[3], 226, f"W{k}1", "4-core")
        # flowmeter supply and earth
        for j, t in enumerate(("L", "N", "E")):
            s.term(pins[j], 418, t)
        for j in (0, 1):
            s.line([(pins[j], 494), (pins[j], 443)], INK, 2, True)
        s.cable(pins[0], pins[1], 462, "", ""); s.earth(pins[2], 442, 484)
        s.text(x - 84, 462, f"W{k}2", 10, "right", weight="bold")
        s.text((pins[0] + pins[1]) / 2, 506, "230 V AC supply", 9, "center")
        s.text(pins[2] + 20, 478, "Earth", 9)
        # pump starter and motor
        s.box(x - 75, 540, 150, 92, r=5); s.text(x, 562, f"C {k}", 13, "center", weight="bold")
        s.text(x, 581, "Pump starter / contactor", 8.5, "center", MUTED); s.text(x, 597, "Interlock terminals", 8, "center", MUTED)
        s.tag(x - 52, 531, ct, False)
        s.ax.add_patch(Circle((x + 150, 586), 29, fc="w", ec=INK, lw=1.6, zorder=5))
        s.text(x + 150, 580, f"M {k}", 12, "center", weight="bold"); s.text(x + 150, 596, "Pump", 8, "center", MUTED)
        s.line([(x - 116, 586), (x - 75, 586)], INK, 2, True); s.text(x - 98, 572, "Supply", 8, "center", MUTED)
        s.line([(x + 75, 586), (x + 121, 586)], INK, 2.6); s.text(x + 150, 545, "Existing cable", 8, "center", MUTED)
        # interlock cable, straight down to the relay contact in the panel
        for q, t, core in ((x - 21, "1", "1"), (x + 21, "2", "2")):
            s.term(q, 608, t); s.core(q, 632, 748, core)
            s.term(q, 748, "COM" if t == "1" else "NC", 38)
        s.cable(x - 21, x + 21, 654, f"W{k}3", "2-core")
        s.line([(x - 21, 772), (x - 21, 800), (x + 18, 792)], INK, 1.8, z=5); s.line([(x + 21, 772), (x + 21, 800), (x + 14, 800), (x + 14, 787)], INK, 1.8, z=5)
        s.text(x + 50, 784, f"R{i + 1}", 12, weight="bold"); s.text(x + 50, 801, f"FM {k} interlock", 8.5, color=MUTED)
    s.line([(60, 818), (W - 60, 818)], LINE, .9, z=5)
    s.text(W - 60, 850, f"CONTROL PANEL {unit}", 15, "right", weight="bold")
    s.text(W - 300, 850, f"8-channel relay module, {n} channels used", 9.5, "right", MUTED); s.tag(W - 584, 850, u["relay"], True)

    # panel bottom terminals: network and incoming supply
    s.term(120, 856, "RJ45", 48); s.text(120, 842, "Network", 8.5, "center", MUTED)
    s.line([(120, 880), (120, 948)], LAN, 3); s.text(134, 906, "W01", 10, weight="bold"); s.text(134, 922, "Ethernet cable", 8.5, color=MUTED)
    s.box(56, 948, 128, 52, r=5); s.text(76, 966, "ROUTER", 11, weight="bold"); s.text(76, 984, "Wi-Fi network", 8.5, color=MUTED)
    s.wifi(194, 990); s.tag(74, 1009, u["router"], False)
    for x, a, cable, name in ((320, "EB", "W02", "Grid supply (EB)"), (470, "DG", "W03", "Generator supply (DG)")):
        for j, t in enumerate("LN"):
            s.term(x + 42 * j, 856, a + t, 38); s.line([(x + 42 * j, 940), (x + 42 * j, 881)], INK, 2, True)
        s.cable(x, x + 42, 904, cable, "2-core"); s.text(x + 21, 954, name, 9, "center")
    s.text(48, 1046, "KEY", 11, weight="bold")
    s.text(48, 1069, f"W{u['pumps'][0][0]}1, W01 ...", 9.2, weight="bold"); s.text(150, 1069, "Cable number (see cable schedule, sheet 3)", 9.2)
    s.text(48, 1090, "1 Red ...", 9.2, weight="bold"); s.text(150, 1090, "Core number and colour", 9.2)
    s.tag(62, 1113, "n", True); s.text(150, 1113, "Item supplied by EMC", 9.2)
    s.tag(62, 1136, "n", False); s.text(150, 1136, "Item supplied by customer", 9.2)
    s.line([(600, 896), (600, 1164)], LINE, .9)
    s.notes(620, 916, [
        "This drawing shows connections only. It is not to scale and does not show cable routes.",
        "The 4-core cable carries 24 V DC, GND, RS+ and RS- from each flowmeter to its IoT box.",
        "Each IoT box sends flow and volume over Wi-Fi, through the router, to the control panel.",
        "Relay contacts are shown with no interlock. The contact opens when a limit is exceeded. See sheet 2.",
        "Flowmeter supply is shown for the AC model (85 to 265 V AC). Confirm the model on the nameplate.",
        "Flowmeter earth resistance must be below 10 ohm. Earth the control panel to local regulations.",
        "Starter interlock terminal numbers must be matched to the customer's starter on site.",
        "Run data and interlock cables separately from motor power cables.",
        "Electrical work must be done by qualified persons with the supply isolated."])
    return s


def schedule(unit, u):
    s = Sheet(unit, "Cable Schedule and Scope", 3)
    E, C = "EMC", "Customer"
    rows = [("Cable", "From", "To", "Cores", "Purpose", "Scope")]
    for i, (k, *_ ) in enumerate(u["pumps"]):
        rows += [(f"W{k}1", f"FM {k}: 24V, COM, RS+, RS-", f"IB {k}: 24V, GND, RS+, RS-", "4", "IoT box power and RS-485 data", E),
                 (f"W{k}2", "230 V AC supply", f"FM {k}: L, N", "2", "Flowmeter supply", C),
                 (f"W{k}3", f"Panel: R{i + 1} COM, NC", f"C {k}: interlock terminals 1, 2", "2", "Pump interlock", C)]
    rows += [("W01", "Router: LAN port", "Panel: RJ45", "Ethernet", "Network", C), ("W02", "Grid supply (EB)", "Panel: EBL, EBN", "2", "Panel supply", C),
             ("W03", "Generator supply (DG)", "Panel: DGL, DGN", "2", "Panel supply", C)]
    s.text(48, 118, "CABLE SCHEDULE", 11, weight="bold")
    s.table(48, 134, (70, 270, 290, 90, 290, 130), rows, 29, 9.5)
    y = 134 + 29 * len(rows) + 40
    s.text(48, y, "4-CORE CABLE, CORE BY CORE (same for every flowmeter)", 11, weight="bold")
    use = ("24 V DC to IoT box", "0 V to IoT box", "RS-485 positive", "RS-485 negative")
    s.table(48, y + 16, (70, 270, 290, 90, 290), [("Core", "Flowmeter terminal", "IoT box terminal", "Colour", "Function")] +
            [(str(j + 1), a, b, c, use[j]) for j, (a, b, c, _) in enumerate(CORES)], 29, 9.5)
    tags = lambda c: ", ".join(str(v) for v in sorted(p[c] for p in u["pumps"]))
    s.text(1262, 118, "SCOPE OF SUPPLY", 11, weight="bold")
    s.table(1262, 134, (156, 44, 108, 78), [
        ("Item", "Code", "Tag no.", "Scope"), ("IoT box", "IB", tags(1), E), ("Flowmeter", "FM", tags(2), E),
        ("Contactor", "C", tags(3), C), ("Router", "-", str(u["router"]), C), ("Control panel", "-", str(u["panel"]), E),
        ("8-channel relay module", "R", str(u["relay"]), E), ("Pump motor", "M", "-", "Existing"), ("Power supply", "-", "-", C),
        ("4-core cable", "W", "-", E), ("Ethernet cable (RJ45)", "W", "-", C), ("Relay cable", "W", "-", C), ("Water pipe", "-", "-", C)], 29, 9)
    s.text(1262, 534, "EMC = " + COMPANY, 9, color=MUTED)
    s.notes(48, 974, [
        "Cable lengths and conductor sizes must be selected for the site distance, load and installation method.",
        "Use twisted pairs for RS+ / RS-. A screened cable is recommended near motor cables, with the screen earthed at one end only.",
        "Mark both ends of every cable with its cable number.",
        "Record any site change to core colours on this sheet."])
    return s


def control(unit, u):
    s = Sheet(unit, "Contactor Interlock Connection", 2)
    n = len(u["pumps"])
    s.text(48, 122, "TYPICAL CONTROL CIRCUIT FOR ONE PUMP", 13, weight="bold")
    s.text(48, 146, "Repeat for each pump using the table below (n = pump number for C n and W n3). Contacts are shown with the pump stopped and no interlock.", 10, color=MUTED)
    y, yn = 300, 520
    s.rect(560, 208, 236, 176, fc="#f1f8ea", ec="#6a994e", lw=1.4, linestyle=(0, (6, 4)), zorder=1)
    s.text(678, 226, f"INSIDE CONTROL PANEL {unit}  (EMC)", 9.5, "center", "#44692f", weight="bold")
    dot = lambda x, yy: s.ax.add_patch(Circle((x, yy), 4.5, fc=INK, ec=INK, zorder=6))
    ring = lambda x, yy: s.ax.add_patch(Circle((x, yy), 4.5, fc="w", ec=INK, lw=1.4, zorder=6))

    def contact(x, yy, closed, a, b):
        """Contact between x and x+60, blade hinged on the left."""
        s.line([(x, yy), (x + 52, yy - (9 if closed else 24))], INK, 2.2)
        if closed:                                                  # NC: blade rests on the fixed contact
            s.line([(x + 47, yy), (x + 47, yy - 15)], INK, 2.2); s.line([(x + 47, yy), (x + 60, yy)], INK, 2.2)
        ring(x, yy); ring(x + 60, yy)
        s.text(x - 2, yy + 17, a, 8.5, "center", MUTED); s.text(x + 62, yy + 17, b, 8.5, "center", MUTED)

    w = lambda *p: s.line(list(p), INK, 2)
    s.text(60, y, "L", 14, weight="bold"); s.text(60, yn, "N", 14, weight="bold")
    ring(92, y); ring(92, yn)
    w((97, y), (130, y)); s.rect(130, y - 11, 64, 22, fc="w", lw=1.8, zorder=4); w((130, y), (194, y)); s.text(162, y - 34, "Control fuse", 9.5, "center")
    w((194, y), (255, y)); contact(260, y, True, "95", "96"); s.text(290, y - 34, "Overload relay", 9.5, "center")
    w((325, y), (415, y)); contact(420, y, True, "1", "2"); s.text(450, y - 34, "STOP", 9.5, "center")
    w((485, y), (643, y)); contact(648, y, True, "COM", "NC"); s.text(678, y - 38, "Relay Rn", 11, "center", weight="bold")
    s.text(678, y + 48, "Opens when the", 9, "center", MUTED); s.text(678, y + 64, "flow or volume limit is exceeded", 9, "center", MUTED)
    for x in (560, 796):
        s.rect(x - 7, y - 7, 14, 14, fc="w", lw=1.6, zorder=6)
    s.text(522, y - 14, "W n3, core 1", 8.5, "center", MUTED); s.text(826, y - 14, "core 2", 8.5, "center", MUTED)
    w((713, y), (885, y)); dot(850, y); contact(890, y, False, "3", "4"); s.text(920, y - 40, "START", 9.5, "center")
    w((955, y), (1040, y)); dot(990, y)
    w((850, y), (850, y + 90), (885, y + 90)); contact(890, y + 90, False, "13", "14"); w((955, y + 90), (990, y + 90), (990, y))
    s.text(920, y + 126, "Contactor holding contact", 9.5, "center")
    w((1040, y), (1100, y), (1100, 372)); s.rect(1070, 372, 60, 44, fc="w", lw=2, zorder=4); s.text(1100, 394, "C n", 12, "center", weight="bold")
    s.text(1108, 362, "A1", 8.5, color=MUTED); s.text(1108, 428, "A2", 8.5, color=MUTED)
    s.text(1142, 387, "Contactor", 9.5); s.text(1142, 403, "coil", 9.5)
    w((1100, 416), (1100, yn), (97, yn))
    s.text(300, 482, "Outside the shaded area: customer scope", 9.5, "center", MUTED)

    s.text(48, 582, "CONNECTION SCHEDULE", 11, weight="bold")
    rows = [("Flowmeter", "Relay", "Panel relay contacts", "Cable", "Contactor", "Pump")]
    rows += [(f"FM {p[0]}", f"R{i + 1}", f"R{i + 1}: COM (2) and NC (1)", f"W{p[0]}3", f"C {p[0]}", f"M {p[0]}") for i, p in enumerate(u["pumps"])]
    s.table(48, 600, (105, 70, 205, 75, 100, 75), rows, 34, 10)
    s.text(720, 582, "OPERATION", 11, weight="bold")
    s.table(720, 600, (170, 90, 100, 150), [
        ("Condition", "Relay Rn", "COM - NC", "Pump"), ("Within limits", "Off", "Closed", "Can run"),
        ("Limit exceeded", "On", "Open", "Stops"), ("Back within limits", "Off", "Closed", "Waits for START")], 34, 10)

    s.text(1262, 582, "DEVICE LIST", 11, weight="bold")
    s.table(1262, 600, (230, 146), [("Device", "Scope"), (f"Relay module ({u['relay']})", "EMC"),
            ("Contactor and overload relay", "Customer"), ("START / STOP buttons", "Customer"),
            ("Control fuse", "Customer"), ("Cable W n3, panel to contactor", "Customer")], 34, 9.5)

    s.line([(24, 850), (W - 24, 850)], LINE, 1)
    s.notes(48, 878, [
        "This is a typical circuit. Adapt it to the customer's existing starter and record the final terminal numbers on site.",
        "The relay contact switches the contactor coil only. It must never carry motor current.",
        "Contactor coil voltage and current must be within the relay contact rating. Otherwise use an interposing relay.",
        "Keep the holding contact. After a trip the pump then stays off until START is pressed, which prevents repeated restarts.",
        "Fit a suppressor (RC snubber) across an AC contactor coil.",
        "The interlock does not stop the pump if the control panel loses power. Do not use it as a safety or emergency-stop function.",
        "Existing motor protection (overload, short circuit, dry run, phase failure) must stay in service.",
        "All electrical work must be done by qualified persons with the supply isolated, following local regulations."])
    return s


def main():
    plt.rcParams.update({"pdf.fonttype": 42, "font.family": ["Liberation Sans", "DejaVu Sans"]})
    for unit, u in UNITS.items():
        out = HERE / f"BBPL_Unit_{unit}_field_wiring.pdf"
        with PdfPages(out, metadata={"Title": f"BBPL Unit {unit} field wiring", "Author": COMPANY}) as pdf:
            for s in (field(unit, u), control(unit, u), schedule(unit, u)):
                pdf.savefig(s.fig); plt.close(s.fig)
        print(out.name)


if __name__ == "__main__":
    main()
