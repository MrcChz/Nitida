"""Genera l'icona di Nitida: anello dot-matrix bianco su nero, punto rosso al centro (stile Nothing).
Uscite: drawable vettoriale per l'icona adattiva (API 26+), PNG legacy per mipmap-*, anteprima.
Uso: python3 tools/icon/make_icon.py  (dalla root del progetto)"""
import math, os
from PIL import Image, ImageDraw

RES = "app/src/main/res"
C = 54.0            # centro della tela adattiva 108x108 dp
PITCH = 4.6         # distanza fra punti lungo l'anello
DOT_R = 1.55
RINGS = (19.0, 23.8, 28.6)   # raggi degli anelli (zona sicura: raggio 33)
RED_R = 6.0
BG, FG, RED = "#0D0D0D", "#F2F2F2", "#D71921"

def dots():
    """Punti su cerchi concentrici, passo costante lungo ogni cerchio (anelli d'obiettivo)."""
    out = []
    for k, r in enumerate(RINGS):
        n = round(2 * math.pi * r / PITCH)
        for i in range(n):
            a = 2 * math.pi * (i + 0.5 * (k % 2)) / n
            out.append((C + r * math.cos(a), C + r * math.sin(a)))
    return out

def circle_path(x, y, r):
    return f"M{x - r:.2f},{y:.2f}a{r},{r} 0 1,0 {2*r},0a{r},{r} 0 1,0 {-2*r},0"

def write_vectors():
    white = "".join(circle_path(x, y, DOT_R) for x, y in dots())
    head = ('<?xml version="1.0" encoding="utf-8"?>\n<!-- generato da tools/icon/make_icon.py -->\n'
            '<vector xmlns:android="http://schemas.android.com/apk/res/android"\n'
            '    android:width="108dp" android:height="108dp"\n'
            '    android:viewportWidth="108" android:viewportHeight="108">\n')
    red = f'    <path android:fillColor="{RED}" android:pathData="{circle_path(C, C, RED_R)}"/>\n'
    with open(f"{RES}/drawable/ic_launcher_nitida_foreground.xml", "w") as f:
        f.write(head + f'    <path android:fillColor="{FG}" android:pathData="{white}"/>\n' + red + "</vector>\n")
    # monocromatico (icone a tema di Android 13): tutto in un colore, il sistema lo tinge
    with open(f"{RES}/drawable/ic_launcher_nitida_monochrome.xml", "w") as f:
        f.write(head + f'    <path android:fillColor="#FFFFFFFF" android:pathData="{white}{circle_path(C, C, RED_R)}"/>\n</vector>\n')

def render(size, shape="circle", full=False):
    """full=True: tela adattiva intera (108dp) senza maschera; altrimenti icona legacy col disegno ingrandito."""
    ss = 8
    S = size * ss
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    if full:
        scale, off = S / 108.0, 0.0
        d.rectangle([0, 0, S, S], fill=BG)
    else:
        # legacy: il cerchio pieno è la forma; il disegno (raggio 29+) occupa ~84% del diametro
        scale = S / 72.0; off = -18.0 * scale
        if shape == "circle":
            d.ellipse([0, 0, S - 1, S - 1], fill=BG)
        else:
            d.rounded_rectangle([0, 0, S - 1, S - 1], radius=S * 0.22, fill=BG)
    def dot(x, y, r, col):
        X, Y, R = x * scale + off, y * scale + off, r * scale
        d.ellipse([X - R, Y - R, X + R, Y + R], fill=col)
    for x, y in dots():
        dot(x, y, DOT_R, FG)
    dot(C, C, RED_R, RED)
    return img.resize((size, size), Image.LANCZOS)

if __name__ == "__main__":
    write_vectors()
    for dens, px in {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}.items():
        render(px).save(f"{RES}/mipmap-{dens}/ic_launcher.png")
    os.makedirs("tools/icon/out", exist_ok=True)
    render(512, "square").save("tools/icon/out/nitida-512.png")
    # anteprima: maschera tonda e squircle come le applica il launcher
    prev = Image.new("RGB", (900, 330), "#2a2a2a")
    full = render(432, full=True)
    for k, rad in enumerate([1.0, 0.3]):
        m = Image.new("L", (432, 432), 0)
        cut = 72  # 18dp per lato: il launcher mostra i 72dp centrali
        ImageDraw.Draw(m).rounded_rectangle([cut, cut, 432 - cut, 432 - cut], radius=int(288 * rad / 2), fill=255)
        tile = Image.new("RGB", (432, 432), "#2a2a2a"); tile.paste(full, (0, 0), m)
        prev.paste(tile.crop((cut, cut, 432 - cut, 432 - cut)), (15 + k * 300, 15))
    prev.paste(render(192), (640, 60), render(192))
    prev.save("tools/icon/out/preview.png")
    print(len(dots()), "punti")
