#!/usr/bin/env python3
"""
Generate the weather icon fonts (font_weather_icons_72.c, font_weather_icons_30.c) and the table of
their layers (lib/Pages/WeatherIconParts.hpp).

The manager sends a weather icon as a letter (MQTTManager weather_icons.hpp: A is sunny, J rainy, ...).
Each icon is a Material Design Icon, split here into its parts (sun, cloud, rain drops, ...), each
stored as its own glyph. The panel draws an icon as its parts stacked on top of each other, so each
part can have its own colour and the rain or snow can move on its own (see WeatherIcon.cpp).

A part is a subset of the outlines (contours) of the MDI glyph. They are copied into a temporary
font, as glyphs of their own with the icon's metrics, and rendered from there exactly like the whole
icon would be: the parts line up with each other to the pixel.

Example (from firmware_espidf):
  python3 tools/gen_weather_icon_fonts.py \\
      --font ../../NSPanelManager/docker/web/nspanelmanager/web/static/mdi/fonts/materialdesignicons-webfont.ttf \\
      --preview /tmp/weather_icons.png

Needs Pillow and fontTools.
"""

import argparse
import os
import sys
import tempfile
from array import array

from fontTools.ttLib import TTFont
from fontTools.ttLib.tables import ttProgram
from fontTools.ttLib.tables._g_l_y_f import Glyph, GlyphCoordinates
from PIL import Image, ImageChops, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gen_lvgl_font import write_font  # noqa: E402

SIZES = (72, 30)

# Parts, in the order the panel draws them (back to front). The values are WeatherIconPart in the
# generated header; WeatherIcon.cpp gives each its colour and animation.
PARTS = ("SUN", "MOON", "STAR", "RAIN", "SNOW", "HAIL", "BOLT", "FOG", "CLOUD")


class CloudSplit:
    """
    A part of an icon whose sun or moon shares its outline with the cloud, so it can not be split
    by contour: the pixels of the whole icon inside (or outside) the cloud. The cloud's shape is its
    hole (a contour) grown by the width of the cloud's outline, as MDI draws the outline at an even
    width around it.
    """

    def __init__(self, inside, hole, stroke):
        self.inside, self.hole, self.stroke = inside, hole, stroke

    def __repr__(self):
        return f"CloudSplit({self.inside}, {self.hole}, {self.stroke})"


# Each icon letter the manager sends: its MDI code point and its parts as {part: contour indices}.
# "all" is every contour. To see a glyph's contours and their indices, draw them with fontTools,
# e.g. with a fontTools RecordingPen per contour.
ICONS = {
    "A": (0xF05A8, {"SUN": "all"}),  # white-balance-sunny
    "B": (0xF0594, {"MOON": [2, 3], "STAR": [0, 1]}),  # weather-night
    # weather-partly-cloudy and weather-night-partly-cloudy: the sun's ring and the moon share their
    # outline with the cloud. The cloud's hole is contour 6 and 1, and its outline is 42 units wide.
    "C": (0xF0595, {"SUN": CloudSplit(False, 6, 42), "CLOUD": CloudSplit(True, 6, 42)}),
    "D": (0xF0F31, {"MOON": CloudSplit(False, 1, 42), "CLOUD": CloudSplit(True, 1, 42)}),
    "G": (0xF0591, {"FOG": [0, 1, 3, 4], "CLOUD": [2]}),  # weather-fog
    "H": (0xF0592, {"HAIL": [1, 2, 3], "CLOUD": [0]}),  # weather-hail
    "I": (0xF0596, {"RAIN": [0, 1, 2], "CLOUD": [3]}),  # weather-pouring
    "J": (0xF0597, {"RAIN": [1, 2], "CLOUD": [0]}),  # weather-rainy
    "L": (0xF0598, {"SNOW": [1], "CLOUD": [0]}),  # weather-snowy
    "M": (0xF0F36, {"SNOW": [0, 2], "CLOUD": [1]}),  # weather-snowy-heavy
    "N": (0xF067F, {"RAIN": [0], "SNOW": [1], "CLOUD": [2]}),  # weather-snowy-rainy
    "Q": (0xF0593, {"BOLT": [1], "CLOUD": [0]}),  # weather-lightning
    "R": (0xF067E, {"RAIN": [2], "BOLT": [1], "CLOUD": [0]}),  # weather-lightning-rainy
}

