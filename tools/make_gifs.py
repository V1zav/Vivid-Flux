"""Gifs of every clip and blow of Vela out of the pictures of game/tests/vela_gallery.gd, and a page with all of them.
   python tools/make_gifs.py <game/logs/gallery> <where to>        (needs Pillow)
A blow is shown twice: at its own speed, then every frame of it slowly. Gifs know hundredths of a second and
browsers no less than 2, so 60 frames a second become every second one at 3 hundredths (a tenth faster than real)."""
import json, sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

FONT = "C:/Windows/Fonts/segoeui.ttf"
FIGHTS = {
    "01_jab": ("Прямой", "ЛКМ"), "02_power_straight": ("Силовой прямой", "ЛКМ держать"), "03_lunge": ("Выпад (чужое движение)", "W + ЛКМ"),
    "04_uppercut": ("Апперкот", "S + ЛКМ"), "05_hook": ("Крюк", "A или D + ЛКМ"), "06_elbow": ("Локоть", "A или D + ЛКМ держать"),
    "07_push_kick": ("Толчковый пинок", "ПКМ"), "08_axe_kick": ("Пятка сверху (чужое движение)", "ПКМ держать"), "09_knee": ("Колено", "W + ПКМ"),
    "10_sweep": ("Подсечка (чужое движение)", "S + ПКМ"), "11_roundhouse": ("Круговой", "A или D + ПКМ"), "12_spinning_kick": ("Вертушка", "A или D + ПКМ держать"),
    "13_shove": ("Толчок", "F"), "19_backfist": ("Тыльной стороной", "после вертушки ЛКМ"), "20_back_kick": ("Удар назад", "после вертушки ПКМ"),
    "30_chain_jab_uppercut_kick_hook": ("Цепочка: прямой, апперкот, пинок, крюк", "ЛКМ, S + ЛКМ, ПКМ, A + ЛКМ"), "31_chain_knee_elbow": ("Цепочка: колено, локоть", "W + ПКМ, A + ЛКМ держать"),
    "40_block": ("Блок", "Q держать"), "41_parry": ("Парирование", "Q в момент удара"), "42_duck": ("Нырок", "Shift на месте"),
    "43_dodge_back": ("Уход назад", "S + Shift"), "44_dodge_side": ("Уход вбок", "D + Shift"), "45_dodge_into_jab": ("Рывок в прямой", "W + Shift + ЛКМ")}
TRIALS_OF = {"90_stance_trial": ("Проба: прыжком меняет стойку", "в игре этого ещё нет")}
BLOWS = {"jab": "Прямой", "cross": "Силовой прямой", "uppercut": "Апперкот", "hook": "Крюк", "elbow": "Локоть", "backfist": "Тыльной стороной", "knee": "Колено",
         "push_kick": "Толчковый пинок", "kick": "Круговой", "spin_kick": "Вертушка", "back_kick": "Удар назад", "shove": "Толчок"}
STANCE = {"fight": "Боевая стойка", "guard_down": "Опускает руки", "block": "Блок стоя", "block_hit": "Удар пришёл в блок", "block_run": "Блок на ходу",
          "parry": "Парирование", "parry_run": "Парирование на ходу", "duck": "Нырок"}
MOVES = {"walk": "Шаг", "jog": "Трусца", "run": "Бег", "sprint": "Быстрый бег", "dash": "Рывок", "stop": "Тормозит", "hop": "Прыжок на месте", "leap": "Прыжок с разбега",
         "land": "Приземление", "glide": "Скольжение"}
REST = {"idle": "Покой", "idle_look": "Осматривается", "idle_weight": "Переносит вес", "idle_stretch_arms": "Разминает руки", "idle_stretch_legs": "Разминает ноги"}
TRIALS = {"test_arms": "Проба: руки", "test_legs": "Проба: ноги", "test_trunk": "Проба: корпус", "test_head": "Проба: голова", "test_jiggle": "Проба: мягкие части"}


def title_of(name):
    """group, title, keys"""
    if name in FIGHTS: return ("1. Бой в игре: клавишами, по зверю", *FIGHTS[name])
    if name in TRIALS_OF: return ("0. Проба: обе стойки", *TRIALS_OF[name])
    for group, names in (("3. Стойка и защита", STANCE), ("4. Ходьба, бег, прыжки", MOVES), ("5. Покой", REST), ("6. Пробы суставов", TRIALS), ("2. Удары отдельно", BLOWS)):
        if name in names: return group, names[name], ""
    for tail, says in (("_step", "из расслабленной позы"), ("_run", "на бегу")):
        if name.endswith(tail): return "2. Удары отдельно", f"{BLOWS[name[:-len(tail)]]}, {says}", ""
    return "7. Прочее", name, ""


