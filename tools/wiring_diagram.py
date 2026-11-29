"""Generates docs/wiring.svg - the Atlas wiring diagram (ESP32 DevKit, INMP441, MAX98357A, SSD1306).

    python tools/wiring_diagram.py
Pins are drawn by GPIO name, not by physical position (pin order differs between DevKit clones).
"""
import os

W, H = 1000, 745
C = {"bg": "#ffffff", "ink": "#1f2328", "muted": "#57606a", "box": "#f6f8fa", "esp": "#e7f0ff",
     "mic": "#2563eb", "amp": "#16a34a", "i2c": "#9333ea", "v33": "#ea580c", "v5": "#dc2626",
     "gnd": "#1f2328", "rec": "#0891b2"}
out = []


def add(s):
    out.append(s)


def text(x, y, s, size=13, anchor="start", color=None, weight="normal", italic=False):
    add(f'<text x="{x}" y="{y}" font-size="{size}" text-anchor="{anchor}" fill="{color or C["ink"]}" '
        f'font-weight="{weight}"{" font-style=\"italic\"" if italic else ""}>{s}</text>')


def box(x, y, w, h, title, sub="", fill=None):
    add(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="8" fill="{fill or C["box"]}" '
        f'stroke="{C["ink"]}" stroke-width="1.5"/>')
    text(x + w / 2, y + 22, title, 15, "middle", weight="bold")
    if sub:
        text(x + w / 2, y + 39, sub, 11, "middle", C["muted"])


def wire(points, color, width=2.5, dash=False):
    d = " ".join(f"{'M' if i == 0 else 'L'} {x} {y}" for i, (x, y) in enumerate(points))
    add(f'<path d="{d}" fill="none" stroke="{color}" stroke-width="{width}" stroke-linejoin="round"'
        f'{" stroke-dasharray=\"6 4\"" if dash else ""}/>')


def dot(x, y, color):
    add(f'<circle cx="{x}" cy="{y}" r="4" fill="{color}"/>')


def pin(x, y, label, side, color=None):
    """small pin stub on a box edge; side = 'l' or 'r' or 't' or 'b' (label placed inside the box)."""
    add(f'<circle cx="{x}" cy="{y}" r="3.5" fill="{C["ink"]}"/>')
    if side == "l":
        text(x + 8, y + 4, label, 12, "start")
    elif side == "r":
        text(x - 8, y + 4, label, 12, "end")
    elif side == "t":                      # top pins: label outside the box, next to the wire
        text(x + 7, y - 6, label, 12, "start")
    else:
        text(x, y - 8, label, 12, "middle")


def ground(x, y):
    wire([(x, y), (x, y + 10)], C["gnd"], 2)
    for i, half in enumerate((10, 6.5, 3)):
        yy = y + 10 + i * 4
        add(f'<line x1="{x - half}" y1="{yy}" x2="{x + half}" y2="{yy}" stroke="{C["gnd"]}" stroke-width="2"/>')


def cap(x, y_top, y_bot, label, color, dashed=False, polar=False, label_side="r"):
    """vertical capacitor between y_top and y_bot (plates in the middle)."""
    mid = (y_top + y_bot) / 2
    wire([(x, y_top), (x, mid - 4)], color, 2, dashed)
    wire([(x, mid + 4), (x, y_bot)], C["gnd"], 2, dashed)
    add(f'<line x1="{x - 11}" y1="{mid - 4}" x2="{x + 11}" y2="{mid - 4}" stroke="{C["ink"]}" stroke-width="2.5"/>')
    if polar:
        add(f'<path d="M {x - 11} {mid + 7} Q {x} {mid + 1} {x + 11} {mid + 7}" fill="none" stroke="{C["ink"]}" stroke-width="2.5"/>')
        text(x - 16, mid - 6, "+", 12, "end")
    else:
        add(f'<line x1="{x - 11}" y1="{mid + 4}" x2="{x + 11}" y2="{mid + 4}" stroke="{C["ink"]}" stroke-width="2.5"/>')
    lines = label.split("|")
    for i, l in enumerate(lines):
        if label_side == "r":
            text(x + 16, mid - 2 + i * 14 - (len(lines) - 1) * 7, l, 11, "start", C["rec"] if dashed else C["muted"])
        else:
            text(x - 16, mid - 2 + i * 14 - (len(lines) - 1) * 7, l, 11, "end", C["rec"] if dashed else C["muted"])


