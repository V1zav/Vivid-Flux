"""Contact sheets of what game/tests/debris_film.gd filmed.

    python tools/film_sheet.py game/logs/film/undermine_soil [--step 0.2] [--view ab] [--from 0 --to 5]

One sheet = 20 frames, 4 across, time on every frame; events of the frame under it.
Writes sheet_<view>_<n>.jpg next to the frames.
"""
import argparse
import json
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ap = argparse.ArgumentParser()
ap.add_argument("dirs", nargs="+")
ap.add_argument("--step", type=float, default=0.1)
ap.add_argument("--view", default="ab")
ap.add_argument("--from", dest="t0", type=float, default=0.0)
ap.add_argument("--to", dest="t1", type=float, default=1e9)
ap.add_argument("--across", type=int, default=4)
ap.add_argument("--rows", type=int, default=5)
ap.add_argument("--width", type=int, default=480)
a = ap.parse_args()
font = ImageFont.truetype("arial.ttf", 17)

for d in map(Path, a.dirs):
    report = json.loads((d / "report.json").read_text(encoding="utf-8"))
    for old in d.glob("sheet_*.jpg"):
        old.unlink()
    rows = [r.split(",") for r in (d / "frames.csv").read_text().splitlines()[1:]]
    for view in a.view:
        shots, last = [], -1e9
        for f in sorted(d.glob(f"{view}_*.jpg")):
            t = int(f.stem[2:]) / 1000
            if a.t0 <= t <= a.t1 and t - last >= a.step - 0.02:
                shots.append((t, f))
                last = t
        per = a.across * a.rows
        h = a.width * 9 // 16
        for n in range(0, len(shots), per):
            part = shots[n:n + per]
            sheet = Image.new("RGB", (a.across * a.width, ((len(part) - 1) // a.across + 1) * h))
            draw = ImageDraw.Draw(sheet)
            for i, (t, f) in enumerate(part):
                x, y = i % a.across * a.width, i // a.across * h
                sheet.paste(Image.open(f).resize((a.width, h)), (x, y))
                row = min(rows, key=lambda r: abs(float(r[0]) - t))
                before = part[i - 1][0] if i else t - a.step
                what = [e[1] for e in report["events"] if before < e[0] <= t]
                short = {k: what.count(k) for k in what}
                text = f"{t:.1f}s  {row[3]}/{row[2]} awake  {float(row[4]):.0f} m/s"
                draw.rectangle((x, y, x + a.width - 2, y + 21), fill=(0, 0, 0))
                draw.text((x + 4, y + 1), text, font=font, fill=(255, 255, 255))
                if short:
                    line = "; ".join(k if c == 1 else f"{c}x {k}" for k, c in short.items())[:58]
                    draw.text((x + 4, y + h - 21), line, font=font, fill=(255, 230, 0), stroke_width=2, stroke_fill=(0, 0, 0))
            sheet.save(d / f"sheet_{view}_{n // per}.jpg", quality=85)
    print(d.name, "ok")