def make(folder, to):
    info = json.loads((folder / "info.json").read_text())
    group, title, keys = title_of(folder.name)
    every, n = info["every"], info["frames"]
    strike = info.get("strike")
    touch = info.get("touch", -1)
    if strike: touch = round(strike[1] * 60 / every)
    slow = every == 1 and group[0] in "0123"
    big, small = ImageFont.truetype(FONT, 20), ImageFont.truetype(FONT, 15)
    pictures = [Image.open(folder / f"{i:03d}.png").convert("RGB") for i in range(n)]
    def drawn(i, note):
        w, h = pictures[0].size
        im = Image.new("RGB", (w, h + 34), (18, 18, 24))
        im.paste(pictures[i], (0, 34))
        d = ImageDraw.Draw(im)
        d.text((8, 4), title, font=big, fill=(240, 240, 240))
        d.text((w - 8, 8), keys, font=small, fill=(255, 176, 96), anchor="ra")
        hit = 0 <= touch <= i <= touch + (3 if note else 5)
        d.text((8, h + 8), f"кадр {i * every} · {i * every / 60:.2f} с{note}" + (" · КАСАНИЕ" if hit else ""), font=small, fill=(255, 120, 90) if hit else (200, 200, 210))
        d.rectangle((0, h + 31, int(w * (i + 1) / n), h + 34), fill=(255, 176, 96))
        return im
    frames, waits = [], []
    step = 2 if every == 1 else 1
    for i in range(0, n, step):
        frames.append(drawn(i, ""))
        waits.append(3 if every < 4 else 7)
    if every == 1 and not slow: waits = [3] * len(waits)
    if slow:
        waits[-1] = 50
        for i in range(n):
            frames.append(drawn(i, " · медленно"))
            waits.append(7)
        waits[-1] = 70
    # one palette for all: else the colours swim from frame to frame
    some = frames[:: max(1, len(frames) // 8)]
    sheet = Image.new("RGB", (some[0].width, some[0].height * len(some)))
    for k, im in enumerate(some): sheet.paste(im, (0, k * im.height))
    palette = sheet.quantize(255, method=Image.Quantize.MEDIANCUT)
    ready = [im.quantize(palette=palette, dither=Image.Dither.NONE) for im in frames]
    out = to / f"{folder.name}.gif"
    ready[0].save(out, save_all=True, append_images=ready[1:], duration=[w * 10 for w in waits], loop=0, optimize=False, disposal=1)
    return group, title, keys, out.name, out.stat().st_size


if __name__ == "__main__":
    where, to = Path(sys.argv[1]), Path(sys.argv[2])
    to.mkdir(parents=True, exist_ok=True)
    folders = sorted(f for f in where.iterdir() if (f / "info.json").exists())
    with ProcessPoolExecutor(6) as pool: made = list(pool.map(make, folders, [to] * len(folders)))
    order = [*FIGHTS, *(b + t for b in BLOWS for t in ("", "_step", "_run")), *STANCE, *MOVES, *REST, *TRIALS]
    made.sort(key=lambda m: (m[0], order.index(m[3][:-4]) if m[3][:-4] in order else 999))
    page, last = [], None
    for group, title, keys, name, _ in made:
        if group != last: page.append(f"<h2>{group[3:]}</h2>"); last = group
        page.append(f'<figure><img loading="lazy" src="{name}" alt="{title}"><figcaption>{title}{" — " + keys if keys else ""} <small>{name}</small></figcaption></figure>')
    (to / "index.html").write_text('<!doctype html><html lang="ru"><meta charset="utf-8"><title>Движения Велы</title><style>body{background:#121218;color:#eee;font:16px "Segoe UI",sans-serif;margin:24px}'
        "figure{display:inline-block;width:min(560px,94vw);margin:0 16px 24px 0;vertical-align:top}img{width:100%;border-radius:6px}small{color:#888}h2{margin:32px 0 12px}</style>"
        f"<h1>Движения Велы: {len(made)}</h1>" + "\n".join(page), encoding="utf-8")
    print(len(made), "gifs,", round(sum(m[4] for m in made) / 1e6), "MB")
