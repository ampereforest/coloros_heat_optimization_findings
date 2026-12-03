#!/usr/bin/env python3
"""Repair the exact Batch-13 service.sh staging regression, without executing it."""

import argparse
import re
from pathlib import Path


def replace_once(script: str, old: str, new: str) -> str:
    if script.count(old) != 1:
        raise ValueError(f"expected one anchor: {old.splitlines()[0]}")
    return script.replace(old, new, 1)


def repair(script: str) -> str:
    bad = r'(?m)^fix_audio_hap_perms\n(?P<tunables>(?:  [^\n]+\n){5})  (?P<last>echo 180 > /proc/sys/walt/input_boost/powerkey_input_boost_ms 2>/dev/null \|\| true)\(\) \{\n'

    def replace(match: re.Match[str]) -> str:
        changes = match["tunables"] + '  ' + match["last"] + '\n'
        return f'''# Batch-13 settings; keep outside the hardware permission helper.
{changes}

# Fix late-created haptics, audio and Bluetooth nodes.
fix_audio_hap_perms() {{
'''

    if re.search(r'(?m)^fix_audio_hap_perms\(\)', script):
        raise ValueError("existing function definition; refusing to patch unknown input")
    fixed, count = re.subn(bad, replace, script)
    if count != 1 or fixed.count('fix_audio_hap_perms() {') != 1:
        raise ValueError("expected exactly one corrupted definition")
    if fixed.count('\nfix_audio_hap_perms\n') != 1 or '|| true() {' in fixed:
        raise ValueError("unexpected function definition/call structure")
    return fixed


def event_driven(script: str) -> str:
    """Use module-load barriers and a bounded blocking boot property wait."""
    script = replace_once(script, '''  w=0
  while [ $w -lt 15 ] && [ ! -c /dev/ttyHS0 ]; do
    sleep 0.2
    w=$((w + 1))
  done
''', '')
    script = replace_once(script, '''# Wait up to 8s for sun-mtp-snd-card to register /sys/kernel/snd_card/card_state
i=0
while [ $i -lt 16 ] && [ ! -e /sys/kernel/snd_card/card_state ]; do
  sleep 0.5
  i=$((i + 1))
done
fix_audio_hap_perms
''', '''# Group B's module-load barrier precedes ALSA and haptics permission setup.
fix_audio_hap_perms
''')
    script = replace_once(script, '''    chown system:audio /sys/kernel/snd_card/card_state 2>/dev/null || true
    chmod 0666 /sys/kernel/snd_card/card_state 2>/dev/null || true''', '''    chown system:audio /sys/kernel/snd_card/card_state &&
      chmod 0660 /sys/kernel/snd_card/card_state ||
      klog "Failed to set card_state owner/mode"''')
    begin = '    chown system:system /sys/class/qcom-haptics/* '
    end = '    chmod 0220 /sys/class/qcom-haptics/lra_calibration 2>/dev/null || true'
    if script.count(begin) != 1 or script.count(end) != 1:
        raise ValueError("unexpected haptics ACL block")
    i = script.index(begin)
    j = script.index(end, i) + len(end)
    script = script[:i] + '''    # Limit ownership changes to the vendor HAL's calibration controls.
    for node in fifo_vmax lra_frequency_hz lra_impedance mi_custom_vmax_ctrl mi_f0_ctrl mi_vmax_ctrl lra_calibration; do
      path=/sys/class/qcom-haptics/$node
      [ ! -e "$path" ] || chown system:system "$path" || klog "Failed to set owner on $node"
    done
    chmod 0220 /sys/class/qcom-haptics/lra_calibration 2>/dev/null || true''' + script[j:]
    script = replace_once(script, '''if [ -e /sys/kernel/snd_card/card_state ]; then
  stop vendor.audio-hal-aidl''', '''if [ "$(cat /sys/kernel/snd_card/card_state 2>/dev/null)" = "1" ] &&
   [ "$(stat -c '%a %u:%g' /sys/kernel/snd_card/card_state 2>/dev/null)" = "660 1000:1005" ]; then
  stop vendor.audio-hal-aidl''')
    script = replace_once(script, '''  klog "Audio & vibratorfeature HALs synced cleanly (card=$(cat /proc/asound/cards 2>/dev/null | head -n 1))"
fi''', '''  klog "Requested one-time audio and vibratorfeature reinitialization after card_state=1 and ACL verified"
else
  klog "Skipped HAL reinitialization: card_state not online with required ACL"
fi''')
    script = replace_once(script, '''  t=0
  while [ $t -lt 180 ] && [ "$(getprop sys.boot_completed)" != "1" ]; do
    sleep 0.5
    t=$((t + 1))
  done
''', '''  if [ "$(getprop sys.boot_completed)" != "1" ]; then
    /data/adb/ksu/bin/resetprop --wait --timeout 90 sys.boot_completed 0 || exit 0
    [ "$(getprop sys.boot_completed)" = "1" ] || exit 0
  fi
''')
    return script


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('original', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--event-driven', action='store_true')
    args = parser.parse_args()
    if args.original.resolve() == args.output.resolve():
        parser.error("use a different output path")
    script = repair(args.original.read_text())
    args.output.write_text(event_driven(script) if args.event_driven else script)


if __name__ == '__main__':
    main()
