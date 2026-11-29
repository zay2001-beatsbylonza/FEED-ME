#!/usr/bin/env python3
"""Build FEED ME's MPC screen ("Plugin Skins"): a money-green space console.

Runs the SDK's gen_ui.py with ui.json, then:
  * FEED page: a console background (starfield, intake-port window, title), the feed circle
    (a film strip following the "Orb" value: 6 sizes x 8 spin frames, so it grows with
    every feed and spins faster when fuller), the status line ("Yum. Feed me more."),
    a wide sample picker with "3 / 12", and big FEED ME / MUTATE / EMPTY buttons.
  * OSC / WARP / AMP pages: the same starfield console behind the knobs.
  * Q-Links: buttons are never on a Q-Link (no accidental feeds); in Program Q-Link mode the
    16 knobs play the warp and filter.

Usage (after a native build wrote build/params.json):
    python3 tools/make_skin.py <path to mpc-plugin-builder-sdk>
Writes skins/, which the SDK's build.py copies verbatim. Needs Pillow.
"""
import copy, json, math, os, random, shutil, subprocess, sys, tempfile
from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
PLUGIN = os.path.dirname(HERE)

BG = (4, 20, 12, 255); PANEL = (10, 46, 26, 255); LINE = (31, 107, 63, 255); INK = (233, 247, 236, 255)
DIM = (159, 207, 174, 255); MONEY = (133, 187, 101, 255); HOT = (61, 220, 132, 255); GOLD = (226, 192, 68, 255)
DARK = (3, 23, 12, 255); LCD = (95, 208, 143, 255)
W0, H0 = 1280, 628
SLOT_X, SLOT_W, SLOT_H = [23, 343, 663, 983], 278, 107
ROW_Y = [45, 196, 346, 497]
PORT = (24, 12, 600, 322)            # the intake-port window (feed circle)
ORB = 300                            # orb frame size
ORB_POS = (PORT[0] + (PORT[2] - ORB) // 2, PORT[1] + 11)
STATUS = (650, 236, 600, 52)
SIZES, PHASES = 6, 8   # 48 frames x 300 px = 14400 px (MPC image limit 16384 px)
BUTTONS = {"Feed Me": ("TAP TO", "FEED ME"), "Mutate": ("RE-CHOP", "MUTATE"), "Clear All": ("START OVER", "CLEAR ALL"),
           "Mangle": ("SAMPLE", "MANGLE"), "Save Chops": ("16 WAVS", "SAVE CHOPS"),
           "Load Osc 1": ("LOAD TO", "OSC 1"), "Load Osc 2": ("LOAD TO", "OSC 2"), "Load Osc 3": ("LOAD TO", "OSC 3"),
           "Learn Pads": ("HIT PADS 1-16", "LEARN")}
# Multi-choice switches: each option's name is printed on its segment, so you can see what's set.
SEGMENTS = {"Mode": ["SYNTH", "MANGLE"], "Bars": ["1", "2", "4"], "Loop Trigger": ["KEY", "AUTO", "OFF"],
            "Note Map": ["MPC", "C1", "CLASSIC", "LEARNED"]}
PADS = ["Pad %d" % i for i in range(1, 17)]
PICKERS = [(0, "Sample", "Sample Pos"), (3, "One-Shot", "One-Shot Pos")]   # (tab, picker, readout)
TABS = 6
FONT_DIRS = ["/usr/share/fonts/truetype/dejavu", "/System/Library/Fonts/Supplemental", "/Library/Fonts"]


def font(bold, size):
    names = ["DejaVuSans-Bold.ttf", "Arial Bold.ttf"] if bold else ["DejaVuSans.ttf", "Arial.ttf"]
    for d in FONT_DIRS:
        for n in names:
            p = os.path.join(d, n)
            if os.path.exists(p):
                return ImageFont.truetype(p, size)
    sys.exit("make_skin: no DejaVu or Arial font found")


def brackets(d, x, y, w, h, c=HOT, n=18, t=3):
    d.line([x, y + n, x, y, x + n, y], fill=c, width=t)
    d.line([x + w - n, y + h, x + w, y + h, x + w, y + h - n], fill=c, width=t)


def starfield(seed, n=160):
    img = Image.new("RGBA", (W0, H0), BG)
    d = ImageDraw.Draw(img)
    for y in range(H0):   # faint vertical glow toward the top
        k = max(0.0, 1 - y / H0)
        d.line([0, y, W0, y], fill=(4 + int(10 * k), 20 + int(26 * k), 12 + int(14 * k), 255))
    rnd = random.Random(seed)
    for _ in range(n):
        x, y, r = rnd.randrange(W0), rnd.randrange(H0), rnd.choice([1, 1, 1, 2])
        a = rnd.randrange(60, 200)
        d.ellipse([x, y, x + r, y + r], fill=(200, 255, 220, a))
    return img


def console_page():
    img = starfield(3, 120)
    d = ImageDraw.Draw(img)
    for i in range(0, W0, 4):   # brushed-metal hint along the bottom rail
        d.line([i, H0 - 6, i, H0], fill=(18, 56, 34, 255))
    return img


def feed_page():
    img = starfield(1)
    d = ImageDraw.Draw(img)
    # intake port window
    x, y, w, h = PORT
    d.rounded_rectangle([x, y, x + w, y + h], 22, fill=(2, 10, 6, 255), outline=(42, 90, 62, 255), width=4)
    d.rounded_rectangle([x + 8, y + 8, x + w - 8, y + h - 8], 16, outline=LINE, width=2)
    rnd = random.Random(9)
    for _ in range(70):
        sx, sy = rnd.randrange(x + 14, x + w - 14), rnd.randrange(y + 14, y + h - 14)
        d.point((sx, sy), fill=(190, 255, 215, rnd.randrange(60, 180)))
    d.text((x + 22, y + 18), "INTAKE PORT", font=font(False, 15), fill=LCD)
    brackets(d, x - 4, y - 4, w + 8, h + 8)
    # right console: title, subtitle, LEDs, status box
    tx = 650
    d.text((tx, 22), "FEED ME", font=font(True, 64), fill=HOT)
    d.text((tx + 3, 100), "7-VOICE WARP SYNTH  ·  BEATSBYLONZA", font=font(False, 17), fill=DIM)
    for k in range(5):
        cx = tx + 10 + k * 22
        d.ellipse([cx, 140, cx + 10, 150], fill=HOT if k < 3 else (15, 51, 32, 255))
    d.text((tx + 124, 136), "SYS ONLINE", font=font(False, 15), fill=LCD)
    d.text((tx + 3, 176), "Put WAV, MP3, AIFF or FLAC in  MPC User › Feed Me  (or send with GPP Link)", font=font(False, 15), fill=(120, 170, 140, 255))
    sx, sy, sw, sh = STATUS
    d.rounded_rectangle([sx - 6, sy - 10, sx + sw, sy + sh + 10], 12, fill=(2, 11, 6, 255), outline=LINE, width=2)
    for yy in range(sy - 8, sy + sh + 8, 3):
        d.line([sx - 4, yy, sx + sw - 2, yy], fill=(0, 0, 0, 70))
    brackets(d, tx - 12, 12, 618, 322, MONEY, 16, 2)
    # wide picker frame (row 2, columns 0-1)
    px, py = SLOT_X[0], ROW_Y[2]
    d.rounded_rectangle([px + 6, py + 6, px + SLOT_W + 320 - 6, py + SLOT_H - 6], 12, fill=(6, 30, 17, 255), outline=LINE, width=2)
    return img


def sounds_page():
    img = console_page()
    d = ImageDraw.Draw(img)
    px, py = SLOT_X[0], ROW_Y[0]
    d.rounded_rectangle([px + 6, py + 6, px + SLOT_W + 320 - 6, py + SLOT_H - 6], 12, fill=(6, 30, 17, 255), outline=LINE, width=2)
    d.text((SLOT_X[0] + 8, ROW_Y[2] + 20), "ONE-SHOT KEYGROUPS", font=font(True, 30), fill=HOT)
    d.text((SLOT_X[0] + 10, ROW_Y[2] + 66), "Load a sound (WAV, MP3, AIFF, FLAC) into an oscillator, play it across the keys.", font=font(False, 19), fill=DIM)
    d.text((SLOT_X[0] + 10, ROW_Y[2] + 96), "Root = the note it was recorded at.  Loop = keep sounding while held.", font=font(False, 19), fill=DIM)
    d.text((SLOT_X[0] + 10, ROW_Y[2] + 126), "Put sounds in  MPC User \u203a Feed Me \u203a One Shots", font=font(False, 19), fill=(120, 170, 140, 255))
    d.text((SLOT_X[0] + 10, ROW_Y[3] + 70), "FEED ME and BeatsbyLonza LLC are not responsible for clearing any samples the user may have used.", font=font(False, 16), fill=(120, 170, 140, 255))
    return img


def pad_image(n, lit, W=266, H=95):
    img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    if lit:
        d.rounded_rectangle([0, 0, W - 1, H - 1], 12, fill=(61, 220, 132, 255), outline=(190, 255, 215, 255), width=3)
        ink, sub = DARK, (6, 60, 30, 255)
    else:
        d.rounded_rectangle([0, 0, W - 1, H - 1], 12, fill=(16, 42, 28, 255), outline=(47, 125, 80, 255), width=2)
        d.rounded_rectangle([6, 6, W - 7, H - 7], 9, fill=(12, 32, 21, 255))
        ink, sub = GOLD if n <= 5 else DIM, (95, 167, 124, 255)
    d.text((18, 14), "PAD", font=font(False, 16), fill=sub)
    d.text((18, 30), str(n), font=font(True, 46), fill=ink)
    d.text((W - 16, H - 16), "A%02d" % n, font=font(False, 15), fill=sub, anchor="rb")
    return img


def orb_strip():
    """Frame = size * 12 + phase. Size 0..5 = how many samples it has eaten."""
    S = ORB * 2   # drawn at 2x, smoothed down
    strip = Image.new("RGBA", (ORB, ORB * SIZES * PHASES), (0, 0, 0, 0))
    rnd = random.Random(7)
    parts = []
    for _ in range(560):
        p = rnd.random()
        parts.append((rnd.random() * 2 * math.pi, 0.82 + rnd.random() * 0.36, rnd.random(),
                      GOLD if p < 0.12 else (MONEY if p < 0.56 else HOT), 1 if rnd.random() < 0.5 else -1))
    for size in range(SIZES):
        R = S * (0.15 + size * 0.052)
        live = 140 + size * 84
        dot = 1 + size * 0.18
        for ph in range(PHASES):
            fr = Image.new("RGBA", (S, S), (0, 0, 0, 0))
            glow = Image.new("RGBA", (S, S), (0, 0, 0, 0))
            gd = ImageDraw.Draw(glow)
            gr = R * 1.15
            gd.ellipse([S / 2 - gr, S / 2 - gr, S / 2 + gr, S / 2 + gr], fill=(61, 220, 132, 40 + size * 18))
            fr.alpha_composite(glow.filter(ImageFilter.GaussianBlur(S * 0.06)))
            d = ImageDraw.Draw(fr)
            spin = (ph / PHASES) * (2 * math.pi / 8)   # 1/8 turn over 8 frames: loops without a jump
            for q in range(live):
                a, rr, z, c, sgn = parts[q]
                ang = a + sgn * spin * (1 + z)
                rad = R * rr
                x, y = S / 2 + math.cos(ang) * rad, S / 2 + math.sin(ang) * rad
                s = (1 + z * 2.2) * dot * 2
                d.ellipse([x - s, y - s, x + s, y + s], fill=c[:3] + (int(255 * (0.45 + 0.55 * z)),))
            core = R * 0.5
            d.ellipse([S / 2 - core, S / 2 - core, S / 2 + core, S / 2 + core], fill=DARK, outline=MONEY, width=4)
            f = font(True, max(20, int(core * 0.55)))
            d.text((S / 2, S / 2), "%d/5" % size, font=f, fill=INK, anchor="mm")
            for k in range(5):   # fill pips across the top
                px = S / 2 - 112 + k * 48
                if k < size:
                    d.ellipse([px - 4, 10, px + 32, 46], fill=(61, 220, 132, 90))
                    d.ellipse([px + 2, 16, px + 26, 40], fill=HOT)
                else:
                    d.ellipse([px + 2, 16, px + 26, 40], outline=MONEY, width=4)
            strip.paste(fr.resize((ORB, ORB), Image.LANCZOS), (0, (size * PHASES + ph) * ORB))
    return strip


def segment_image(text, lit, w, h=44):
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    if lit:
        d.rounded_rectangle([0, 0, w - 1, h - 1], 8, fill=HOT, outline=(190, 255, 215, 255), width=2)
        ink = DARK
    else:
        d.rounded_rectangle([0, 0, w - 1, h - 1], 8, fill=(12, 32, 21, 255), outline=(47, 125, 80, 255), width=2)
        ink = DIM
    size = 20
    while size > 11 and d.textlength(text, font=font(True, size)) > w - 8:
        size -= 1
    d.text((w / 2, h / 2), text, font=font(True, size), fill=ink, anchor="mm")
    return img


def button_image(top, big, lit, W=266, H=95):
    img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    fill, ink, edge = ((GOLD, DARK, (255, 230, 120, 255)) if lit else ((27, 92, 54, 255), GOLD, MONEY))
    d.rounded_rectangle([0, 0, W - 1, H - 1], 14, fill=fill, outline=edge, width=3)
    d.line([14, 6, W - 14, 6], fill=(255, 255, 255, 60), width=2)
    d.text((W / 2, 26), top, font=font(False, 18), fill=ink, anchor="mm")
    size = 40
    while d.textlength(big, font=font(True, size)) > W - 24:
        size -= 1
    d.text((W / 2, 62), big, font=font(True, size), fill=ink, anchor="mm")
    return img


def bounds(acc, x, y, w, h):
    return {"version": 1, "acceptsHWFocus": acc, "showWhenDataModelInvalid": "Show", "whenVisible": "Always",
            "boundsType": "Absolute", "bounds": "%d %d %d %d" % (x, y, w, h)}


def image_entry(name, image, x, y, w, h, frames=None, param=None):
    if frames:
        data = {"version": 2, "imageType": "FilmStrip", "colour": "0", "image": image, "numFrames": frames, "handleName": "Data"}
    else:
        data = {"version": 2, "imageType": "Regular", "colour": "0", "image": image}
    remap = [{"key": "Data", "value": "Parameter %d" % param}] if param is not None else []
    return {"version": 2, "componentData": {"version": 1, "name": name, "type": "Image", "data": data},
            "handle remapping": {"version": 1, "map": remap}, "bounds": bounds("No", x, y, w, h)}


def slug(n):
    return "".join(c.lower() if c.isalnum() else "_" for c in n).strip("_")


def text_style(height, colour, just, case="Original", style="Regular"):
    return {"version": 1, "font": {"version": 1, "name": "Titillium Web", "style": style, "height": float(height)},
            "colour": colour, "justification": just, "case": case}


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sdk = sys.argv[1]
    params = os.path.join(PLUGIN, "build", "params.json")
    if not os.path.exists(params):
        sys.exit("make_skin: build the plugin first (build/params.json is missing)")
    out = os.path.join(PLUGIN, "skins")
    with tempfile.TemporaryDirectory() as tmp:
        gen = os.path.join(tmp, "Plugin Skins")
        subprocess.run([sys.executable, os.path.join(sdk, "tools", "gen_ui.py"), "--params", params,
                        "--ui", os.path.join(PLUGIN, "ui.json"), "--out", gen, "--kit-cache", tmp, "--quiet"], check=True)
        tui_path = os.path.join(gen, "TUI.json")
        tui = json.load(open(tui_path))
        page = tui["pageData"]
        locals_ = page["componentDefinitions"]["localComponentDefinitions"]
        toggle = next(lc["value"] for lc in locals_ if lc["key"] == "toggle")
        focus = next(c for c in toggle["componentsData"] if c["componentData"]["type"] == "Focus")
        button = next(c for c in toggle["componentsData"] if c["componentData"]["type"] == "Button")
        value_label = next(c for c in toggle["componentsData"] if c["componentData"]["name"] == "value")
        slider_def = next(lc["value"] for lc in locals_ if lc["key"] == "sliderWithFocus")
        plist = json.load(open(params))["params"]
        index = {p["name"]: p.get("index", i) for i, p in enumerate(plist)}
        tabs = [t["componentDefinition"]["componentsData"] for t in page["tabs"]]
        if len(tabs) != TABS:
            sys.exit("make_skin: expected %d tabs, found %d" % (TABS, len(tabs)))

        def label(name, kind, x, y, w, h, style, param=None):
            lab = copy.deepcopy(value_label)
            lab["componentData"]["name"] = name
            lab["componentData"]["data"] = {"version": 1, "textStyle": style, "type": kind, "handleName": "Data"}
            lab["handle remapping"] = {"version": 1, "map": ([{"key": "Data", "value": "Parameter %d" % param}] if param is not None else [])}
            lab["bounds"] = bounds("No", x, y, w, h)
            return lab

        # --- art ---
        feed_page().save(os.path.join(gen, "feed_bg.png"))
        console_page().save(os.path.join(gen, "console_bg.png"))
        sounds_page().save(os.path.join(gen, "sounds_bg.png"))
        orb_strip().save(os.path.join(gen, "orb.png"))
        feed = [image_entry("console", "feed_bg.png", 0, 0, W0, H0),
                image_entry("orb", "orb.png", ORB_POS[0], ORB_POS[1], ORB, ORB, SIZES * PHASES, index["Orb"]),
                label("status", "Value", *STATUS, text_style(30, "ffe2c044", "horizontallyCentred verticallyCentred", style="SemiBold"), index["Status"])]
        tabs[0][0:0] = feed
        for ti, t in enumerate(tabs[1:], 1):
            t[0:0] = [image_entry("console", "sounds_bg.png" if ti == 3 else "console_bg.png", 0, 0, W0, H0)]
        # PADS page: which pad / note just came in (helps match the MPC's pad notes to the Note Map)
        tabs[1].append(label("lastnote", "Value", 40, 12, 1200, 30,
                             text_style(20, "ff5fd08f", "left verticallyCentred"), index["Last Note"]))
        # WARP page: the status line, so LEARN's prompts and confirmations show where the button is
        tabs[4].append(label("status", "Value", 40, 12, 1200, 30,
                             text_style(20, "ffe2c044", "left verticallyCentred"), index["Status"]))

        # --- the sample picker: name, big pick, "3 / 12"; a value-only knob on top takes turns and drags ---
        actions = [a for a in slider_def["actions"] if a.get("handler") != "Show Overlay"]
        w = SLOT_W + 320
        f = copy.deepcopy(focus)
        f["componentData"]["data"] = {"version": 1, "backgroundColour": "0d3ddc84", "outlineColour": "ff3ddc84",
                                      "backgroundInset": 8.0, "outlineThickness": 3.0}
        f["bounds"]["bounds"] = "0 0 %d %d" % (w, SLOT_H)
        pick = copy.deepcopy(value_label)
        pick["componentData"]["name"] = "pick"
        pick["componentData"]["type"] = "Knob"
        pick["componentData"]["data"] = {"version": 4, "knobType": "ValueSlider",
                                         "textStyle": text_style(26, "00000000", "left verticallyCentred"),
                                         "dragOrientation": "Horizontal", "handleName": "Data"}
        pick["handle remapping"] = {"version": 1, "map": []}
        pick["bounds"] = bounds("No", 20, 42, w - 40, 54)
        comp = copy.deepcopy(slider_def)
        comp["actions"] = copy.deepcopy(actions)
        lname = label("name", "Name", 20, 12, w - 160, 30, text_style(19, "ff85bb65", "left verticallyCentred", "Upper Case", "SemiBold"))
        lpos = label("pos", "Value", w - 150, 12, 130, 30, text_style(18, "ff9fcfae", "right verticallyCentred"))
        lpos["componentData"]["data"]["handleName"] = "Pos"
        lval = label("value", "Value", 20, 42, w - 40, 54, text_style(32, "ff3ddc84", "left verticallyCentred", style="SemiBold"))
        comp["componentsData"] = [f, lname, lpos, lval, pick]
        locals_.append({"key": "picker", "value": comp})
        for ti, pname, posname in PICKERS:
            n_pick = 0
            for inst in tabs[ti]:
                if inst["componentData"]["type"] == "sliderWithFocus" and inst["componentData"]["name"] == pname:
                    inst["componentData"]["type"] = "picker"
                    x, y, _, h = map(int, inst["bounds"]["bounds"].split())
                    inst["bounds"]["bounds"] = "%d %d %d %d" % (x, y, w, h)
                    inst["handle remapping"]["map"].append({"key": "Pos", "value": "Parameter %d" % index[posname]})
                    n_pick += 1
            if n_pick != 1:
                sys.exit("make_skin: %s picker not found" % pname)
        if not any(c["componentData"]["type"] == "sliderWithFocus" for t in tabs for c in t):
            locals_[:] = [lc for lc in locals_ if lc["key"] != "sliderWithFocus"]

        # --- big buttons (captions baked into the images: a label over a Button swallows taps) ---
        swapped = 0
        for inst in [c for t in tabs for c in t]:
            name = inst["componentData"]["name"]
            if inst["componentData"]["type"] != "toggle" or (name not in BUTTONS and name not in PADS):
                continue
            key = "bigButton_" + slug(name)
            on_png, off_png = "btn_%s_on.png" % slug(name), "btn_%s_off.png" % slug(name)
            if name in PADS:
                pad_image(int(name.split()[1]), True).save(os.path.join(gen, on_png))
                pad_image(int(name.split()[1]), False).save(os.path.join(gen, off_png))
            else:
                top, big = BUTTONS[name]
                button_image(top, big, True).save(os.path.join(gen, on_png))
                button_image(top, big, False).save(os.path.join(gen, off_png))
            b = copy.deepcopy(button)
            b["componentData"]["name"] = "button"
            b["componentData"]["data"]["onImage"] = on_png
            b["componentData"]["data"]["offImage"] = off_png
            b["componentData"]["data"]["buttonId"] = 1
            b["componentData"]["data"]["numButtonsInGroup"] = 1
            b["bounds"]["bounds"] = "6 6 266 95"
            c2 = copy.deepcopy(toggle)
            c2["componentsData"] = [copy.deepcopy(focus), b]
            locals_.append({"key": key, "value": c2})
            inst["componentData"]["type"] = key
            swapped += 1
        # labelled segmented switches (built from the kit's radio component: focus + name + one button per option)
        radio = next(lc["value"] for lc in locals_ if lc["key"] in ("radio3", "radio2"))
        seg_btn = next(c for c in radio["componentsData"] if c["componentData"]["type"] == "Button")
        name_lab = next(c for c in radio["componentsData"] if c["componentData"]["name"] == "name")
        segs_done = 0
        for inst in [c for t in tabs for c in t]:
            name = inst["componentData"]["name"]
            if name not in SEGMENTS:
                continue
            opts = SEGMENTS[name]
            n, gap = len(opts), 4
            sw = (248 - gap * (n - 1)) // n
            key = "segs_" + slug(name)
            comp = copy.deepcopy(radio)
            parts = [copy.deepcopy(c) for c in radio["componentsData"] if c["componentData"]["type"] == "Focus"]
            parts.append(copy.deepcopy(name_lab))
            for i, text in enumerate(opts):
                on_png, off_png = "seg_%s_%d_on.png" % (slug(name), i), "seg_%s_%d_off.png" % (slug(name), i)
                segment_image(text, True, sw).save(os.path.join(gen, on_png))
                segment_image(text, False, sw).save(os.path.join(gen, off_png))
                b = copy.deepcopy(seg_btn)
                b["componentData"]["name"] = "seg %d" % i
                b["componentData"]["data"].update({"onImage": on_png, "offImage": off_png, "buttonId": i, "numButtonsInGroup": n})
                b["bounds"]["bounds"] = "%d 52 %d 44" % (15 + i * (sw + gap), sw)
                parts.append(b)
            comp["componentsData"] = parts
            locals_.append({"key": key, "value": comp})
            inst["componentData"]["type"] = key
            segs_done += 1
        if segs_done != len(SEGMENTS):
            sys.exit("make_skin: expected %d segmented switches, found %d" % (len(SEGMENTS), segs_done))

        if swapped != len(BUTTONS) + len(PADS):
            sys.exit("make_skin: expected %d buttons, found %d" % (len(BUTTONS) + len(PADS), swapped))
        # FEED page: the Q-Link highlight is a thin strip at the top of each column, not a box over the art
        for ti in (0, 1, 3, 4):   # FEED, PADS, SOUNDS, WARP
            page["tabs"][ti]["qlinkBoundsData"] = ["%d 0 248 10" % x for x in (38, 358, 678, 998)]
        json.dump(tui, open(tui_path, "w"), indent=1)

        # --- Q-Links: never on a button; Program mode plays the warp and filter ---
        ql_path = os.path.join(gen, "Q-Links.json")
        ql = json.load(open(ql_path))
        no = {index[n] for n in list(BUTTONS) + PADS}
        for m in ql["Screen Mode Q-Links"]["map"]:
            for k, v in m["Q-Links"].items():
                if v in no:
                    m["Q-Links"][k] = -1
        program = ["Amount", "Chop", "Reverse", "Stutter", "Pitch", "Ring", "Ring Hz", "Crush",
                   "Drive", "Loop Vol", "Cutoff", "Reso", "Attack", "Decay", "Sustain", "Release"]
        ql["Program Mode Q-Links"] = {"Q-Link %d" % (i + 1): index[program[i]] for i in range(16)}
        json.dump(ql, open(ql_path, "w"), indent=4)
        if os.path.isdir(out):
            shutil.rmtree(out)
        shutil.copytree(gen, out)
    print("make_skin: wrote %s (%d pages, feed circle %d frames, %d buttons and pads)" % (out, TABS, SIZES * PHASES, swapped))


if __name__ == "__main__":
    main()
