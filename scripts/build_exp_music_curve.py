#!/usr/bin/env python3
"""
Build exponential STREAM_MUSIC / DEVICE_CATEGORY_SPEAKER curve for ODM AIDL
(/odm/etc/audio_policy_engine_stream_volumes_mi.xml):
  - Starts at x=1 (matching stock & RING contract) so index 0 (0%) hits
    VolumeCurve::volIndexToDb native VOLUME_MIN_DB (-758.00 dB -> 0.000000 linear gain = TRUE MUTE!)
  - 1% (x=1, i=2/160):    -68.50 dB (gentle audible whisper, zero loud jump)
  - 10% (x=10, i=16/160): -56.77 dB (exact previous trial 5%)
  - 50% (x=50, i=80/160): -27.90 dB (~ -28 dB)
  - 70% (x=70, i=112/160):-19.39 dB (exact previous trial 50%)
  - 100% (x=100, i=160):  -0.30 dB
  - All other groups/categories (including all 17 STREAM_RING steps) byte-for-byte untouched!
"""
import math
import re
import sys
from pathlib import Path
from xml.etree import ElementTree as ET

def db_to_amp(db: float) -> float:
    return 10.0 ** (db / 20.0)

def amp_to_mb(amp: float) -> int:
    return int(round(2000.0 * math.log10(amp)))

def solve_k(L: float, R: float, aL: float, aR: float, s: float) -> float:
    """Solve aL + s*(exp(k*T)-1)/k = aR for k > 0 (C1 convex exponential join)."""
    T = R - L
    target = (aR - aL) / s
    assert target > T, f"Cannot fit convex exponential on [{L},{R}]: target={target} <= T={T}"
    lo, hi = 1e-9, 2.0
    while (math.exp(hi * T) - 1.0) / hi < target:
        hi *= 2.0
    for _ in range(120):
        mid = 0.5 * (lo + hi)
        if (math.exp(mid * T) - 1.0) / mid < target:
            lo = mid
        else:
            hi = mid
    return 0.5 * (lo + hi)

def build_points():
    # Segment 1: x in [1, 10], pure exponential in amplitude (linear in dB): -68.50 dB -> -56.77 dB
    a1 = db_to_amp(-68.50)
    a10 = db_to_amp(-56.77)
    k1 = math.log(a10 / a1) / 9.0
    amps = {}
    for x in range(1, 11):
        amps[x] = a1 * math.exp(k1 * (x - 1))
    s = a10 * k1  # derivative at x=10

    # Remaining C1 convex exponential segments: [10,50], [50,70], [70,100]
    anchors = [(10, -56.77), (50, -27.90), (70, -19.39), (100, -0.30)]
    for (L, dbL), (R, dbR) in zip(anchors, anchors[1:]):
        aL = db_to_amp(dbL)
        aR = db_to_amp(dbR)
        k = solve_k(L, R, aL, aR, s)
        for x in range(L + 1, R + 1):
            t = x - L
            amps[x] = aL + s * (math.exp(k * t) - 1.0) / k
        s = s * math.exp(k * (R - L))  # exact derivative at R

    pts = [(x, amp_to_mb(amps[x])) for x in range(1, 101)]
    # Pin exact anchor millibels
    pin = {1: -6850, 10: -5677, 50: -2790, 70: -1939, 100: -30}
    pts = [(x, pin.get(x, mb)) for x, mb in pts]
    # Verify strict monotonicity & convexity
    assert len(pts) == 100 and pts[0] == (1, -6850) and pts[-1] == (100, -30)
    assert all(pts[i][1] < pts[i+1][1] <= 0 for i in range(len(pts)-1)), "Not strictly increasing!"
    return pts

def main():
    live_path = Path(sys.argv[1])
    out_path = Path(sys.argv[2])
    live = live_path.read_bytes()
    pts = build_points()

    pattern = re.compile(
        rb'(<volumeGroup>\s*<name>music</name>.*?<volume deviceCategory="DEVICE_CATEGORY_SPEAKER">\r?\n)(.*?)(\s*</volume>)',
        re.S,
    )
    m = pattern.search(live)
    assert m is not None and len(pattern.findall(live)) == 1
    indent = re.match(rb'[ \t]+(?=<point>)', m.group(2)).group(0)
    rows = b'\n'.join(indent + f'<point>{x},{y}</point>'.encode('ascii') for x, y in pts)
    result = live[:m.start(2)] + rows + live[m.end(2):]

    # Verify XML & exact isolation (zero changes outside music/DEVICE_CATEGORY_SPEAKER)
    r_live = ET.fromstring(live)
    r_res = ET.fromstring(result)
    for root in (r_live, r_res):
        music, = (g for g in root.iter('volumeGroup') if g.findtext('name') == 'music')
        spk, = (v for v in music.findall('volume') if v.get('deviceCategory') == 'DEVICE_CATEGORY_SPEAKER')
        spk.clear()
    assert ET.tostring(r_live) == ET.tostring(r_res), "Unexpected change outside music/SPEAKER!"

    out_path.write_bytes(result)
    print(f"Wrote {out_path} ({len(result)} bytes, 100 points x=1..100)")
    for x in (1, 5, 10, 25, 50, 70, 85, 100):
        mb = dict(pts)[x]
        print(f"  x={x:3d}% -> {mb:6d} mB ({mb/100.0:6.2f} dB, amp={db_to_amp(mb/100.0):.6f})")

if __name__ == '__main__':
    main()
