"""Icon of the button that hands 0.6x over to the Nothing camera app (MainActivity.ultraWideHandOffOnly()).

"0.6x" with the usual "opens elsewhere" mark (a box with an arrow leaving it) at the top right: it reads as "ultra wide, elsewhere",
not as a zoom level of Nitida. Writes res/drawable-*/nitida_ultra_wide.png. Run from the repository root.
"""
from PIL import Image, ImageDraw, ImageFont

RES = "app/src/main/res"
SIZES = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
WHITE = (242, 242, 242, 255)


def draw(px):
    s = 8  # supersampling
    n = px * s
    im = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    u = n / 48.0  # one dp of the 48 dp icon
    font = ImageFont.truetype(FONT, round(13.5 * u))
    d.text((21 * u, 30 * u), "0.6\u00d7", font=font, fill=WHITE, anchor="mm")
    # "opens elsewhere" mark at the top right: open box with an arrow leaving it
    w = round(2 * u)
    bx0, by0, bx1, by1 = 34 * u, 6 * u, 45 * u, 17 * u
    d.line((bx0, by0 + 3 * u, bx0, by1), fill=WHITE, width=w)
    d.line((bx0, by1, bx1, by1), fill=WHITE, width=w)
    d.line((bx1, by1, bx1, by0 + 6 * u), fill=WHITE, width=w)
    d.line((bx0, by0 + 3 * u, bx0 + 3 * u, by0 + 3 * u), fill=WHITE, width=w)
    ax0, ay0, ax1, ay1 = 39 * u, 12 * u, 46 * u, 3 * u
    d.line((ax0, ay0, ax1, ay1), fill=WHITE, width=w)
    d.line((ax1 - 5 * u, ay1, ax1, ay1), fill=WHITE, width=w)
    d.line((ax1, ay1, ax1, ay1 + 5 * u), fill=WHITE, width=w)
    return im.resize((px, px), Image.LANCZOS)


for dens, px in SIZES.items():
    draw(px).save(f"{RES}/drawable-{dens}/nitida_ultra_wide.png")
print("ok")
