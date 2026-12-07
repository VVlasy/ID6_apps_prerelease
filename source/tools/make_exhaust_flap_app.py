"""Generate the standalone Exhaust Flap app: manifest, RHMI page and tile images.

Layout is the 8:3 logical layout (1280 x 480 / 1440 x 540) that MHD+ Suite's flap page uses.
Connector 121 and weight 212 are unused by the other apps. Image ids match the plugin: Open 56200/1,
Auto 56202/3, Closed 56204/5 (even resting, odd selected), 56014 transparent button face.
RHMI property 22 (bookmarkable) is set on the entry and on the tiles so the iDrive favourite buttons
can store them; upstream apps only set 23 (speakable). Whether the HMI fires a stored tile is tested on the car.

--layout glyph (default): an exhaust-pipe glyph with the flap plate drawn in the state's colour and a small state word
(image 56310 closed, 56311 open, 56312 auto, 56313 unknown), ten plate-angle frames 56320-56329 the plugin cycles while a
request runs, and two native text buttons: Open / Close (action 26) and Auto (action 25), drawn by the HMI in its own style.
--layout tiles2: Open/Closed toggle tile + Auto tile (images 56210-56214). --layout tiles3: Open / Auto / Closed tiles
(56200-56205), as on MHD+ Suite's page.
"""
import argparse
import os
from io import BytesIO
from pathlib import Path
from xml.etree import ElementTree as ET
from zipfile import ZIP_DEFLATED, ZipFile

from PIL import Image, ImageDraw, ImageFont

NAME, TITLE, WEIGHT, CONNECTOR = "ExhaustFlap", "Exhaust Flap", 212, 121
W, H = 320, 168
TILES = {56200: ("OPEN", False), 56201: ("OPEN", True), 56202: ("AUTO", False), 56203: ("AUTO", True),
         56204: ("CLOSED", False), 56205: ("CLOSED", True)}


def png_bytes(image, full=False, on_black=False, clear_left=0):
    """RGBA PNG with at most 256 distinct colours: the same format upstream ships, about half the bytes.
    full=True keeps every colour (photographic images band otherwise). on_black=True: blended onto the page's black and
    dithered to 256 colours, for pictures whose transparency is a fade (an arrival frame's soft edge would show steps in
    a 256-colour RGBA palette); still stored as RGBA, opaque: v0723/v0724 stored these as RGB, a format no working
    package had used, and lost every image."""
    if on_black:
        flat = Image.new("RGB", image.size, (0, 0, 0)); flat.paste(image.convert("RGBA"), (0, 0), image.convert("RGBA"))
        flat = flat.quantize(colors=FRAME_COLORS, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG).convert("RGBA")
        if clear_left:   # nothing over what the page shows there (an arrival frame must not cover the buttons' right end)
            flat.paste((0, 0, 0, 0), (0, 0, clear_left, flat.height))
        buffer = BytesIO(); flat.save(buffer, format="PNG", optimize=True)
        return buffer.getvalue()
    image = image.convert("RGBA")
    if not full and image.width * image.height > 1:
        image = image.quantize(colors=256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE).convert("RGBA")
    buffer = BytesIO()
    image.save(buffer, format="PNG", optimize=True)
    return buffer.getvalue()


