#!/usr/bin/env python3
"""test_benchreport_gebusy2.py - benchreport.py's gebusy2 reader on a made-up
log of two windows; exit 0 when every figure is as worked out by hand.

usage: python3 tools/test_benchreport_gebusy2.py
The log's lines are the forms gebusy_window (psp_ge.c, Sierra-III 9b73a794
:4514-4549) and the heartbeat print; each window's gebusy2 lines come before
its frameend: line, as psp_ge_frame_window builds them."""
import os, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import benchreport  # noqa: E402


def beat(g):
    return ("heartbeat: game time %d (30 ticks/s) | tick 10.0 ms avg, 12.0 max | frame 30.0 ms avg, 40.0 max, 20.0 fps"
            " | heap top 4000 KB" % g)


def window(frames, chunks, me, idle, wme, wge, phases, tick_kinds, kinds, busy):
    lines = ["gebusy2: the ME's chunks %.1f a frame, of %.1f; the GE idle in a list %.1f ms a frame; "
             "busy while the main CPU waited for the ME %.1f, for the GE %.1f ms a frame" % (me, chunks, idle, wme, wge),
             "gebusy2: the GE's busy time by the main CPU's phase, ms a frame: other %.1f, tick %.1f, drawing %.1f, "
             "frame end %.1f, before the ring %.1f" % phases,
             "gebusy2: the GE's busy time during the tick by kind, ms a frame:" +
             "".join(" %s %.2f;" % kv for kv in tick_kinds),
             "gebusy by kind, ms a frame:" + "".join(" %s %.1f;" % kv for kv in kinds),
             "frameend: %d frames; a frame: see-through flush 1.0 ms, cache write-back 0.1, waiting for the GE 2.0 (worst 3.0),"
             " swap 0.1, caches 0.1; display list 100 KB, 50 level draws, 1000 triangles, 20 see-through draws;"
             " GE busy %.1f ms a frame, 45.0%% of the clock (10 chunks, 2 finishes)" % (frames, busy)]
    return ["[t 1.0] " + lines[0]] + lines[1:]


LOG = [beat(690)] + \
    window(20, 10.0, 2.0, 1.0, 0.5, 1.5, (1.0, 2.0, 8.0, 0.5, 0.0), [("level", 0.5)],
           [("level", 5.0), ("models", 3.0), ("sprites (particles)", 0.4)], 15.0) + [beat(720)] + \
    window(30, 12.0, 4.0, 2.0, 1.0, 2.5, (2.0, 3.0, 9.0, 1.0, 0.0), [("level", 1.0), ("models", 0.5)],
           [("level", 7.0), ("sky", 1.0), ("level see-through (stencil bake)", 2.0)], 20.0) + [beat(750)]


def close(a, b):
    return a is not None and abs(a - b) < 1e-9


def main():
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "log.txt")
        with open(path, "w") as f:
            f.write("\n".join(LOG) + "\n")
        beats, ge, totals, gb = benchreport.read(path)
        if [(g[0], g[1]) for g in gb] != [(720, 20), (750, 30)]:
            fails.append("windows %r" % [(g[0], g[1]) for g in gb])
        if len(gb) == 2 and gb[0][2].get("kind level see-through (stencil bake)") is not None:
            fails.append("window 1 took window 2's kind")
        if len(gb) == 2 and gb[1][2].get("kind level see-through (stencil bake)") != 2.0:
            fails.append("a kind name with spaces and brackets: %r" % sorted(gb[1][2]))
        rows = benchreport.cover(gb, 690, 750, 750)
        # frame-weighted: (window 1 x 20 + window 2 x 30) / 50
        for key, want in (("me chunks", 3.2), ("chunks", 11.2), ("idle", 1.6), ("waited me", 0.8), ("waited ge", 2.1),
                          ("phase drawing", 8.6), ("phase tick", 2.6), ("kind level", 6.2), ("kind models", 1.2),
                          ("kind sky", 0.6), ("tick kind models", 0.3)):
            got = benchreport.gebusy2_cell(rows, key)
            if not close(got, want):
                fails.append("%s: %r, want %r" % (key, got, want))
        out = subprocess.run([sys.executable, os.path.join(HERE, "benchreport.py"), path, path, "--names", "A,B",
                              "--stretches", "w1:690-720,both:690-750"], capture_output=True, text=True)
        if out.returncode:
            fails.append("benchreport exit %d: %s" % (out.returncode, out.stderr[-400:]))
        for want in ("**gebusy2: w1 (690-720), frame-weighted**", "**gebusy2: both (690-750), frame-weighted**",
                     "| GE busy | 15.00 | 15.00 |", "| GE busy | 18.00 | 18.00 |", "| ME chunks a frame | 2.00 | 2.00 |",
                     "| ME chunks a frame | 3.20 | 3.20 |", "| GE busy by kind: level | 6.20 | 6.20 |",
                     "| GE busy by phase: drawing | 8.60 | 8.60 |"):
            if want not in out.stdout:
                fails.append("not printed: %s" % want)
        kinds = [l for l in out.stdout.split("**gebusy2: both")[-1].splitlines() if l.startswith("| GE busy by kind:")]
        if len(kinds) != 5 or not kinds[0].startswith("| GE busy by kind: level |"):
            fails.append("top 5 kinds: %r" % kinds)
    for f in fails:
        print("FAIL", f)
    print("test_benchreport_gebusy2: %s" % ("ok" if not fails else "%d failed" % len(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