FIRST_PART_CODE_POINT = 0xE000  # Parts are stored in the Private Use Area

# Colours for the preview only. The panel's colours are in WeatherIcon.cpp.
PREVIEW_COLOURS = {
    "SUN": (255, 200, 61),
    "MOON": (240, 228, 180),
    "STAR": (255, 224, 138),
    "RAIN": (90, 180, 255),
    "SNOW": (220, 240, 255),
    "HAIL": (184, 226, 255),
    "BOLT": (255, 210, 63),
    "FOG": (180, 188, 200),
    "CLOUD": (255, 255, 255),
}


def contours_of(ttf, code_point):
    """The contours of a glyph, as (coordinates, flags) per contour."""
    glyf = ttf["glyf"]
    glyph = glyf[ttf.getBestCmap()[code_point]]
    coordinates, end_points, flags = glyph.getCoordinates(glyf)
    contours, start = [], 0
    for end in end_points:
        contours.append((list(coordinates[start : end + 1]), list(flags[start : end + 1])))
        start = end + 1
    return contours


def add_glyph(ttf, name, contours, advance, shift_x):
    """Add a simple glyph made of the given contours, moved shift_x units to the right, to the font."""
    glyph = Glyph()
    glyph.numberOfContours = len(contours)
    points, flags, end_points = [], [], []
    for contour_points, contour_flags in contours:
        points += [(x + shift_x, y) for x, y in contour_points]
        flags += contour_flags
        end_points.append(len(points) - 1)
    glyph.coordinates = GlyphCoordinates(points)
    glyph.flags = array("B", flags)
    glyph.endPtsOfContours = end_points
    glyph.program = ttProgram.Program()
    glyph.program.fromBytecode(b"")
    ttf["glyf"][name] = glyph
    glyph.recalcBounds(ttf["glyf"])
    ttf["hmtx"][name] = (advance, glyph.xMin)  # fontTools sets the bearing to xMin when saving anyway


def build_part_font(source_path, output_path):
    """
    Write a copy of the source font with every part as a glyph of its own, mapped to a code point
    in the Private Use Area. Returns ({icon: [(part, code point)]}, {code point: (CloudSplit, icon
    code point, hole glyph code point)}) for the parts rendered by CloudSplit, which only get a code
    point to be stored as: they are drawn from the whole icon and the cloud's hole.
    """
    ttf = TTFont(source_path)
    order = list(ttf.getGlyphOrder())
    new_glyphs = {}  # Contour data -> (glyph name, code point): identical parts share one glyph
    next_code_point = FIRST_PART_CODE_POINT

    def part_glyph(icon_code_point, indices, helper=False):
        nonlocal next_code_point
        contours = contours_of(ttf, icon_code_point)
        selected = contours if indices == "all" else [contours[i] for i in indices]
        # TrueType draws a glyph with its outline's left edge at its left side bearing (hmtx) from
        # the pen. The MDI icons have a bearing of 0, whatever their left edge, so FreeType moves
        # their outlines left by their left edge. A part is moved the same, to be drawn where it is in
        # its icon. (The left edge from the points: the MDI glyph headers say 0.)
        source = ttf.getBestCmap()[icon_code_point]
        advance, source_lsb = ttf["hmtx"][source]
        shift_x = source_lsb - min(x for contour_points, _ in contours for x, _ in contour_points)
        key = repr((selected, advance, shift_x))
        if key not in new_glyphs:
            name = f"nspm_weather_part_{next_code_point:04X}"
            add_glyph(ttf, name, selected, advance, shift_x)
            new_glyphs[key] = (name, next_code_point, helper)
            next_code_point += 1
        return new_glyphs[key][1]

    layers, splits = {}, {}
    pending = []  # (icon, part, CloudSplit, hole glyph): given a code point after the contour parts
    for icon, (code_point, parts) in ICONS.items():
        layers[icon] = []
        for part in PARTS:
            if part not in parts:
                continue
            spec = parts[part]
            if isinstance(spec, CloudSplit):
                pending.append((icon, part, spec, part_glyph(code_point, [spec.hole], helper=True)))
                layers[icon].append((part, None))
            else:
                layers[icon].append((part, part_glyph(code_point, spec)))

    for icon, part, split, hole in pending:
        layers[icon] = [(p, next_code_point if p == part and cp is None else cp) for p, cp in layers[icon]]
        splits[next_code_point] = (split, ICONS[icon][0], hole)
        next_code_point += 1

    # Adding a glyph to "glyf" may already have added its name to the glyph order: keep each name once.
    final_order = list(dict.fromkeys(order + [name for name, _, _ in new_glyphs.values()]))
    ttf.setGlyphOrder(final_order)
    ttf["glyf"].setGlyphOrder(final_order)
    for table in ttf["cmap"].tables:
        if table.isUnicode():
            for name, code_point, _ in new_glyphs.values():
                table.cmap[code_point] = name
    ttf.save(output_path)
    return layers, splits, ttf["head"].unitsPerEm