def tile(text, active, font):
    img = Image.new("RGBA", (W, H))
    draw = ImageDraw.Draw(img)
    top, bottom = ((242, 8, 49), (155, 4, 37)) if active else ((44, 46, 55), (29, 30, 37))
    for y in range(H):
        rgb = tuple(round(a + (b - a) * y / (H - 1)) for a, b in zip(top, bottom))
        draw.line((0, y, W - 1, y), fill=(*rgb, 255))
    mask = Image.new("L", img.size)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, W - 1, H - 1), radius=12, fill=255)
    img.putalpha(mask)
    draw.rounded_rectangle((0, 0, W - 1, H - 1), radius=12, outline="#ff4361" if active else "#4b4d56", width=2)
    draw.text((W // 2, 76), text, font=font, anchor="mm", fill="#f7eff0")
    draw.rounded_rectangle((W // 2 - 54, 136, W // 2 + 54, 141), radius=3, fill="#fff2f4" if active else "#e10a35")
    return img


TW, TH = 560, 220
TOGGLE = {56210: None, 56211: "open", 56212: "closed"}
AUTO = {56213: False, 56214: True}
RED, RED_DARK, GREY, GREY_DARK = (242, 8, 49), (155, 4, 37), (44, 46, 55), (29, 30, 37)


def gradient(draw, box, top, bottom, radius):
    x0, y0, x1, y1 = box
    for y in range(y0, y1 + 1):
        t = (y - y0) / max(1, y1 - y0)
        rgb = tuple(round(a + (b - a) * t) for a, b in zip(top, bottom))
        draw.line((x0, y, x1, y), fill=(*rgb, 255))


def rounded(img, radius):
    mask = Image.new("L", img.size)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, img.width - 1, img.height - 1), radius=radius, fill=255)
    img.putalpha(mask)


def toggle_tile(state, font, small):
    """One tile, two halves: OPEN | CLOSED. The half that is held glows red; in Auto both are dark."""
    img = Image.new("RGBA", (TW, TH))
    draw = ImageDraw.Draw(img)
    gradient(draw, (0, 0, TW - 1, TH - 1), GREY, GREY_DARK, 14)
    rounded(img, 14)
    draw = ImageDraw.Draw(img)
    halves = {"open": (18, 18, TW // 2 - 6, TH - 58), "closed": (TW // 2 + 6, 18, TW - 18, TH - 58)}
    for name, box in halves.items():
        active = state == name
        half = Image.new("RGBA", (box[2] - box[0] + 1, box[3] - box[1] + 1))
        hd = ImageDraw.Draw(half)
        gradient(hd, (0, 0, half.width - 1, half.height - 1), RED if active else (58, 60, 70), RED_DARK if active else (38, 40, 48), 10)
        rounded(half, 10)
        img.alpha_composite(half, (box[0], box[1]))
        draw = ImageDraw.Draw(img)
        draw.rounded_rectangle(box, radius=10, outline="#ff4361" if active else "#5a5d68", width=2)
        cx, cy = (box[0] + box[2]) // 2, (box[1] + box[3]) // 2
        draw.text((cx, cy), name.upper(), font=font, anchor="mm", fill="#f7eff0" if active else "#b9bcc6")
    draw.rounded_rectangle((0, 0, TW - 1, TH - 1), radius=14, outline="#ff4361" if state else "#4b4d56", width=2)
    caption = "press: switch to closed" if state == "open" else "press: switch to open" if state == "closed" else "auto - press to open"
    draw.text((TW // 2, TH - 28), caption, font=small, anchor="mm", fill="#d9d4d6" if state else "#9a9ca6")
    return img


def auto_tile(active, font, small):
    img = Image.new("RGBA", (TW, TH))
    draw = ImageDraw.Draw(img)
    gradient(draw, (0, 0, TW - 1, TH - 1), RED if active else GREY, RED_DARK if active else GREY_DARK, 14)
    rounded(img, 14)
    draw = ImageDraw.Draw(img)
    draw.rounded_rectangle((0, 0, TW - 1, TH - 1), radius=14, outline="#ff4361" if active else "#4b4d56", width=2)
    draw.text((TW // 2, TH // 2 - 14), "AUTO", font=font, anchor="mm", fill="#f7eff0")
    draw.text((TW // 2, TH - 28), "the DME decides" if active else "press: hand the flap back", font=small, anchor="mm",
              fill="#fff2f4" if active else "#9a9ca6")
    return img


GW, GH = 1020, 180          # the glyph image: pipe at the left, state word to its right
ORANGE, BLUE, WHITE, DIM = (255, 138, 42), (74, 168, 232), (216, 216, 216), (122, 122, 128)
STATES = {56310: ("closed", "CLOSED", BLUE, 0), 56311: ("open", "OPEN", ORANGE, 90),
          56312: ("auto", "AUTO", WHITE, 50), 56313: ("unknown", "", DIM, 50)}


def glyph(bar, arcs, brightness, word, word_rgb, caption, font, small):
    """Twin tailpipes seen from behind (the exhaust-valve button pictogram), white line art the way iDrive 6 draws its
    icons. bar 0..1: the shut valve plates inside the openings (closed); arcs 0..1: three sound arcs fading in one by one
    (open); brightness 0..1: grey to white (Auto rests dim). No colour in the icon; the state word carries a quiet tint."""
    scale = 4
    W2, H2 = 300 * scale, 200 * scale
    layer = Image.new("RGBA", (W2, H2))
    draw = ImageDraw.Draw(layer)
    g = int(110 + 125 * brightness)
    line = (g, g, g + 4, 255)
    w = 7 * scale
    tips = ((98 * scale, 112 * scale), (190 * scale, 112 * scale))
    R, r = 40 * scale, 27 * scale
    hx, hy = tips[1]
    draw.line(((40 * scale, 150 * scale), (58 * scale, 62 * scale)), fill=line, width=w)
    draw.line(((58 * scale, 62 * scale), (hx, 62 * scale)), fill=line, width=w)
    draw.arc((hx - 50 * scale, hy - 50 * scale, hx + 50 * scale, hy + 50 * scale), start=-90, end=60, fill=line, width=w)
    for cx, cy in tips:
        draw.ellipse((cx - R, cy - R, cx + R, cy + R), fill=(8, 8, 10, 255), outline=line, width=w)
        ox, oy = 3 * scale, 3 * scale
        draw.ellipse((cx - r + ox, cy - r + oy, cx + r + ox, cy + r + oy), fill=(8, 8, 10, 255), outline=line, width=5 * scale)
        if bar > 0:   # the valve plate, shut: a bar across the opening
            a = int(255 * bar)
            draw.line(((cx - r * 0.78 + ox, cy + oy), (cx + r * 0.78 + ox, cy + oy)), fill=(g, g, g + 4, a), width=6 * scale)
    for k in range(3):
        alpha = max(0.0, min(1.0, (arcs - k / 3.0) * 3.0))
        if alpha <= 0: continue
        ax, ay = tips[0]
        rad = (58 + k * 18) * scale
        draw.arc((ax - rad, ay - rad, ax + rad, ay + rad), start=152, end=208, fill=(g, g, g + 4, int(255 * alpha)), width=w)
    layer = layer.rotate(10, resample=Image.BICUBIC, expand=False)
    img = Image.new("RGBA", (GW * scale, GH * scale))
    img.alpha_composite(layer, (40 * scale, -14 * scale))
    img = img.resize((GW, GH), Image.LANCZOS)
    draw = ImageDraw.Draw(img)
    if word:
        draw.text((330, 66), word, font=font, anchor="lm", fill=(*word_rgb, 255))
    if caption:
        draw.text((332, 118), caption, font=small, anchor="lm", fill=(140, 140, 146, 255))
    return img


def position(node, x, y, w, h, artwork=False):
    props = ET.SubElement(node, "properties")
    for prop, value in ((20, x), (21, y), (9, w), (10, h)):
        ET.SubElement(props, "property", id=str(prop), value=str(value))
    if artwork:
        ET.SubElement(props, "property", id="2", value="false")
        ET.SubElement(props, "property", id="3", value="true")



# ---------------------------------------------------------------- the iDrive 6 mode-page composition (eDRIVE mode page)
# Left: a coloured title, two grey description lines, the buttons. Right: the car arriving with a dolly zoom and fade
# (12 frames at 80 ms, as the real page does it), then an accent bar under it in the state's colour (6 frames).
TITLE_BLUE = (86, 146, 222)         # the mode page's title colour, sampled from a recording
CAR_W, CAR_H = 650, 400             # the car image area (layout units)
ACCENT_OPEN, ACCENT_CLOSED = (222, 70, 44), (40, 112, 204)
IDRIVE_DESC = {
    "open":    ("Exhaust flap held open.", "Full sound at every load."),
    "closed":  ("Exhaust flap held closed.", "Quiet until 4000 rpm, then handed back."),
    "auto":    ("Engine control decides.", "The flap follows load and drive mode."),
    "unknown": ("Reading the flap state.", ""),
}


def placeholder_car(scale=4):
    """A rear three-quarter coupe silhouette in dark greys. A stand-in until the head unit's own render is supplied."""
    w, h = 560 * scale, 300 * scale
    img = Image.new("RGBA", (w, h))
    d = ImageDraw.Draw(img)
    s = scale
    body = [(40*s, 215*s), (60*s, 150*s), (110*s, 120*s), (190*s, 78*s), (300*s, 60*s), (400*s, 66*s), (470*s, 92*s),
            (520*s, 140*s), (535*s, 180*s), (530*s, 225*s), (500*s, 240*s), (120*s, 250*s), (60*s, 240*s)]
    d.polygon(body, fill=(44, 46, 52, 255))
    glass = [(130*s, 125*s), (200*s, 86*s), (300*s, 70*s), (395*s, 76*s), (450*s, 100*s), (440*s, 118*s), (300*s, 108*s), (170*s, 132*s)]
    d.polygon(glass, fill=(20, 22, 26, 255))
    d.line([(60*s, 150*s), (110*s, 120*s), (190*s, 78*s), (300*s, 60*s), (400*s, 66*s), (470*s, 92*s)], fill=(120, 122, 130, 255), width=3*s)
    d.line([(60*s, 200*s), (380*s, 196*s), (520*s, 188*s)], fill=(70, 72, 80, 255), width=2*s)           # character line
    for cx, cy, rx, ry in ((150*s, 240*s, 52*s, 50*s), (455*s, 232*s, 44*s, 42*s)):
        d.ellipse((cx-rx, cy-ry, cx+rx, cy+ry), fill=(16, 16, 18, 255))
        d.ellipse((cx-rx*0.62, cy-ry*0.62, cx+rx*0.62, cy+ry*0.62), fill=(90, 92, 98, 255))
        d.ellipse((cx-rx*0.2, cy-ry*0.2, cx+rx*0.2, cy+ry*0.2), fill=(40, 40, 44, 255))
    d.rectangle((62*s, 186*s, 150*s, 198*s), fill=(190, 30, 36, 255))                                    # rear lights
    d.rectangle((405*s, 184*s, 470*s, 194*s), fill=(190, 30, 36, 255))
    for cx in (84*s, 112*s, 150*s, 178*s):                                                              # quad tips
        d.ellipse((cx-9*s, 236*s-9*s, cx+9*s, 236*s+9*s), fill=(28, 28, 30, 255), outline=(150, 152, 158, 255), width=2*s)
    d.text((300*s, 275*s), "placeholder render", fill=(70, 70, 76, 255), anchor="mm")
    return img.resize((560, 300), Image.LANCZOS)


def load_car(path):
    if path is None:
        return placeholder_car()
    car = Image.open(path).convert("RGBA")
    car = car.crop(car.getbbox())
    k = min(560 / car.width, 300 / car.height)
    return car.resize((max(1, int(car.width * k)), max(1, int(car.height * k))), Image.LANCZOS)


def car_frame(car, t=1.0, alpha=1.0, accent=None, accent_alpha=1.0, dim=False):
    """The car image area. t 0..1: dolly zoom from small and far (top right) to its place; accent: bar colour or None."""
    img = Image.new("RGBA", (CAR_W, CAR_H))
    scale = 0.55 + 0.45 * t
    cw, ch = max(1, int(car.width * scale)), max(1, int(car.height * scale))
    final_x, final_y = CAR_W - car.width - 30, 40
    far_x, far_y = CAR_W - int(car.width * 0.55) - 10, 20
    x = int(far_x + (final_x - far_x) * t); y = int(far_y + (final_y - far_y) * t)
    layer = car.resize((cw, ch), Image.LANCZOS)
    if dim or alpha < 1.0:
        a = layer.split()[3].point(lambda v: int(v * (0.45 if dim else alpha)))
        layer.putalpha(a)
    img.alpha_composite(layer, (x, y))
    if accent and accent_alpha > 0:
        bx, by = final_x + 10, final_y + car.height - 6     # under the near side of the car
        bar = Image.new("RGBA", (CAR_W, CAR_H))
        bd = ImageDraw.Draw(bar)
        bd.polygon([(bx, by + 14), (bx + 150, by + 14), (bx + 165, by), (bx + 15, by)], fill=(*accent, int(255 * accent_alpha)))
        bd.line([(bx + 15, by), (bx + 165, by)], fill=(255, 255, 255, int(120 * accent_alpha)), width=2)
        img.alpha_composite(bar)
    return img


def title_image(text, rgb, font, size=(460, 64)):
    img = Image.new("RGBA", size)
    ImageDraw.Draw(img).text((4, size[1] // 2), text, font=font, anchor="lm", fill=(*rgb, 255))
    return img


def build_idrive(args):
    manifest = ET.parse(args.manifests / "MhdMaps.manifest").getroot()
    manifest.find("name").text = NAME
    manifest.find("file").text = "{pluginDir}/" + NAME
    manifest.find("config/dependencies/pluginAppConnector/id").text = str(CONNECTOR)
    params = manifest.find("config/parameters")
    params.find("DescFile").text = "{pluginDir}/%s.xml" % NAME
    params.find("ImageDBFile").text = "{pluginDir}/%s_ALL_Images.zip" % NAME
    ET.indent(manifest, space="  ")
    ET.ElementTree(manifest).write(args.manifests / f"{NAME}.manifest", encoding="utf-8", xml_declaration=True)

    doc = ET.Element("pluginApps")
    app = ET.SubElement(doc, "pluginApp", applicationType="VehicleInformation", applicationWeight=str(WEIGHT), text=TITLE)
    entry = ET.SubElement(app, "entryButton", id="1", action="10")
    entry_props = ET.SubElement(entry, "properties")
    ET.SubElement(entry_props, "property", id="22", value="true")
    ET.SubElement(entry_props, "property", id="23", value="2")
    actions = ET.SubElement(app, "actions")
    ET.SubElement(actions, "hmiAction", id="10", target="100")
    for action in (25, 26):
        ET.SubElement(actions, "raAction", id=str(action))
    models = ET.SubElement(app, "models")
    for model in (51, 52, 53, 54):
        ET.SubElement(models, "raDataModel", id=str(model), modelType="Richtext")
    for model, image in ((65, 56014), (66, 56343), (67, 56350)):
        ET.SubElement(models, "imageIdModel", id=str(model), imageId=str(image))
    states = ET.SubElement(app, "hmiStates")
    page = ET.SubElement(states, "hmiState", id="100", text=TITLE)
    group = ET.SubElement(page, "components")
    position(ET.SubElement(group, "image", id="230", model="66"), 130, 56, 460, 64, artwork=True)       # the state title
    position(ET.SubElement(group, "label", id="322", model="53"), 130, 128, 470, 36)                      # description
    position(ET.SubElement(group, "label", id="323", model="54"), 130, 164, 470, 36)
    for index, (y, action, text) in enumerate(((236, 26, "Open"), (296, 25, "Auto"))):
        button = ET.SubElement(group, "button", id=str(215 + index), action=str(action), text=text)
        if index == 0: button.set("model", "52")
        position(button, 130, y, 440, 52)
        ET.SubElement(button.find("properties"), "property", id="22", value="true")
    position(ET.SubElement(group, "label", id="321", model="51"), 130, 400, 1000, 40)                     # the worker's answer
    position(ET.SubElement(group, "image", id="231", model="67"), 600, 20, CAR_W, CAR_H, artwork=True)    # the car
    ET.indent(doc, space="  ")
    ET.ElementTree(doc).write(args.manifests / f"{NAME}.xml", encoding="utf-8", xml_declaration=True)

    try:
        title_font = ImageFont.truetype(args.font.replace("-Bold", ""), 46)
    except OSError:
        title_font = ImageFont.load_default(size=46)
    car = load_car(args.car)
    images = {56014: Image.new("RGBA", (1, 1)), 56350: Image.new("RGBA", (CAR_W, CAR_H))}
    images[56340] = title_image("Open", TITLE_BLUE, title_font)
    images[56341] = title_image("Closed", TITLE_BLUE, title_font)
    images[56342] = title_image("Auto", TITLE_BLUE, title_font)
    images[56343] = title_image("", TITLE_BLUE, title_font)
    n = max(2, min(48, args.arrival_frames))
    for i in range(n):                                   # 56400.. the arrival: dolly zoom with fade, eased
        t = i / (n - 1.0)
        e = t * t * (3 - 2 * t)
        images[56400 + i] = car_frame(car, t=e, alpha=min(1.0, 0.15 + e * 1.1))
    images[56370] = car_frame(car)                       # auto: the car alone
    images[56371] = car_frame(car, accent=ACCENT_OPEN)
    images[56372] = car_frame(car, accent=ACCENT_CLOSED)
    images[56373] = car_frame(car, dim=True)             # unknown
    for i in range(6):                                   # 56380..56385 open accent fades in; 56386..56391 closed
        a = (i + 1) / 6.0
        images[56380 + i] = car_frame(car, accent=ACCENT_OPEN, accent_alpha=a)
        images[56386 + i] = car_frame(car, accent=ACCENT_CLOSED, accent_alpha=a)
    with ZipFile(args.images, "w", ZIP_DEFLATED) as archive:
        for identifier, image in sorted(images.items()):
            buffer = BytesIO()
            if image.width > 64:
                image.convert("RGBA").quantize(colors=255, method=Image.Quantize.FASTOCTREE).save(buffer, format="PNG", optimize=True)
            else:
                image.save(buffer, format="PNG", optimize=True)
            archive.writestr(f"{identifier}.png", buffer.getvalue())
    print("wrote", args.manifests / f"{NAME}.manifest", args.manifests / f"{NAME}.xml", args.images, "(%d images)" % len(images))


# ---------------------------------------------------------------- rear layout: the car stands still, seen from behind
# The page as on the HMI's mode pages (title, two description lines, buttons on the left), the car on the right as one
# still image, and over its exhaust a transparent strip that carries the accent: the tailpipes glow warm when the flap
# is held open, take a cool blue rim when it is held closed, and stay plain metal in Auto. Ten fade frames per state
# (40 ms each, the accent fade of the eDRIVE page) and eight pulse frames for a slow breathing glow while open.
from PIL import ImageFilter

BW, BH = 600, 320                     # the placeholder car is drawn in these units
RW, RH = 660, 352                     # the car image on the page (layout units)
FRAME_CLEAR = 24                      # an arrival frame is empty this far in: the picture area starts 20 units left of
                                      # the buttons' right end, and an opaque frame there cut their focus bar
MARGIN = 90                           # room left of the car where an arriving car fades out before the text column; the
                                      # picture area is MARGIN + RW wide and the still car never reaches into it
FADE, PULSE = 10, 8                   # glow images per picture: fade steps (open, closed) and breathing steps; fewer
                                      # with --glow-steps / --breath-steps (animation.txt tells the plugin)
ARCHIVE_LIMIT = 1000000               # bytes. The head unit shows none of an app's images when its archive is larger
                                      # than 1 MiB. Measured on NBTevo_Y24073J with one build: 1,010,459 bytes shows
                                      # them, 1,095,810 (one unused picture added) shows none; 999,681 shows them.
FRAME_COLORS = 256                    # colours of an arrival frame (--frame-colors); fewer make the archive smaller
ARRIVE = 12                           # arrival frames per car, 58340 + 100 * n .. (kArrive in exhaust_flap.cpp)
BUTTON_INSET = 20                     # the focus box starts this far left of the text column
MAX_CARS, CAR_ACTION = 4, 31          # cars to pick from, and the action of the first (kMaxCars, kCarAction in exhaust_flap.cpp)
STYLES = ("Drive in", "Reverse in", "Swing in", "Fade in", "Off")   # arrival choices; frames +40 + 12 * style (kStyleAction 35..)
STYLE_ACTION, PICTURE_RADIO, STYLE_RADIO = 35, 80, 85
FRAME_MODEL, FRAME_COMPONENT = 70, 234     # --frames-dir: the arrival's frames, a raImageModel fed from files at run time
ACCENT_MODEL, ACCENT_COMPONENT = 72, 240   # picture n's accent: model 72 + n, image component 240 + n (kAccentModel)
REMEMBER_ACTION, REMEMBER_RADIO = 1300, 90               # the Remember list (Off, On; kRemember* in the plugin)
MAX_FRAMES = 48                                          # most frames an arrival from files may have (kMaxFrames)
# Image ids are one space for every plugin app on the unit (each app in this repo has its own range: BoostDeck 55000..,
# EngineCodes 56700.., LaunchDeck 57800.., WarmDeck 58100..58150). Until v0726 this page used 56014..56887: from the
# third picture on (56700..) it took EngineCodes' ids and lost all its images. Now: 58200 blank,
# 58210..58213 titles, picture n at 58300 + 100 n (four pictures end at 58687).
OPTION_BUTTON = 140                   # the OPTION menu's entries: components 140, 141, 142
# The lists: state, OPTION entry, raAction of the first choice, its combinedAction, the hmiAction back, radio model,
# first radiobutton id. Every id must be unique across the app, whatever the element (action, model, component, state):
# v0723..v0725 gave the lists' actions the ids of the page's models (65..69, 51..53) and of the OPTION buttons (41, 42),
# and lost every image. BoostDeck keeps them apart the same way (actions 2000+, models 5000+). check_ids() enforces it.
LISTS = ((111, "Picture", CAR_ACTION, 1100, 1200, PICTURE_RADIO, 400), (112, "Arrival", STYLE_ACTION, 1120, 1220, STYLE_RADIO, 420),
         (113, "Remember", REMEMBER_ACTION, 1140, 1240, REMEMBER_RADIO, 440))


def check_ids(root):
    """Refuse a description in which two elements share an id, of whatever kind."""
    seen = {}
    for el in root.iter():
        if el.tag == "property" or el.get("id") is None:
            continue
        if el.get("id") in seen:
            raise SystemExit("id %s is used by <%s> and <%s>" % (el.get("id"), seen[el.get("id")], el.tag))
        seen[el.get("id")] = el.tag


def edge_fade(img, left=MARGIN, right=0, clear=0):
    """An arrival frame's left margin fades out, so a car entering the picture area never shows a straight cut. The
    still car starts right of the margin, so it is never touched and nothing jumps when the arrival ends. The first
    `clear` columns stay empty (FRAME_CLEAR: the buttons reach that far into the picture area)."""
    w = img.width
    mask = Image.new("L", (w, 1), 255)
    for x in range(w):
        a = min(1.0, max(0.0, (x - clear) / float(left - clear))) * (min(1.0, (w - 1 - x) / float(right)) if right else 1.0)
        mask.putpixel((x, 0), int(255 * (a * a * (3 - 2 * a))))
    mask = mask.resize(img.size)
    out = img.copy(); out.putalpha(Image.composite(img.split()[3], Image.new("L", img.size, 0), mask))
    return out
TITLE_SIZE, TITLE_FONT = (520, 84), 62
TITLE_OPEN, TITLE_CLOSED, TITLE_AUTO = (240, 100, 44), TITLE_BLUE, (150, 153, 160)
OPEN_CORE, OPEN_EDGE, OPEN_BLOOM = (255, 214, 150), (236, 84, 24), (255, 96, 30)
CLOSED_RIM, CLOSED_BLOOM, CLOSED_CORE = (110, 170, 255), (50, 110, 240), (16, 30, 70)
CLOSE_HOT, CLOSE_WARM = (255, 150, 60), (200, 60, 16)   # a close-up's open pipe: the opening, the walls toward the rim
REAR_TIPS = ((138, 268, 16), (176, 268, 16), (424, 268, 16), (462, 268, 16))   # placeholder car: x, y, outer radius


def bez(p0, p1, p2, p3, n=20):
    return [tuple(((1 - t) ** 3) * a + 3 * ((1 - t) ** 2) * t * b + 3 * (1 - t) * t * t * c + (t ** 3) * d
                  for a, b, c, d in zip(p0, p1, p2, p3)) for t in (i / n for i in range(n + 1))]


def mirror(points):
    return [(BW - x, y) for x, y in reversed(points)]


def rear_car(paint, scale=4):
    """A rear view of a compact M coupe in the HMI's render style: dark scene, paint with a shoulder highlight, quad tips.
    A stand-in until the head unit's own render (or a press render) is supplied with --car."""
    S = scale
    W, H = BW * S, BH * S
    sc = lambda pts: [(x * S, y * S) for x, y in pts]
    img = Image.new("RGBA", (W, H))
    shadow = Image.new("RGBA", (W, H))
    ImageDraw.Draw(shadow).ellipse((22 * S, 292 * S, 578 * S, 320 * S), fill=(0, 0, 0, 230))
    img.alpha_composite(shadow.filter(ImageFilter.GaussianBlur(8 * S)))
    d = ImageDraw.Draw(img)
    for x0 in (52, 486):                                                     # tyres, under the body
        d.rounded_rectangle((x0 * S, 240 * S, (x0 + 62) * S, 312 * S), radius=8 * S, fill=(16, 16, 18, 255))
        for k in range(4):
            d.line(((x0 + 8) * S, (296 + k * 4) * S, (x0 + 54) * S, (296 + k * 4) * S), fill=(30, 30, 34, 255), width=S)
    left = (bez((300, 293), (200, 293), (110, 294), (78, 289)) + bez((78, 289), (52, 284), (44, 262), (42, 240)) +
            bez((42, 240), (38, 222), (26, 210), (28, 192)) + bez((28, 192), (30, 168), (56, 140), (100, 128)) +
            bez((100, 128), (140, 118), (220, 114), (300, 113)))
    body = sc(left + mirror(left)[1:])
    mask = Image.new("L", (W, H)); ImageDraw.Draw(mask).polygon(body, fill=255)
    grad = Image.new("RGBA", (W, H))
    gd = ImageDraw.Draw(grad)
    import math
    for y in range(0, H, 2):                                                 # paint: lit shoulders, darker bumper
        t = y / H
        k = 1.0 + 0.35 * math.exp(-((t - 0.43) / 0.05) ** 2) - 0.5 * max(0.0, t - 0.55)
        gd.rectangle((0, y, W, y + 1), fill=tuple(min(255, int(c * k)) for c in paint) + (255,))
    side = Image.new("L", (W, H)); sd = ImageDraw.Draw(side)
    for x in range(0, W, 2):                                                 # round flanks: darker toward the sides
        u = abs(x / W - 0.5) * 2
        sd.rectangle((x, 0, x + 1, H), fill=int(255 * (1 - 0.4 * u ** 3)))
    shade = Image.new("RGBA", (W, H), (0, 0, 0, 255)); shade.putalpha(side.point(lambda v: 255 - v))
    grad.alpha_composite(shade)
    img.paste(grad, (0, 0), mask)
    d = ImageDraw.Draw(img)
    d.line(sc(bez((34, 196), (60, 150), (120, 128), (200, 122)) ), fill=tuple(min(255, c + 70) for c in paint) + (255,), width=2 * S)
    d.line(sc(mirror(bez((34, 196), (60, 150), (120, 128), (200, 122)))), fill=tuple(min(255, c + 70) for c in paint) + (255,), width=2 * S)
    roof = (bez((300, 34), (238, 34), (204, 36), (192, 46)) + bez((192, 46), (172, 70), (140, 100), (118, 120)))
    cabin = sc(roof + mirror(roof)[1:])
    d.polygon(cabin, fill=tuple(int(c * 0.8) for c in paint) + (255,))
    glass = (bez((300, 44), (246, 44), (218, 46), (208, 54)) + bez((208, 54), (192, 72), (170, 94), (156, 110)))
    d.polygon(sc(glass + mirror(glass)[1:] + [(156, 110)]), fill=(14, 16, 20, 255))
    d.polygon(sc([(214, 56), (300, 56), (290, 70), (204, 70)]), fill=(30, 34, 42, 255))   # glass reflection
    d.line(sc(bez((176, 112), (240, 104), (360, 104), (424, 112))), fill=tuple(min(255, c + 40) for c in paint) + (255,), width=2 * S)
    d.line(sc(bez((150, 120), (220, 112), (380, 112), (450, 120))), fill=tuple(int(c * 0.55) for c in paint) + (255,), width=3 * S)
    for side in (1, -1):                                                     # L-shaped taillights
        lamp = [(40, 160), (60, 146), (156, 138), (166, 146), (164, 170), (66, 180), (44, 176)]
        pts = lamp if side == 1 else [(BW - x, y) for x, y in lamp]
        d.polygon(sc(pts), fill=(52, 6, 8, 255))
        for off in (0, 7):
            l = [(62 + off, 154 + off * 0.3), (150 - off, 147 + off * 0.3), (150 - off, 168 - off * 0.2)]
            l = l if side == 1 else [(BW - x, y) for x, y in l]
            d.line(sc(l), fill=(255, 52, 46, 255), width=3 * S, joint="curve")
    d.rounded_rectangle(sc([(246, 170), (354, 212)]), radius=4 * S, fill=tuple(int(c * 0.7) for c in paint) + (255,))
    d.rounded_rectangle(sc([(254, 175), (346, 207)]), radius=2 * S, fill=(30, 30, 34, 255), outline=(86, 86, 92, 255), width=S)
    d.line(sc(bez((60, 226), (200, 230), (400, 230), (540, 226))), fill=tuple(int(c * 0.6) for c in paint) + (255,), width=S)
    for x in (66, 512):
        d.rectangle(sc([(x, 238), (x + 22, 243)]), fill=(120, 14, 16, 255))
    d.polygon(sc([(104, 250), (496, 250), (508, 294), (92, 294)]), fill=(12, 12, 14, 255))   # diffuser
    for x in range(214, 396, 26):
        d.line(sc([(x, 252), (x - 2, 292)]), fill=(34, 34, 38, 255), width=2 * S)
    for cx, cy, r in REAR_TIPS:                                              # quad tailpipes: polished ring, dark bore
        d.ellipse(sc([(cx - r - 2, cy - r * 0.9 - 2), (cx + r + 2, cy + r * 0.9 + 2)]), fill=(6, 6, 8, 255))
        d.ellipse(sc([(cx - r, cy - r * 0.9), (cx + r, cy + r * 0.9)]), fill=(176, 178, 184, 255))
        d.ellipse(sc([(cx - r, cy - r * 0.9 + 3), (cx + r, cy + r * 0.9)]), fill=(120, 122, 128, 255))
        d.ellipse(sc([(cx - r * 0.76, cy - r * 0.68), (cx + r * 0.76, cy + r * 0.72)]), fill=(8, 8, 10, 255))
        d.arc(sc([(cx - r, cy - r * 0.9), (cx + r, cy + r * 0.9)]), start=200, end=330, fill=(230, 232, 236, 255), width=S)
    return img.resize((RW, RH), Image.LANCZOS)


def supplied_car(path, tips_text):
    """The picture fitted into the car area (bottom-aligned, centred, right of MARGIN), its tailpipes in page units, and
    a function that places an arrival frame rendered with the same camera exactly the same way. A frame may be wider
    than the picture by extra room on its left (as make_glb_car.py renders them): that room fills the margin."""
    src = Image.open(path).convert("RGBA")
    bbox = src.getbbox()
    car = src.crop(bbox)
    k = min(RW / car.width, RH / car.height)
    w, h = int(car.width * k), int(car.height * k)
    canvas = Image.new("RGBA", (MARGIN + RW, RH))
    ox, oy = MARGIN + (RW - w) // 2, RH - h
    canvas.alpha_composite(car.resize((w, h), Image.LANCZOS), (ox, oy))
    mr = int(round(MARGIN / k))                            # the margin in the frames' pixels
    def place(frame):
        frame = frame.convert("RGBA")
        ext = frame.width - src.width                      # extra room the renderer gave the frame on its left
        x0 = bbox[0] + ext - mr
        region = Image.new("RGBA", (car.width + mr, car.height))
        region.alpha_composite(frame.crop((max(0, x0), bbox[1], bbox[2] + ext, bbox[3])), (max(0, -x0), 0))
        out = Image.new("RGBA", (MARGIN + RW, RH))
        out.alpha_composite(region.resize((w + MARGIN, h), Image.LANCZOS), (ox - MARGIN, oy))
        return out
    tips = []
    for part in tips_text.split(";"):
        v = [float(t) for t in part.split(",")]
        rx = v[2]; ry = v[3] if len(v) > 3 else v[2] * 0.9
        tip = (ox + v[0] * w, oy + v[1] * h, rx * w, ry * w)
        if len(v) == 8:                      # a close-up: the pipe opening inside the rim, same units
            tip += (ox + v[4] * w, oy + v[5] * h, v[6] * w, v[7] * w)
        tips.append(tip)
    return canvas, tuple(tips), place


def overlay_box(tips, width=RW):
    """The glow's box around the tailpipes (page units), as small as the glow allows: every accent image has this size,
    and the head unit decodes all of them at start-up (v0723/v0724 grew them to the whole picture and broke the images).
    The margins cover the glow's reach: the bloom (2.0 x the tip radius sideways, the light on the ground 2.9 x below)
    plus three sigma of its blur (0.55 x radius); a close-up's glow reaches the rim (1 radius) plus its soft edge."""
    r = max(max(t[2], t[3]) for t in tips)
    side, up, down = (1.7, 1.7, 1.7) if len(tips[0]) == 8 else (3.8, 3.5, 4.8)   # from the tip's centre, in radii
    x0 = int(max(0, min(t[0] for t in tips) - side * r)); x1 = int(min(width, max(t[0] for t in tips) + side * r + 1))
    y0 = int(max(0, min(t[1] for t in tips) - up * r)); y1 = int(min(RH, max(t[1] for t in tips) + down * r + 1))
    return (x0, y0, x1, y1)


def accent(tips, box, kind, a, pulse=1.0, scale=4):
    """The transparent strip over the tailpipes. kind open/closed, a 0..1 the fade, pulse the breathing factor."""
    S = scale
    x0, y0, x1, y1 = box
    W, H = int((x1 - x0) * S), int((y1 - y0) * S)
    out = Image.new("RGBA", (W, H))
    if a <= 0:
        return out.resize((x1 - x0, y1 - y0))
    if len(tips[0]) == 8:
        return close_accent(tips, box, kind, a, pulse, scale)
    bloom = Image.new("RGBA", (W, H)); bd = ImageDraw.Draw(bloom)
    core = Image.new("RGBA", (W, H)); cd = ImageDraw.Draw(core)
    for tx, ty, rx, ry in tips:
        cx, cy = (tx - x0) * S, (ty - y0) * S
        X, Y = rx * S, ry * S                    # the tip's outline (half-width, half-height)
        ix, iy = X * 0.76, Y * 0.76              # its bore
        if kind == "open":
            g = a * pulse
            bd.ellipse((cx - X * 2.0, cy - Y * 1.7, cx + X * 2.0, cy + Y * 1.8), fill=(*OPEN_BLOOM, int(150 * g)))
            fy = min((y1 - y0) * S - Y * 0.5, cy + Y * 2.6)     # light on the ground under the tip
            bd.ellipse((cx - X * 1.8, fy - Y * 0.3, cx + X * 1.8, fy + Y * 0.3), fill=(*OPEN_BLOOM, int(110 * g)))
            steps = 14
            for i in range(steps, 0, -1):                                    # the bore: hot core, red-orange edge
                t = i / steps
                col = tuple(int(OPEN_CORE[c] * (1 - t) + OPEN_EDGE[c] * t) for c in range(3))
                cd.ellipse((cx - ix * t, cy - iy * t, cx + ix * t, cy + iy * t), fill=(*col, int(255 * g)))
        else:
            g = a
            bd.ellipse((cx - X * 1.7, cy - Y * 1.45, cx + X * 1.7, cy + Y * 1.5), fill=(*CLOSED_BLOOM, int(95 * g)))
            cd.ellipse((cx - ix, cy - iy, cx + ix, cy + iy), fill=(*CLOSED_CORE, int(220 * g)))
            cd.ellipse((cx - ix, cy - iy, cx + ix, cy + iy), outline=(*CLOSED_RIM, int(255 * g)), width=max(2, int(0.13 * X)))
    blur = max(4, int(0.55 * max(max(t[2], t[3]) for t in tips) * S))
    out.alpha_composite(bloom.filter(ImageFilter.GaussianBlur(blur)))
    out.alpha_composite(core)
    return out.resize((x1 - x0, y1 - y0), Image.LANCZOS)


def close_accent(tips, box, kind, a, pulse, scale):
    """The accent on a close-up of the tailpipes. Open: the pipe opening deep inside glows hot and lights the inner walls
    warm, out to the rim. Closed: blue light runs along the chrome rim and the inside goes dark."""
    S = scale
    x0, y0, x1, y1 = box
    W, H = int((x1 - x0) * S), int((y1 - y0) * S)
    out = Image.new("RGBA", (W, H))
    if a <= 0:
        return out.resize((x1 - x0, y1 - y0))
    glow = Image.new("RGBA", (W, H)); gd = ImageDraw.Draw(glow)
    line = Image.new("RGBA", (W, H)); ld = ImageDraw.Draw(line)
    for tx, ty, rx, ry, px, py, prx, pry in tips:
        cx, cy, X, Y = (tx - x0) * S, (ty - y0) * S, rx * S, ry * S
        qx, qy, QX, QY = (px - x0) * S, (py - y0) * S, prx * S, pry * S
        if kind == "open":
            g = a * pulse
            steps = 64
            for i in range(steps, 0, -1):                # from the rim in to the opening: faint warm, then hot
                t = i / steps
                col = tuple(int(CLOSE_HOT[c] * (1 - t) + CLOSE_WARM[c] * t) for c in range(3))
                ex, ey = qx + (cx - qx) * t, qy + (cy - qy) * t
                ax, ay = QX * 0.85 + (X * 0.97 - QX * 0.85) * t, QY * 0.85 + (Y * 0.97 - QY * 0.85) * t
                gd.ellipse((ex - ax, ey - ay, ex + ax, ey + ay), fill=(*col, int(215 * (1 - t) ** 1.3 * g)))
            ld.ellipse((cx - X, cy - Y, cx + X, cy + Y), outline=(*OPEN_BLOOM, int(110 * g)), width=max(2, int(0.04 * X)))
        else:                                            # closed: the pipe goes dark and cold inside, no drawn rings
            g = a
            steps = 48
            for i in range(steps, 0, -1):
                t = i / steps
                ex, ey = qx + (cx - qx) * t, qy + (cy - qy) * t
                ax, ay = QX + (X * 0.92 - QX) * t, QY + (Y * 0.92 - QY) * t
                gd.ellipse((ex - ax, ey - ay, ex + ax, ey + ay), fill=(*CLOSED_CORE, int((60 + 120 * (1 - t)) * g)))
    soft = max(2, int(0.06 * max(t[2] for t in tips) * S))
    out.alpha_composite(glow.filter(ImageFilter.GaussianBlur(soft * 3)))
    out.alpha_composite(line.filter(ImageFilter.GaussianBlur(soft * 3)))   # the light around the rim
    out.alpha_composite(line.filter(ImageFilter.GaussianBlur(max(1, soft // 2))))
    return out.resize((x1 - x0, y1 - y0), Image.LANCZOS)


def build_rear(args):
    manifest = ET.parse(args.manifests / "MhdMaps.manifest").getroot()
    manifest.find("name").text = NAME
    manifest.find("file").text = "{pluginDir}/" + NAME
    manifest.find("config/dependencies/pluginAppConnector/id").text = str(CONNECTOR)
    params = manifest.find("config/parameters")
    params.find("DescFile").text = "{pluginDir}/%s.xml" % NAME
    params.find("ImageDBFile").text = "{pluginDir}/%s_ALL_Images.zip" % NAME
    ET.indent(manifest, space="  ")
    ET.ElementTree(manifest).write(args.manifests / f"{NAME}.manifest", encoding="utf-8", xml_declaration=True)

    # The cars: the first is the default, the others are picked from the page's OPTION menu (at most four; image ids
    # 58300 + 100 * n). "drawn" is the generator's own placeholder coupe.
    paths, tip_texts = args.car or [Path("drawn")], args.tips or ["-"]
    names = args.car_name or []
    if len(tip_texts) != len(paths) or len(paths) > MAX_CARS:
        raise SystemExit("give each --car its own --tips (x,y,r;... normalised to that image), at most %d cars" % MAX_CARS)
    cars = []
    for index, (path, tips_text) in enumerate(zip(paths, tip_texts)):
        frames = {}                                          # style index -> 12 frames
        if str(path) == "drawn":
            drawn = rear_car(tuple(int(v) for v in args.paint.split(",")))
            car = Image.new("RGBA", (MARGIN + RW, RH)); car.alpha_composite(drawn, (MARGIN, 0))
            tips = tuple((MARGIN + x * RW / BW, y * RH / BH, r * RW / BW, r * 0.9 * RW / BW) for x, y, r in REAR_TIPS)
        else:
            car, tips, place = supplied_car(path, tips_text)
            for style, dirs in ((0, args.car_drive), (1, args.car_reverse), (2, args.car_swing)):   # the picture's camera
                fdir = (dirs or [])[index] if index < len(dirs or []) else "-"
                if fdir != "-":
                    files = sorted(f for f in os.listdir(fdir) if f.endswith(".png"))
                    if not args.frames_dir and len(files) != ARRIVE:
                        raise SystemExit("%s: %d frames, an arrival in the image archive has exactly %d" % (fdir, len(files), ARRIVE))
                    if not 2 <= len(files) <= MAX_FRAMES:
                        raise SystemExit("%s: %d frames, an arrival has 2..%d" % (fdir, len(files), MAX_FRAMES))
                    frames[style] = [edge_fade(place(Image.open(os.path.join(fdir, f))), clear=FRAME_CLEAR) for f in files]
        if args.fade and not args.static:                    # fade frames: only on request (they cost cache space)
            fade = []
            for i in range(ARRIVE):
                t = i / float(ARRIVE); e = t * t * (3 - 2 * t)
                f = car.copy(); f.putalpha(car.split()[3].point(lambda v, k=0.05 + 0.95 * e: int(v * k))); fade.append(f)
            frames[3] = fade
        cars.append((names[index] if index < len(names) else path.stem, car, tips, str(path) != "drawn", frames))
    boxes = [overlay_box(c[2], MARGIN + RW) for c in cars]  # each picture's glow sits in its own small box
    CX, CY = 570 - MARGIN, 36                                                # where the picture area sits on the page
    LX = 40                                                                  # left column, as on the HMI's own pages

    doc = ET.Element("pluginApps")
    app = ET.SubElement(doc, "pluginApp", applicationType="VehicleInformation", applicationWeight=str(WEIGHT), text=TITLE)
    entry = ET.SubElement(app, "entryButton", id="1", action="10")
    entry_props = ET.SubElement(entry, "properties")
    ET.SubElement(entry_props, "property", id="22", value="true")
    ET.SubElement(entry_props, "property", id="23", value="2")
    actions = ET.SubElement(app, "actions")
    ET.SubElement(actions, "hmiAction", id="10", target="100")
    # OPTION menu: "Picture", "Arrival" and "Remember" open BMW's own radio lists (the radiobutton BoostDeck's settings
    # use). A picture or arrival choice tells the plugin and returns to the page (a combined action), which then shows it.
    # the Arrival list offers the styles some picture has frames for, and Off (style index = position in STYLES)
    have = sorted({style for c in cars for style in c[4]})
    arrival = [] if args.static or not have else [(STYLES[x], x) for x in have] + [("Off", len(STYLES) - 1)]
    lists = {111: [c[0] for c in cars] if len(cars) > 1 else [], 112: [a[0] for a in arrival],
             113: ["Off", "On"]}                               # Remember: every build has it
    # each list item's offset from the list's first ids: the position, except Arrival, whose items keep their style's
    # ids (action 35 + style, model 85 + style) whichever styles are left out
    slots = {111: list(range(len(lists[111]))), 112: [a[1] for a in arrival], 113: list(range(len(lists[113])))}
    for action in (25, 26):
        ET.SubElement(actions, "raAction", id=str(action))
    for state, _, ra, comb, back, _, _ in LISTS:
        if not lists[state]: continue
        ET.SubElement(actions, "hmiAction", id=str(state - 100), target=str(state))   # 11, 12, 13: open the list
        for i in slots[state]:
            combined = ET.SubElement(actions, "combinedAction", id=str(comb + i))
            inner = ET.SubElement(combined, "actions")
            ET.SubElement(inner, "raAction", id=str(ra + i))
            ET.SubElement(inner, "hmiAction", id=str(back + i), target="100")
    models = ET.SubElement(app, "models")
    for model in (51, 52, 53, 54):
        ET.SubElement(models, "raDataModel", id=str(model), modelType="Richtext")
    for model, image in ((65, 58200), (66, 58213), (67, 58300)):
        ET.SubElement(models, "imageIdModel", id=str(model), imageId=str(image))
    if args.frames_dir and any(c[4] for c in cars):          # the arrival frames: pictures the plugin loads from files
        ET.SubElement(models, "raImageModel", id=str(FRAME_MODEL))
    for n in range(len(cars)):                                 # each picture's accent (ACCENT_MODEL + n), empty
        ET.SubElement(models, "imageIdModel", id=str(ACCENT_MODEL + n), imageId=str(58310 + 100 * n))
    for state, _, _, _, _, radio, _ in LISTS:
        for i in slots[state]: ET.SubElement(models, "raBoolModel", id=str(radio + i))
    states = ET.SubElement(app, "hmiStates")
    page = ET.SubElement(states, "hmiState", id="100", text=TITLE)
    if any(lists.values()):
        options = ET.SubElement(page, "optionComponents")
        for n, (state, title, _, _, _, _, _) in enumerate(LISTS):
            if lists[state]: ET.SubElement(options, "button", id=str(OPTION_BUTTON + n), action=str(state - 100), text=title)
    group = ET.SubElement(page, "components")
    position(ET.SubElement(group, "image", id="230", model="66"), LX, 40, *TITLE_SIZE, artwork=True)
    position(ET.SubElement(group, "label", id="322", model="53"), LX, 134, 520, 36)
    position(ET.SubElement(group, "label", id="323", model="54"), LX, 170, 520, 36)
    for index, (y, action, text) in enumerate(((236, 26, "Open"), (296, 25, "Auto"))):
        # The HMI draws a button's text flush with its focus box: the box starts BUTTON_INSET left of the text column and
        # the caption carries two leading spaces (the plugin writes the toggle's caption the same way).
        button = ET.SubElement(group, "button", id=str(215 + index), action=str(action), text="  " + text)
        if index == 0: button.set("model", "52")
        position(button, LX - BUTTON_INSET, y, 460 + BUTTON_INSET, 52)
        ET.SubElement(button.find("properties"), "property", id="22", value="true")
    position(ET.SubElement(group, "label", id="321", model="51"), LX, 404, 1140, 40)
    position(ET.SubElement(group, "image", id="231", model="67"), CX, CY, MARGIN + RW, RH, artwork=True)   # the car, still
    if args.frames_dir and any(c[4] for c in cars):          # an arrival's frames cover the still car while it plays
        position(ET.SubElement(group, "image", id=str(FRAME_COMPONENT), model=str(FRAME_MODEL)), CX, CY, MARGIN + RW, RH,
                 artwork=True)
    for n, box in enumerate(boxes):                          # each picture's accent over it, in that picture's box
        position(ET.SubElement(group, "image", id=str(ACCENT_COMPONENT + n), model=str(ACCENT_MODEL + n)),
                 CX + box[0], CY + box[1], box[2] - box[0], box[3] - box[1], artwork=True)
    for state, title, _, comb, _, radio, base in LISTS:
        if not lists[state]: continue
        sub = ET.SubElement(ET.SubElement(states, "hmiState", id=str(state), parentId="100", text=title), "components")
        for i, text in zip(slots[state], lists[state]):
            ET.SubElement(sub, "radiobutton", id=str(base + i), action=str(comb + i), model=str(radio + i), text=text)
    check_ids(doc)
    ET.indent(doc, space="  ")
    ET.ElementTree(doc).write(args.manifests / f"{NAME}.xml", encoding="utf-8", xml_declaration=True)

    try:
        title_font = ImageFont.truetype(args.font.replace("-Bold", ""), TITLE_FONT)
    except OSError:
        title_font = ImageFont.load_default(size=TITLE_FONT)
    images = {58200: Image.new("RGBA", (1, 1))}
    for identifier, text, rgb in ((58210, "Open", TITLE_OPEN), (58211, "Closed", TITLE_CLOSED), (58212, "Auto", TITLE_AUTO),
                                  (58213, "", TITLE_AUTO)):
        images[identifier] = title_image(text, rgb, title_font, TITLE_SIZE)
    import math
    photos = set()
    masks = [0, 0, 0, 0]                                     # per arrival style: which pictures have its frames
    on_black = set()                                         # arrival frames: stored blended onto the page's black
    for n, (_, car, tips, photo, frames) in enumerate(cars):  # car n: its image and accents 100 * n above car 0's
        o = 100 * n
        images[58300 + o] = car
        for style, fr in frames.items():                     # +40 + 12 * style: drive, reverse, swing, fade
            for i, frame in enumerate(fr):
                if args.frames_dir:                          # a file per frame, next to the plugin: no archive limit
                    Path(args.frames_dir).mkdir(parents=True, exist_ok=True)
                    (Path(args.frames_dir) / ("p%d-s%d-%02d.png" % (n, style, i))).write_bytes(png_bytes(frame, on_black=True, clear_left=FRAME_CLEAR))
                else:
                    images[58340 + o + ARRIVE * style + i] = frame
                    on_black.add(58340 + o + ARRIVE * style + i)
            masks[style] |= 1 << n
        if photo:
            photos.add(58300 + o)
        box = boxes[n]
        images[58310 + o] = accent(tips, box, "open", 0.0)
        for i in range(FADE):                                # +11..+20 open fades in, +21..+30 closed fades in
            t = (i + 1) / FADE
            e = t * t * (3 - 2 * t)
            images[58311 + o + i] = accent(tips, box, "open", e)
            images[58321 + o + i] = accent(tips, box, "closed", e)
        for i in range(PULSE):                               # +31..+38: the open glow breathing, played back and forth
            images[58331 + o + i] = accent(tips, box, "open", 1.0, pulse=0.72 + 0.28 * math.cos(math.pi * i / (PULSE - 1)))
    outside = [i for i in images if not 58200 <= i <= 58699]
    if outside:
        raise SystemExit("image ids outside this app's range 58200..58699: %s" % outside[:5])
    with ZipFile(args.images, "w", ZIP_DEFLATED) as archive:
        for identifier, image in sorted(images.items()):
            archive.writestr(f"{identifier}.png", png_bytes(image, full=identifier in photos, on_black=identifier in on_black,
                                                            clear_left=FRAME_CLEAR if identifier in on_black else 0))
    if args.settings:                                        # the page's defaults, installed as animation.txt
        # the same fade (0.4 s) and breathing loop (1.54 s) whatever the number of steps
        counts = {len(fr) for c in cars for fr in c[4].values()} or {ARRIVE}
        if len(counts) != 1:
            raise SystemExit("the arrivals have different numbers of frames: %s" % sorted(counts))
        n_frames = counts.pop()                               # the same arrival time (0.96 s) whatever their number
        Path(args.settings).write_text("frame_ms=%d pulse=1 pulse_ms=%d arrive_ms=%d arrive_frames=%d auto_off=1 arrival=0 "
                                       "pictures=%d drive=%d reverse=%d swing=%d fade=%d glow_steps=%d breath_steps=%d "
                                       "runtime=%d\n"
                                       % ((round(400 / FADE), round(1540 / (2 * (PULSE - 1))), round(960 / n_frames), n_frames,
                                           len(cars)) + tuple(masks) + (FADE, PULSE, 1 if args.frames_dir else 0)))
    size = args.images.stat().st_size
    if size > ARCHIVE_LIMIT and not args.oversize:
        raise SystemExit("%s is %d bytes, over the %d the head unit is known to load (--oversize to write it anyway)"
                         % (args.images, size, ARCHIVE_LIMIT))
    print("wrote", args.manifests / f"{NAME}.xml", args.images,
          "(%d images; pictures: %s; drive/reverse/swing/fade masks %s)" % (len(images), ", ".join(c[0] for c in cars), masks))

def main():
    global NAME, TITLE, CONNECTOR, WEIGHT, FRAME_COLORS, FADE, PULSE
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifests", type=Path, default=Path(__file__).resolve().parents[1] / "native" / "manifests")
    parser.add_argument("--images", type=Path, required=True, help="output path for ExhaustFlap_ALL_Images.zip")
    parser.add_argument("--font", default="DejaVuSans-Bold.ttf")
    parser.add_argument("--layout", choices=("rear", "idrive", "glyph", "tiles2", "tiles3"), default="rear")
    parser.add_argument("--name", default=None, help="plugin name and folder (default ExhaustFlap)")
    parser.add_argument("--title", default=None, help="entry text in My Vehicle (default Exhaust Flap)")
    parser.add_argument("--connector", type=int, default=None, help="Etch connector id, unique on the unit (default 121)")
    parser.add_argument("--weight", type=int, default=None, help="applicationWeight (default 212)")
    parser.add_argument("--paint", default="104,108,116", help="rear layout placeholder paint, r,g,b")
    parser.add_argument("--car-name", action="append", default=None, help="name of each --car in the OPTION menu")
    parser.add_argument("--tips", action="append", default=None, help="for each --car: tailpipe centres and radii in that image, "
                        "normalised 0..1 as x,y,r;x,y,r;... (r relative to the image width)")
    parser.add_argument("--car", type=Path, action="append", default=None, help="RGBA PNG of a car; repeat for more (the first is "
                        "the default, the others are picked from the OPTION menu; 'drawn' is a drawn placeholder). Rear layout")
    parser.add_argument("--car-drive", action="append", default=None, help="for each --car: a folder with its 12 drive-in "
                        "frames (rendered with the picture's camera, same size as the picture), or - for none")
    parser.add_argument("--car-reverse", action="append", default=None, help="for each --car: its 12 reverse-in frames, or -")
    parser.add_argument("--car-swing", action="append", default=None, help="for each --car: its 12 swing-in frames, or -")
    parser.add_argument("--frame-colors", type=int, default=256, help="colours per arrival frame, 2..256 (64 keeps the "
                        "archive under 4 MiB with two arrivals: v0726/v0727, at 4.03 MiB, showed no images)")
    parser.add_argument("--glow-steps", type=int, default=FADE, help="images of the glow fading in, per state, 1..10")
    parser.add_argument("--breath-steps", type=int, default=PULSE, help="images of the open glow breathing, 2..8")
    parser.add_argument("--frames-dir", default=None, help="write the arrival frames as files here (p<picture>-s<style>-"
                        "<frame>.png, installed in the plugin's arrival/ folder and shown at run time through a raImageModel) "
                        "instead of into the image archive, which the head unit only loads under 1 MiB")
    parser.add_argument("--oversize", action="store_true", help="allow an image archive over ARCHIVE_LIMIT (test builds)")
    parser.add_argument("--fade", action="store_true", help="also give every picture fade-in frames (12 full-size images "
                        "each; off by default to keep the image cache small)")
    parser.add_argument("--static", action="store_true", help="no arrivals at all and no Arrival list (Exhaust Flap Classic)")
    parser.add_argument("--settings", default=None, help="write the page's default settings (animation.txt) here")
    parser.add_argument("--arrival-frames", type=int, default=24, help="frames of the car's arrival (ids 56400.., at most 48); the plugin reads the count and the frame time from animation.txt")
    args = parser.parse_args()
    FADE, PULSE = max(1, min(10, args.glow_steps)), max(2, min(8, args.breath_steps))
    FRAME_COLORS = max(2, min(256, args.frame_colors))
    NAME = args.name or NAME
    TITLE = args.title or TITLE
    CONNECTOR = args.connector or CONNECTOR
    WEIGHT = args.weight or WEIGHT
    if args.layout == "idrive":
        return build_idrive(args)
    if args.layout == "rear":
        return build_rear(args)
    args.tiles = {"tiles3": 3, "tiles2": 2, "glyph": 0}[args.layout]

    manifest = ET.parse(args.manifests / "MhdMaps.manifest").getroot()
    manifest.find("name").text = NAME
    manifest.find("file").text = "{pluginDir}/" + NAME
    manifest.find("config/dependencies/pluginAppConnector/id").text = str(CONNECTOR)
    params = manifest.find("config/parameters")
    params.find("DescFile").text = "{pluginDir}/%s.xml" % NAME
    params.find("ImageDBFile").text = "{pluginDir}/%s_ALL_Images.zip" % NAME
    ET.indent(manifest, space="  ")
    ET.ElementTree(manifest).write(args.manifests / f"{NAME}.manifest", encoding="utf-8", xml_declaration=True)

    doc = ET.Element("pluginApps")
    app = ET.SubElement(doc, "pluginApp", applicationType="VehicleInformation", applicationWeight=str(WEIGHT), text=TITLE)
    entry = ET.SubElement(app, "entryButton", id="1", action="10")
    entry_props = ET.SubElement(entry, "properties")
    ET.SubElement(entry_props, "property", id="22", value="true")   # bookmarkable: favourite buttons may store the entry
    ET.SubElement(entry_props, "property", id="23", value="2")
    actions = ET.SubElement(app, "actions")
    ET.SubElement(actions, "hmiAction", id="10", target="100")
    for action in ((25, 26, 27) if args.tiles == 3 else (25, 26)):
        ET.SubElement(actions, "raAction", id=str(action))
    models = ET.SubElement(app, "models")
    ET.SubElement(models, "raDataModel", id="51", modelType="Richtext")
    if args.tiles == 0:
        ET.SubElement(models, "raDataModel", id="52", modelType="Richtext")   # the toggle button's text
    if args.tiles == 3:
        tiles = ((52, 130, W, H, 26), (384, 130, W, H, 25), (716, 130, W, H, 27))   # Open, Auto, Closed as on MHD+ Suite's page
        resting = (56200, 56202, 56204)
    elif args.tiles == 2:
        tiles = ((60, 120, TW, TH, 26), (660, 120, TW, TH, 25))                     # Open/Closed toggle, Auto
        resting = (56210, 56213)
    else:
        tiles = ()
        resting = (56313,)                                                          # the glyph: unknown until the plugin reads the hold
    for model, image in ((65, 56014),) + tuple(zip((66, 67, 68), resting)):
        ET.SubElement(models, "imageIdModel", id=str(model), imageId=str(image))
    states = ET.SubElement(app, "hmiStates")
    page = ET.SubElement(states, "hmiState", id="100", text=TITLE)
    group = ET.SubElement(page, "components")
    for index, (x, y, w, h, action) in enumerate(tiles):
        position(ET.SubElement(group, "image", id=str(230 + index), model=str(66 + index)), x, y, w, h, artwork=True)
        button = ET.SubElement(group, "button", id=str(215 + index), action=str(action), imageModel="65")
        position(button, x, y, w, h)
        ET.SubElement(button.find("properties"), "property", id="22", value="true")   # bookmarkable tile
    if not tiles:
        # the glyph image across the top, two native text buttons (the HMI draws them and their focus) below, status line last
        position(ET.SubElement(group, "image", id="230", model="66"), 130, 90, GW, GH, artwork=True)
        for index, (x, w, action, text) in enumerate(((130, 480, 26, "Open"), (650, 480, 25, "Auto"))):
            button = ET.SubElement(group, "button", id=str(215 + index), action=str(action), text=text)
            if index == 0: button.set("model", "52")   # the plugin writes Open or Close into it
            position(button, x, 300, w, 52)
            ET.SubElement(button.find("properties"), "property", id="22", value="true")   # bookmarkable
    position(ET.SubElement(group, "label", id="321", model="51"), 35 if tiles else 130, 370 if tiles else 390, 1020, 50)
    ET.indent(doc, space="  ")
    ET.ElementTree(doc).write(args.manifests / f"{NAME}.xml", encoding="utf-8", xml_declaration=True)

    try:
        font = ImageFont.truetype(args.font, 48)
    except OSError:
        font = ImageFont.load_default(size=48)
    try:
        small = ImageFont.truetype(args.font.replace("-Bold", ""), 22)
    except OSError:
        small = ImageFont.load_default(size=22)
    with ZipFile(args.images, "w", ZIP_DEFLATED) as archive:
        if args.tiles == 3:
            images = {identifier: tile(text, active, font) for identifier, (text, active) in TILES.items()}
        elif args.tiles == 2:
            images = {identifier: toggle_tile(state, font, small) for identifier, state in TOGGLE.items()}
            images.update({identifier: auto_tile(active, font, small) for identifier, active in AUTO.items()})
        else:
            try:
                word_font = ImageFont.truetype(args.font.replace("-Bold", ""), 50)
            except OSError:
                word_font = ImageFont.load_default(size=50)
            captions = {"closed": "held until Auto  \u00b7  hands back above 4000 rpm", "open": "held until Auto",
                        "auto": "the DME decides", "unknown": "reading the flap state"}
            cool, white, grey = (159, 180, 200), (242, 242, 242), (138, 138, 142)
            images = {
                56310: glyph(1.0, 0.0, 1.0, "Closed", cool, captions["closed"], word_font, small),
                56311: glyph(0.0, 1.0, 1.0, "Open", white, captions["open"], word_font, small),
                56312: glyph(0.0, 0.0, 0.45, "Auto", grey, captions["auto"], word_font, small),
                56313: glyph(0.0, 0.0, 0.3, "", grey, captions["unknown"], word_font, small),
            }
            for i in range(10):   # 56320 closed ... 56329 open: the plates fade out, then the arcs come in one by one
                p = i / 9.0
                images[56320 + i] = glyph(max(0.0, 1.0 - p / 0.45), max(0.0, (p - 0.5) / 0.5), 1.0, "", white, "", word_font, small)
        images[56014] = Image.new("RGBA", (1, 1))
        for identifier, image in sorted(images.items()):
            archive.writestr(f"{identifier}.png", png_bytes(image))
    print("wrote", args.manifests / f"{NAME}.manifest", args.manifests / f"{NAME}.xml", args.images)


if __name__ == "__main__":
    main()