add(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W}" height="{H}" '
    f'font-family="Segoe UI, Helvetica, Arial, sans-serif">')
add(f'<rect width="{W}" height="{H}" fill="{C["bg"]}"/>')
text(W / 2, 30, "Atlas - wiring", 20, "middle", weight="bold")

# ---------------------------------------------------------------- rails
RAIL33, RAIL5 = 70, 640
wire([(150, RAIL33), (900, RAIL33)], C["v33"], 4)
text(905, RAIL33 + 4, "3.3 V", 13, "start", C["v33"], "bold")
wire([(110, RAIL5), (520, RAIL5)], C["v5"], 4)
text(110, RAIL5 + 24, "5 V from USB (DevKit VIN)", 12, "start", C["v5"], "bold")

# ---------------------------------------------------------------- ESP32
EX, EY, EW, EH = 430, 110, 200, 480
box(EX, EY, EW, EH, "ESP32 DevKit", "WROOM-32, no PSRAM needed", C["esp"])
left = {"GPIO32": 170, "GPIO33": 210, "GPIO13": 250, "GPIO25": 350, "GPIO26": 390, "GPIO27": 430,
        "VIN (5 V)": 510, "GND": 550}
right = {"3V3": 170, "GND ": 210, "GPIO21 (SDA)": 280, "GPIO22 (SCL)": 320}
for k, y in left.items():
    pin(EX, y, k.strip(), "l")
for k, y in right.items():
    pin(EX + EW, y, k.strip(), "r")
text(EX + EW / 2, 470, "BOOT button (GPIO0)", 12, "middle", C["muted"])
text(EX + EW / 2, 486, "= push-to-talk (on board)", 12, "middle", C["muted"])
text(EX + EW / 2, EY + EH - 12, "USB to computer", 12, "middle", C["muted"], italic=True)

# ---------------------------------------------------------------- INMP441 microphone
MX, MY, MW, MH = 90, 108, 160, 202
box(MX, MY, MW, MH, "INMP441", "I2S microphone, 3.3 V only")
for lab, y in (("SCK", 170), ("WS", 210), ("SD", 250)):
    pin(MX + MW, y, lab, "r")
    wire([(MX + MW, y), (EX, y)], C["mic"])
pin(MX, 200, "L/R", "l")
pin(MX, 280, "GND", "l")
wire([(MX, 200), (68, 200), (68, 280)], C["gnd"], 2)
wire([(MX, 280), (68, 280), (68, 290)], C["gnd"], 2)
dot(68, 280, C["gnd"])
ground(68, 290)
text(60, 196, "L/R to GND", 11, "end", C["muted"])
text(60, 209, "= left slot", 11, "end", C["muted"])
pin(150, MY, "VDD", "t")
wire([(150, MY), (150, RAIL33)], C["v33"], 2.5)
dot(150, RAIL33, C["v33"])
wire([(150, 88), (300, 88), (300, 92)], C["rec"], 2, True)
cap(300, 92, 132, "100 nF at mic VDD|(recommended, #2)", C["v33"], dashed=True)
ground(300, 132)

# ---------------------------------------------------------------- MAX98357A amplifier + speaker
AX, AY, AW, AH = 90, 330, 160, 150
box(AX, AY, AW, AH, "MAX98357A", "I2S amp, 5 V")
for lab, y in (("LRC", 350), ("BCLK", 390), ("DIN", 430)):
    pin(AX + AW, y, lab, "r")
    wire([(AX + AW, y), (EX, y)], C["amp"])
