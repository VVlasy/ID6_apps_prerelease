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
from io import BytesIO
from pathlib import Path
from xml.etree import ElementTree as ET
from zipfile import ZIP_DEFLATED, ZipFile

from PIL import Image, ImageDraw, ImageFont

NAME, TITLE, WEIGHT, CONNECTOR = "ExhaustFlap", "Exhaust Flap", 212, 121
W, H = 320, 168
TILES = {56200: ("OPEN", False), 56201: ("OPEN", True), 56202: ("AUTO", False), 56203: ("AUTO", True),
         56204: ("CLOSED", False), 56205: ("CLOSED", True)}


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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifests", type=Path, default=Path(__file__).resolve().parents[1] / "native" / "manifests")
    parser.add_argument("--images", type=Path, required=True, help="output path for ExhaustFlap_ALL_Images.zip")
    parser.add_argument("--font", default="DejaVuSans-Bold.ttf")
    parser.add_argument("--layout", choices=("glyph", "tiles2", "tiles3"), default="glyph")
    args = parser.parse_args()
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
            buffer = BytesIO()
            image.save(buffer, format="PNG", optimize=True)
            archive.writestr(f"{identifier}.png", buffer.getvalue())
    print("wrote", args.manifests / f"{NAME}.manifest", args.manifests / f"{NAME}.xml", args.images)


if __name__ == "__main__":
    main()
