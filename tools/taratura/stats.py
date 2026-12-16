"""Statistiche di luminanza di un'immagine (ppm/jpg) per confrontare Nitida con l'app del produttore."""
import sys
from PIL import Image
for f in sys.argv[1:]:
    L = Image.open(f).convert("L"); h = L.histogram(); t = sum(h)
    def p(q):
        c = 0
        for i, v in enumerate(h):
            c += v
            if c >= q * t: return i
    print(f"{f:28s} p1 {p(.01):3d} p10 {p(.1):3d} p50 {p(.5):3d} p90 {p(.9):3d} p99 {p(.99):3d} clip {100*sum(h[250:])/t:.2f}%")