text(AX + 10, AY + 75, "SD, GAIN: not", 11, "start", C["muted"])
text(AX + 10, AY + 89, "connected (9 dB,", 11, "start", C["muted"])
text(AX + 10, AY + 103, "always on)", 11, "start", C["muted"])
pin(115, AY + AH, "VIN", "b")
pin(160, AY + AH, "GND", "b")
pin(205, AY + AH, "+", "b")
pin(235, AY + AH, "-", "b")
wire([(115, AY + AH), (115, RAIL5)], C["v5"], 2.5)
dot(115, RAIL5, C["v5"])
wire([(160, AY + AH), (160, 505)], C["gnd"], 2)
ground(160, 505)
# speaker
wire([(205, AY + AH), (205, 520)], C["ink"], 2)
wire([(235, AY + AH), (235, 520)], C["ink"], 2)
add(f'<rect x="196" y="520" width="48" height="20" fill="{C["box"]}" stroke="{C["ink"]}" stroke-width="1.5"/>')
add(f'<path d="M 196 540 L 182 562 L 258 562 L 244 540 Z" fill="{C["box"]}" stroke="{C["ink"]}" stroke-width="1.5"/>')
text(220, 580, "speaker", 11, "middle", C["muted"])
text(270, 545, "OUT+/OUT- never", 11, "start", C["v5"])
text(270, 559, "to GND!", 11, "start", C["v5"])

# caps on the 5 V rail at the amp
cap(300, RAIL5, 705, "2x100 uF + 100 nF|at the amp", C["v5"], polar=True)
ground(300, 705)

# ESP32 VIN / GND
wire([(EX, 510), (395, 510), (395, RAIL5)], C["v5"], 2.5)
dot(395, RAIL5, C["v5"])
wire([(EX, 550), (415, 550), (415, 600)], C["gnd"], 2)
ground(415, 600)
cap(485, RAIL5, 705, "470-1000 uF across VIN-GND|(recommended: fixes the|Wi-Fi brown-out, #1)", C["v5"],
    dashed=True, polar=True)
wire([(485, RAIL5), (520, RAIL5)], C["v5"], 4)
ground(485, 705)

# ESP32 3V3 / GND (right)
wire([(EX + EW, 170), (665, 170), (665, RAIL33)], C["v33"], 2.5)
dot(665, RAIL33, C["v33"])
wire([(EX + EW, 210), (650, 210), (650, 222)], C["gnd"], 2)
ground(650, 222)
cap(715, RAIL33, 150, "100 nF on 3.3 V", C["v33"])
ground(715, 150)

# ---------------------------------------------------------------- SSD1306 OLED
OX, OY, OW, OH = 790, 200, 160, 160
box(OX, OY, OW, OH, "SSD1306 OLED", "128x64, I2C 0x3C")
for lab, y in (("SDA", 280), ("SCL", 320)):
    pin(OX, y, lab, "l")
for (lab, y), ey in zip((("SDA", 280), ("SCL", 320)), (280, 320)):
    wire([(EX + EW, ey), (OX, y)], C["i2c"])
pin(OX, 240, "GND", "l")
wire([(OX, 240), (765, 240), (765, 252)], C["gnd"], 2)
ground(765, 252)
pin(870, OY, "VCC", "t")
wire([(870, OY), (870, RAIL33)], C["v33"], 2.5)
dot(870, RAIL33, C["v33"])

# ---------------------------------------------------------------- legend + notes
lx, ly = 655, 420
add(f'<rect x="{lx}" y="{ly}" width="330" height="200" rx="8" fill="#ffffff" stroke="{C["muted"]}" stroke-width="1"/>')
text(lx + 14, ly + 24, "Legend", 13, weight="bold")
for i, (col, lab, dash) in enumerate((
        (C["mic"], "I2S microphone (input)", False), (C["amp"], "I2S amplifier (output)", False),
        (C["i2c"], "I2C display", False), (C["v33"], "3.3 V", False), (C["v5"], "5 V", False),
        (C["rec"], "recommended fix (not on the prototype)", True))):
    y = ly + 46 + i * 18
    wire([(lx + 14, y - 4), (lx + 44, y - 4)], col, 3, dash)
    text(lx + 54, y, lab, 12)
text(lx + 14, ly + 168, "Wire by GPIO label: pin order differs between", 11, color=C["muted"])
text(lx + 14, ly + 182, "DevKit clones. Never put 5 V on 3.3 V or a GPIO.", 11, color=C["muted"])

add("</svg>")
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs", "wiring.svg")
with open(path, "w", encoding="utf-8") as f:
    f.write("\n".join(out))
print("wrote", os.path.normpath(path))
