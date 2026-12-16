# overcast app icon, pixel art in the style of the owner's Zelda icon pack (32x32 grid, no black outline: violet edge,
# thicker on the shadow side, mid-blue body, light-blue core, white rim glints, loose gold and blue sparkle pixels).
# The idea: the Song of Storms - a rain cloud with the Triforce as its crest, a gold note for the song, raining rupees.
# Run: python tools/icon/make-icon-pixel.py <outdir>   (needs Pillow). Writes icon_<n>.png and icon_512.png.
import sys
from PIL import Image

O, B, L, W, G, K = (107, 97, 255), (102, 161, 255), (142, 205, 230), (240, 239, 244), (250, 221, 162), (30, 30, 30)
N = 32

# --- the cloud, drawn by hand (fill only; the violet edge is grown around it, so the gaps between the puffs become
# violet lines where they overlap)
# '#' cloud, '-' a dip between two puffs (shaded with the body, drawn as a violet line)
CLOUD = [
    "..........####..........",
    "........########........",
    ".......##########.......",
    ".......##########..###..",
    "..###..##########-#####.",
    ".#####-##########-######",
    "######-#################",
    "########################",
    "########################",
    "########################",
    "########################",
    "########################",
    ".######################.",
]
CX, CY = 3, 9
body = {(CX + c, CY + r) for r, row in enumerate(CLOUD) for c, ch in enumerate(row) if ch in '#-'}
dips = {(CX + c, CY + r) for r, row in enumerate(CLOUD) for c, ch in enumerate(row) if ch == '-'}
fill = body
def F(x, y): return (x, y) in body
px = {}
for (x, y) in body:
    # two pixels of blue inside the edge (three on the shadow side), the light core up and to the right
    core = all(F(x + dx, y + dy) for dx, dy in [(-3, 0), (2, 0), (0, -2), (0, 3), (-3, 3), (2, -2), (-2, -2), (2, 2)])
    px[(x, y)] = L if core else B
for p in dips: px[p] = O
# violet edge: one pixel all round (8-neighbourhood), a second on the left and below (the shadow side)
ring = {(x + dx, y + dy) for (x, y) in body for dx in (-1, 0, 1) for dy in (-1, 0, 1)} - body
for p in ring: px[p] = O
for (x, y) in list(ring):
    for q in [(x - 1, y), (x, y + 1), (x - 1, y + 1)]:
        if q not in px and ((x + 1, y) in body or (x, y - 1) in body): px[q] = O
# white glints along the upper rims, inside the edge (as on the rupee and the shield)
for c, r in [(9, 1), (10, 1), (8, 2), (2, 5), (3, 5), (19, 4), (20, 4)]:
    px[(CX + c, CY + r)] = W

# light pixels on the outline itself, upper right (as on the triforce and the shield)
for c, r, col in [(14, -1, L), (16, 0, W), (23, 2, L), (24, 3, W), (24, 7, L)]:
    if (CX + c, CY + r) in px: px[(CX + c, CY + r)] = col

# --- the Triforce on the cloud, as the crest on the shield (gold, violet edge, the hollow middle left open)
TRI = [
    ".......G.......",
    "......GGG......",
    ".....GGGGG.....",
    "....GGGGGGG....",
    "...G.......G...",
    "..GGG.....GGG..",
    ".GGGGG...GGGGG.",
    "GGGGGGG.GGGGGGG",
]
tx, ty = CX + 5, CY + 4
tri = {(tx + c, ty + r) for r, row in enumerate(TRI) for c, ch in enumerate(row) if ch == 'G'}
def in_hull(x, y):   # inside the big triangle: the hollow middle stays the cloud's colour
    c, r = x - tx, y - ty
    return 0 <= r <= 7 and abs(c - 7) <= r + 0.5
for p in {(x + dx, y + dy) for (x, y) in tri for dx in (-1, 0, 1) for dy in (-1, 0, 1)} - tri:
    if not in_hull(*p): px[p] = O
for p in tri: px[p] = G
for c, r in [(7, 0), (6, 1), (3, 4), (2, 5), (11, 4), (10, 5)]: px[(tx + c, ty + r)] = W   # glints, upper left of each piece

# --- rain: falling rupees
RUPEE = [".O.", "OWO", "OLO", "OBO", ".O."]
for x, y in [(5, 25), (12, 27), (19, 25), (24, 27)]:
    for r, row in enumerate(RUPEE):
        for c, ch in enumerate(row):
            if ch != '.' and 0 <= y + r < N: px[(x + c, y + r)] = {'O': O, 'W': W, 'L': L, 'B': B}[ch]

# --- the song: a gold beamed note (gold fill, violet edge grown round it, like the triforce)
gold = set()
nx, ny = 20, 1
for c in range(2, 8): gold |= {(nx + c, ny), (nx + c, ny + 1)}           # beam
for r in range(0, 6): gold.add((nx + 2, ny + r))                         # stems
for r in range(0, 5): gold.add((nx + 7, ny + r))
gold |= {(nx + 0, ny + 5), (nx + 1, ny + 5), (nx + 2, ny + 5), (nx + 0, ny + 6), (nx + 1, ny + 6)}   # heads
gold |= {(nx + 5, ny + 4), (nx + 6, ny + 4), (nx + 7, ny + 4), (nx + 5, ny + 5), (nx + 6, ny + 5)}
nring = {(x + dx, y + dy) for (x, y) in gold for dx in (-1, 0, 1) for dy in (-1, 0, 1)} - gold
for p in nring: px[p] = O
for p in gold: px[p] = G
px[(nx + 3, ny)] = W                           # glints on the heads

# --- loose sparkles, as around the ocarina and the triforce
for p in [(4, 10), (28, 14), (3, 28), (17, 5), (30, 24)]: px[p] = G
for p in [(1, 19), (10, 6), (27, 20)]: px[p] = B

img = Image.new("RGBA", (N, N), (0, 0, 0, 0))
for (x, y), c in px.items():
    if 0 <= x < N and 0 <= y < N: img.putpixel((x, y), c + (255,))

out = sys.argv[1] if len(sys.argv) > 1 else "."
img.resize((512, 512), Image.NEAREST).save(f"{out}/icon_512.png")
for n in [256, 128, 96, 64, 48, 40, 32, 24, 20, 16]:
    if n % N == 0: im = img.resize((n, n), Image.NEAREST)            # whole multiples stay crisp
    else: im = img.resize((N * 8, N * 8), Image.NEAREST).resize((n, n), Image.BOX)
    im.save(f"{out}/icon_{n}.png")
print("ok")
