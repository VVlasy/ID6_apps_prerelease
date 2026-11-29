"""Generate the standalone Exhaust Flap app: manifest, RHMI page and tile images.

Layout is the 8:3 logical layout (1280 x 480 / 1440 x 540) that MHD+ Suite's flap page uses.
Connector 121 and weight 212 are unused by the other apps. Image ids match the plugin: Open 56200/1,
Auto 56202/3, Closed 56204/5 (even resting, odd selected), 56014 transparent button face.
RHMI property 22 (bookmarkable) is set on the entry and on the three tiles so the iDrive favourite buttons
can store them; upstream apps only set 23 (speakable). Whether the HMI fires a stored tile is tested on the car.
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
    args = parser.parse_args()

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
    for action in (25, 26, 27):
        ET.SubElement(actions, "raAction", id=str(action))
    models = ET.SubElement(app, "models")
    ET.SubElement(models, "raDataModel", id="51", modelType="Richtext")
    for model, image in ((65, 56014), (66, 56200), (67, 56202), (68, 56204)):
        ET.SubElement(models, "imageIdModel", id=str(model), imageId=str(image))
    states = ET.SubElement(app, "hmiStates")
    page = ET.SubElement(states, "hmiState", id="100", text=TITLE)
    group = ET.SubElement(page, "components")
    # left to right: Open (action 26), Auto (25), Closed (27), as on MHD+ Suite's flap page
    for index, (x, action) in enumerate(((52, 26), (384, 25), (716, 27))):
        position(ET.SubElement(group, "image", id=str(230 + index), model=str(66 + index)), x, 130, W, H, artwork=True)
        button = ET.SubElement(group, "button", id=str(215 + index), action=str(action), imageModel="65")
        position(button, x, 130, W, H)
        ET.SubElement(button.find("properties"), "property", id="22", value="true")   # bookmarkable tile
    position(ET.SubElement(group, "label", id="321", model="51"), 35, 360, 1020, 50)
    ET.indent(doc, space="  ")
    ET.ElementTree(doc).write(args.manifests / f"{NAME}.xml", encoding="utf-8", xml_declaration=True)

    try:
        font = ImageFont.truetype(args.font, 48)
    except OSError:
        font = ImageFont.load_default(size=48)
    with ZipFile(args.images, "w", ZIP_DEFLATED) as archive:
        images = {identifier: tile(text, active, font) for identifier, (text, active) in TILES.items()}
        images[56014] = Image.new("RGBA", (1, 1))
        for identifier, image in sorted(images.items()):
            buffer = BytesIO()
            image.save(buffer, format="PNG", optimize=True)
            archive.writestr(f"{identifier}.png", buffer.getvalue())
    print("wrote", args.manifests / f"{NAME}.manifest", args.manifests / f"{NAME}.xml", args.images)


if __name__ == "__main__":
    main()