def render_canvas(font, character, size):
    """The character drawn like gen_lvgl_font.render_glyph() does, before cropping, with its pen position."""
    origin_x, baseline_y = size, 2 * size
    canvas = Image.new("L", (3 * size, 3 * size), 0)
    ImageDraw.Draw(canvas).text((origin_x, baseline_y), character, font=font, fill=255, anchor="ls")
    return canvas, origin_x, baseline_y


def glyph_from_canvas(font, stored_as, canvas, origin_x, baseline_y, advance_from):
    """A render_glyph() result for an image drawn by render_canvas()."""
    ink = canvas.getbbox()
    pixels, box_w, box_h, left, bottom = [], 0, 0, 0, 0
    if ink:
        x0, y0, x1, y1 = ink
        box_w, box_h = x1 - x0, y1 - y0
        left, bottom = x0 - origin_x, y1 - baseline_y
        cropped = canvas.crop(ink)
        pixels = [cropped.getpixel((x, y)) >> 4 for y in range(box_h) for x in range(box_w)]
    if len(pixels) % 2:
        pixels.append(0)
    return {
        "char": stored_as,
        "bitmap": bytes((pixels[i] << 4) | pixels[i + 1] for i in range(0, len(pixels), 2)),
        "adv_w": round(font.getlength(advance_from) * 16),
        "box_w": box_w,
        "box_h": box_h,
        "ofs_x": left,
        "ofs_y": -bottom,
        "image": canvas,
    }


# Parts are rendered at this many times their size and then scaled down. FreeType hints each glyph on
# its own, which can move a part a pixel against the others when rendered at its final size; at this
# size those shifts are a small fraction of a final pixel, so the parts line up as in the vector icon.
SUPERSAMPLE = 8


def render_big(font_big, character, size):
    """The character drawn by render_canvas() at SUPERSAMPLE times the size."""
    image, _, _ = render_canvas(font_big, character, size * SUPERSAMPLE)
    return image


def grow(image, radius):
    """The white area of a black and white image, grown by radius pixels (a disc around every edge pixel)."""
    grown = image.copy()
    draw = ImageDraw.Draw(grown)
    pixels = image.load()
    width, height = image.size
    for y in range(1, height - 1):
        for x in range(1, width - 1):
            if pixels[x, y] and not (pixels[x - 1, y] and pixels[x + 1, y] and pixels[x, y - 1] and pixels[x, y + 1]):
                draw.ellipse((x - radius, y - radius, x + radius, y + radius), fill=255)
    return grown


def render_parts(part_font_path, size, layers, splits, units_per_em):
    """Every part glyph used by a layer, rendered at the given size, as {code point: glyph}."""
    font = ImageFont.truetype(part_font_path, size)
    font_big = ImageFont.truetype(part_font_path, size * SUPERSAMPLE)
    origin_x, baseline_y = size, 2 * size  # Where render_canvas() puts the pen, scaled down
    glyphs = {}
    cloud_masks = {}
    for icon_layers in layers.values():
        for part, code_point in icon_layers:
            if code_point in glyphs:
                continue
            if code_point in splits:
                split, whole, hole = splits[code_point]
                if hole not in cloud_masks:
                    # The cloud's shape: its hole grown by the width of its outline, plus half a final
                    # pixel so the outline's own anti-aliased edge stays inside it.
                    hole_image = render_big(font_big, chr(hole), size).point(lambda v: 255 if v >= 128 else 0)
                    cloud_masks[hole] = grow(hole_image, split.stroke * size * SUPERSAMPLE / units_per_em + SUPERSAMPLE / 2)
                mask = cloud_masks[hole] if split.inside else ImageChops.invert(cloud_masks[hole])
                big = ImageChops.multiply(render_big(font_big, chr(whole), size), mask)
                advance_from = chr(whole)
            else:
                big = render_big(font_big, chr(code_point), size)
                advance_from = chr(code_point)
            image = big.resize((3 * size, 3 * size), Image.Resampling.BOX)
            glyphs[code_point] = glyph_from_canvas(font, chr(code_point), image, origin_x, baseline_y, advance_from)
    return font, glyphs


