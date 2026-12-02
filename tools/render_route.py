"""Draws a route planned by explore-plan-cli over its layout as a PNG.

    python tools/render_route.py plans/live [--route f.json] [--out f.png]
                                 [--crop X0 Y0 X1 Y1] [--scale N] [--cells] [--no-route]

Floor is grey (lighter further from walls), the route runs from blue (first
leg) to red (last), stops are white dots, the start is a green ring.
Coordinates are location cells; --crop zooms into a region of them.
"""

from __future__ import annotations

import argparse
import colorsys
import json

from PIL import Image, ImageDraw


def read_floor(stem: str) -> tuple[dict, bytes]:
    with open(stem + ".json") as f:
        meta = json.load(f)
    with open(stem + ".walk", "rb") as f:
        return meta, f.read()


def draw_cells(d, route, px, meta, at, s, view) -> None:
    """The cover grid: each cell tinted by the stop that sees it (its centre
    inside the stop's planning square), the centre drawn as a dot (red when it
    stands on a wall), and each stop's planning square and target lines."""
    cb, cw, ch = route["cover_block"], route["cover_w"], route["cover_h"]
    reach = route["reachable"]
    plan_r = max(route["reach"] - 8, cb // 2)
    owner = {}
    for n, (_, _, targets) in enumerate(route["stops"]):
        for t in targets:
            owner[t] = n

    def inside(p):
        return view[0] <= p[0] < view[2] and view[1] <= p[1] < view[3]

    for c in range(cw * ch):
        cx, cy = c % cw, c // cw
        x, y = cx * cb, cy * cb
        if not (inside((x, y)) or inside((x + cb, y + cb))):
            continue
        if reach[c] != "1":
            continue
        n = owner.get(c)
        r, g, b = (255, 0, 255) if n is None else colorsys.hsv_to_rgb((n * 0.618) % 1, 0.7, 1.0)
        if n is not None:
            r, g, b = int(r * 255), int(g * 255), int(b * 255)
        a, bb = at((x, y)), at((x + cb, y + cb))
        d.rectangle((a[0], a[1], bb[0], bb[1]), outline=(r, g, b), width=1)
        mid = (x + cb // 2, y + cb // 2)
        wall = px[mid[0], mid[1]] == (16, 16, 20)
        m = at(mid)
        d.ellipse((m[0] - 2, m[1] - 2, m[0] + 2, m[1] + 2), fill=(255, 40, 40) if wall else (r, g, b))
    for n, (x, y, targets) in enumerate(route["stops"]):
        r, g, b = colorsys.hsv_to_rgb((n * 0.618) % 1, 0.7, 1.0)
        col = (int(r * 255), int(g * 255), int(b * 255))
        sx, sy = at((x, y))
        d.rectangle((sx - plan_r * s, sy - plan_r * s, sx + plan_r * s, sy + plan_r * s), outline=col, width=1)
        for t in targets:
            d.line([(sx, sy), at((t % cw * cb + cb // 2, t // cw * cb + cb // 2))], fill=col, width=1)
        d.text((sx + 5, sy - 12), str(n + 1), fill=(255, 255, 255))


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("stem")
    ap.add_argument("--route")
    ap.add_argument("--out")
    ap.add_argument("--crop", type=int, nargs=4, metavar=("X0", "Y0", "X1", "Y1"))
    ap.add_argument("--scale", type=int, default=1)
    ap.add_argument("--cells", action="store_true",
                    help="draw the cover grid, stop radii and what each stop targets")
    ap.add_argument("--no-route", action="store_true", help="leave out the legs")
    args = ap.parse_args()

    meta, packed = read_floor(args.stem)
    with open(args.route or args.stem + ".route.json") as f:
        route = json.load(f)
    w, h, stride, min_walk = meta["width"], meta["height"], meta["bytes_per_row"], meta["min_walk"]

    img = Image.new("RGB", (w, h), (16, 16, 20))
    px = img.load()
    cb, cw = route["cover_block"], route["cover_w"]
    reach = route["reachable"]
    for y in range(h):
        row = y * stride
        for x in range(w):
            b = packed[row + x // 2]
            n = b >> 4 if x & 1 else b & 0x0F
            if n >= min_walk:
                v = 50 + 14 * min(n, 5)
                if reach[(y // cb) * cw + x // cb] != "1":
                    v = 38  # floor no route can reach
                px[x, y] = (v, v, v + 6)

    x0, y0, x1, y1 = args.crop or (0, 0, w, h)
    if not args.crop:
        # Fit the floor.
        xs = [x for y in range(0, h, 4) for x in range(0, w, 4) if px[x, y] != (16, 16, 20)]
        ys = [y for y in range(0, h, 4) for x in range(0, w, 4) if px[x, y] != (16, 16, 20)]
        if xs:
            x0, x1, y0, y1 = max(0, min(xs) - 16), min(w, max(xs) + 16), max(0, min(ys) - 16), min(h, max(ys) + 16)
    s = args.scale
    img = img.crop((x0, y0, x1, y1)).resize(((x1 - x0) * s, (y1 - y0) * s), Image.NEAREST)
    d = ImageDraw.Draw(img)

    def at(p):
        return ((p[0] - x0) * s + s // 2, (p[1] - y0) * s + s // 2)

    legs = route["legs"]
    for i, leg in enumerate([] if args.no_route else legs):
        r, g, b = colorsys.hsv_to_rgb(0.62 * (1 - i / max(1, len(legs) - 1)), 0.9, 1.0)
        d.line([at(p) for p in leg["path"]], fill=(int(r * 255), int(g * 255), int(b * 255)),
               width=max(1, s))
    if args.cells:
        draw_cells(d, route, px, meta, at, s, (x0, y0, x1, y1))
    for i, (x, y, _) in enumerate(route["stops"]):
        cx, cy = at((x, y))
        d.ellipse((cx - 2 * s, cy - 2 * s, cx + 2 * s, cy + 2 * s), fill=(255, 255, 255))
    sx, sy = at(route["start"])
    d.ellipse((sx - 6 * s, sy - 6 * s, sx + 6 * s, sy + 6 * s), outline=(0, 255, 0), width=2)
    d.text((6, 6), f"{len(legs)} legs  {route['cells']:.0f} cells  {route['seconds']:.1f} s  "
           f"uncovered {route['uncovered']}", fill=(255, 255, 255))

    out = args.out or args.stem + ".route.png"
    img.save(out)
    print(f"{out}: {img.width}x{img.height}")


if __name__ == "__main__":
    main()
