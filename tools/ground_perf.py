"""What a debris_film.gd run cost: python tools/ground_perf.py <frames.csv|-> <vividflux.log>
Frame times, seconds until the heap lies still, main-thread calls over 3 ms, repeated work."""
import re, sys
from collections import Counter

frames, log = sys.argv[1], open(sys.argv[2], encoding="utf-8", errors="replace").read()
if frames != "-":
    rows = [l.split(",") for l in open(frames).read().split("\n")[2:] if l]
    ms = sorted(float(r[1]) for r in rows)
    awake = [float(r[0]) for r in rows if int(r[3]) > 0]
    print("frames %d avg %.1f p99 %.1f max %.1f | over 16.7 ms %d, over 33 ms %d | bodies at most %d | last movement %.1f of %.1f s" % (
        len(ms), sum(ms) / len(ms), ms[int(len(ms) * 0.99)], ms[-1], sum(m > 16.7 for m in ms), sum(m > 33 for m in ms),
        max(int(r[2]) for r in rows), awake[-1] if awake else 0, float(rows[-1][0])))
    print("awake every 5 s:", *[next((r[3] for r in rows if float(r[0]) >= s), "-") for s in range(5, int(float(rows[-1][0])) + 1, 5)])
slow = {}
for name, value in re.findall(r"\[SLOW-DEBRIS\] (?:pieces [\d.]+ ms: worst )?([a-z/ ]+?) (?:\d+ )?([\d.]+)", log):
    slow.setdefault(name, []).append(float(value))
for name, v in sorted(slow.items(), key=lambda x: -sum(x[1])):
    print("slow %-16s %4d times, worst %5.1f ms, together %6.0f ms" % (name, len(v), max(v), sum(v)))
driven = Counter(re.findall(r"\[DEBRIS\] (\d+) m3 driven", log))
print("driven %d (one size at most %d) | made room %d | cracked by landing %d | snapped %d | far shells %d | merged %d" % (
    sum(driven.values()), max(driven.values(), default=0), log.count("makes room"), len(re.findall(r"lands at .* cracks", log)),
    log.count("snaps into"), log.count("[FAR] shell of"), log.count("merge with the land")))