def utf8_literal(code_point):
    return '"' + "".join(f"\\x{b:02X}" for b in chr(code_point).encode("utf-8")) + '"'


def write_header(path, layers):
    max_layers = max(len(icon_layers) for icon_layers in layers.values())
    out = [
        "// Generated by tools/gen_weather_icon_fonts.py. Do not edit.",
        "// The layers of each weather icon in font_weather_icons_72 and font_weather_icons_30, back to front.",
        "#pragma once",
        "#include <cstdint>",
        "",
        "enum class WeatherIconPart : uint8_t {",
        *[f"  {part}," for part in PARTS],
        "};",
        "",
        f"constexpr uint8_t WEATHER_ICON_MAX_LAYERS = {max_layers};",
        "",
        "struct WeatherIconLayer {",
        "  const char *glyph; // UTF-8 text that draws the part",
        "  WeatherIconPart part;",
        "};",
        "",
        "struct WeatherIconLayers {",
        "  char icon; // The letter the manager sends",
        "  uint8_t count;",
        "  WeatherIconLayer layers[WEATHER_ICON_MAX_LAYERS];",
        "};",
        "",
        "constexpr WeatherIconLayers WEATHER_ICONS[] = {",
    ]
    for icon, icon_layers in layers.items():
        entries = ", ".join(f"{{{utf8_literal(code_point)}, WeatherIconPart::{part}}}" for part, code_point in icon_layers)
        out.append(f"    {{'{icon}', {len(icon_layers)}, {{{entries}}}}},")
    out += ["};", ""]
    with open(path, "w") as f:
        f.write("\n".join(out))


def write_preview(path, rendered, layers):
    """A sheet with every icon as the panel draws it: white, and in colour."""
    columns = len(layers)
    sheet = Image.new("RGB", (columns * (SIZES[0] + 24) + 24, sum((size + 32) * 2 for size in SIZES) + 24), (0, 0, 0))
    draw = ImageDraw.Draw(sheet)
    y = 12
    for size in SIZES:
        _, glyphs = rendered[size]
        for coloured in (False, True):
            for column, (icon, icon_layers) in enumerate(layers.items()):
                x = 24 + column * (SIZES[0] + 24)
                for part, code_point in icon_layers:
                    image = glyphs[code_point]["image"]
                    # Same pen position for every layer, so they line up as they do on the panel.
                    crop = image.crop((size, size, 2 * size + size // 4, 2 * size + size // 4))
                    colour = PREVIEW_COLOURS[part] if coloured else (255, 255, 255)
                    sheet.paste(Image.new("RGB", crop.size, colour), (x, y), crop)
                draw.text((x, y + size + size // 4 + 2), icon, fill=(160, 160, 160))
            y += size + 32
    sheet.save(path)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--font", required=True, help="materialdesignicons-webfont.ttf")
    parser.add_argument("--fonts-dir", default=os.path.join(here, "..", "lib", "Pages", "fonts"))
    parser.add_argument("--header", default=os.path.join(here, "..", "lib", "Pages", "WeatherIconParts.hpp"))
    parser.add_argument("--preview", help="Also write a PNG with all icons, white and in colour")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        part_font_path = os.path.join(tmp, "weather_parts.ttf")
        layers, splits, units_per_em = build_part_font(args.font, part_font_path)
        rendered = {}
        for size in SIZES:
            font, glyphs = render_parts(part_font_path, size, layers, splits, units_per_em)
            rendered[size] = (font, glyphs)
            chars = sorted(chr(code_point) for code_point in glyphs)
            ordered = [glyphs[ord(c)] for c in chars]
            description = "weather icon parts, see tools/gen_weather_icon_fonts.py"
            name = f"font_weather_icons_{size}"
            write_font(font, os.path.basename(args.font), size, name, description, chars, ordered, os.path.join(args.fonts_dir, f"{name}.c"))
        write_header(args.header, layers)
        print(f"{args.header}: {len(layers)} icons")
        if args.preview:
            write_preview(args.preview, rendered, layers)
            print(f"{args.preview}: preview")


if __name__ == "__main__":
    main()
