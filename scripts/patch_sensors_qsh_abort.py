#!/usr/bin/env python3
"""v9.2: make the QSH sensors sub-HAL abort (and get restarted by init) when SEE never answers
the attribute queries, instead of publishing zero SEE sensors for the whole boot.

Target: /vendor/lib64/sensors.qsh.so from the dada HyperOS OS4.0.0.11 vendor (981,200 B).

Finding: on about 1 boot in 4, sensor_factory::retrieve_attributes() waits its fixed 3 s budget
(30 ms x 100 polls) and logs "timeout while waiting for attributes, pending = N". Then QSH registers
no SEE sensors (proximity, light, accel, gyro, mag, baro, ...). Only the 2 non-SEE sensors remain.
A longer budget (12 s) doesn't help: on bad boots SEE never answers, it isn't slow. A late
manual HAL restart recovers but takes system_server down with it.

Patch: replace the instruction right after that timeout log call with `bl abort@plt`. The HAL dies
*before* it registers with system_server; init restarts it and the second discovery succeeds.
Measured: 8/8 cold boots = 102 sensors. Recovery fired on 3 of 8 boots, with no soft reboot
(system_server started once per boot). Cost: +2-6 s to boot_completed on the recovered boots only.

    file offset 0x45f84:  80 82 02 91  (add x0, x20, #0xa0)  ->  17 d3 01 94  (bl abort@plt)

Usage: patch_sensors_qsh_abort.py <in sensors.qsh.so> <out sensors.qsh.so>
"""
import hashlib
import sys

STOCK_MD5 = "c621187dba5a1b0d60de6bcfd06c61e5"
PATCHED_MD5 = "399229542a298fdb6aec41e3703e8d90"
OFFSET = 0x45F84
OLD = bytes.fromhex("80820291")
NEW = bytes.fromhex("17d30194")


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    data = bytearray(open(sys.argv[1], "rb").read())
    md5 = hashlib.md5(data).hexdigest()
    if md5 == PATCHED_MD5:
        print("already patched")
        return 0
    if md5 != STOCK_MD5:
        print(f"refusing: md5 {md5} is not the known stock {STOCK_MD5}")
        return 1
    if data[OFFSET:OFFSET + 4] != OLD:
        print(f"refusing: bytes at {OFFSET:#x} are {data[OFFSET:OFFSET + 4].hex()}, expected {OLD.hex()}")
        return 1
    data[OFFSET:OFFSET + 4] = NEW
    out_md5 = hashlib.md5(data).hexdigest()
    if out_md5 != PATCHED_MD5:
        print(f"internal error: result md5 {out_md5} != {PATCHED_MD5}")
        return 1
    open(sys.argv[2], "wb").write(data)
    print(f"patched {sys.argv[2]} md5={out_md5}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
