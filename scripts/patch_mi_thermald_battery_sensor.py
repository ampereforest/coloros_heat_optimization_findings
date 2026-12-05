#!/usr/bin/env python3
"""v9.2: make mi_thermald's wired-charge limiter follow the battery temperature instead of the
skin VIRTUAL-SENSOR-FORMULA.

Target: /odm/etc/thermal-*.conf (dada HyperOS vendor; AES-128-CBC encrypted, key = IV = the ASCII
string "thermalopenssl.h", which mi_thermald itself uses via libcrypto EVP_aes_128_cbc).

Finding: the [*-MONITOR-BAT] and [*-SIC-BAT] sections drive thermal_message/charger_temp from the skin
virtual sensor, which weights cpu_therm at 0.512. A hot CPU alone (e.g. right after boot or a game)
therefore cuts the 90 W wired current to 4.5-6 A (wired_ctrl_limit 11/12) while the battery is cool.

Patch: in every conf that has those sections, switch `sensor` to `battery` and re-key the
trig/clr/target ladders on battery temperature (values below). Of the 87 thermal-*.conf on dada, 83
carry those sections (thermal-chg-only, -map-gl, -map-ind and -region-map do not).

Usage: patch_mi_thermald_battery_sensor.py <src_dir> <out_dir>
  Decrypts each thermal-*.conf with `openssl enc`, patches, re-encrypts, and writes only the changed
  confs to out_dir. Needs the openssl CLI.
"""
import re
import subprocess
import sys
from pathlib import Path

KEY = b"thermalopenssl.h".hex()
NEW = {
    "MONITOR-BAT": {"sensor": "battery",
                    "trig": "40000\t41000\t42000\t43000\t44000\t45000",
                    "clr": "39000\t40000\t41000\t42000\t43000\t44000",
                    "target": "500\t700\t1100\t1200\t1400\t1500"},
    "SIC-BAT": {"sensor": "battery",
                "trig": "15000\t39500\t41000\t42000\t43000\t44000\t45500\t46000\t46500",
                "clr": "14000\t39000\t40500\t41500\t42500\t43500\t45000\t45500\t46000",
                "target": "0\t40000\t41500\t42500\t43500\t44500\t45500\t46000\t46500"},
}


def crypt(data: bytes, decrypt: bool) -> bytes:
    cmd = ["openssl", "enc", "-aes-128-cbc", "-K", KEY, "-iv", KEY] + (["-d"] if decrypt else [])
    return subprocess.run(cmd, input=data, capture_output=True, check=True).stdout


def patch(text: str):
    out, cur, n = [], None, 0
    for line in text.split("\n"):
        m = re.match(r"^\[(.*)\]$", line)
        if m:
            cur = next((k for k in NEW if m.group(1) == k or m.group(1).endswith("-" + k)), None)
            n += cur is not None
        elif cur:
            key = line.split("\t", 1)[0]
            if key in NEW[cur]:
                line = key + "\t" + NEW[cur][key]
        out.append(line)
    return "\n".join(out), n


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    dst.mkdir(parents=True, exist_ok=True)
    changed = 0
    for conf in sorted(src.glob("thermal-*.conf")):
        try:
            plain = crypt(conf.read_bytes(), True).decode()
        except (subprocess.CalledProcessError, UnicodeDecodeError):
            print(f"{conf.name}: not decryptable with this key, skipped")
            continue
        new, n = patch(plain)
        if n == 0 or new == plain:
            continue
        (dst / conf.name).write_bytes(crypt(new.encode(), False))
        changed += 1
        print(f"{conf.name}: {n} section(s) patched")
    print(f"{changed} conf(s) written to {dst}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
