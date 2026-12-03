# Batch 14 — Haptics boot repair

The Batch-13 overlay's `service.sh` had a malformed `fix_audio_hap_perms` definition. The stock Xiaomi HAL could not open ALSA `card_state` read-write as `system`, selected the predefined-effect path, and got `EVIOCSFF -22` for the stock RTP effect IDs. The failed requests produced neither a PMIC voltage write nor driver playback, despite returning Binder success.

Changing only the node owner to `system:audio`, keeping mode `0660`, and relaunching only Xiaomi's HAL restored the FIFO path in an A/B. The staged repair runs the permission helper after the module barrier, verifies `card_state=1` and the ACL before requesting a one-time HAL reinitialization, and does not change the kernel, proxy, stock waveform files, or call envelope. Raw register writes remain restricted. The repair generator reproduces the staged SHA-256 `96c9b1a76eac92672a03296150db34ae65c7eab520a2add14889c6796d981459` from the saved Batch-13 input.

| Test | PMIC sid 07 `VMAX_CFG` (`0xf048`) | Driver playback |
| --- | --- | --- |
| Broken boot, tagged framework requests | No writes | None |
| Repair A/B, tagged click | `0x57` (4,350 mV) | 1 enable |
| Repair A/B, synthetic ringtone usage | ≤`0x52` (4,100 mV) | 5 enables |
| Reboot, tagged click | `0x57` (4,350 mV) | 1 enable |
| Reboot, synthetic ringtone usage | ≤`0x42` (3,300 mV) | 5 enables |
| Gboard, ColorOS touch intensity 300 / 1200 / 2400 | `0x1c` / `0x3a` / `0x7b` (1,400 / 2,900 / 6,150 mV) | 1 enable per tap |
| Gboard at 2400, 10 touchscreen taps at ~90–100 ms intervals | `0x7b` per tap | 10 enables; 0 observed `rc=-16` |

The ColorOS control is `touch_stepless_vibration_intensity` via `linearmotor`, not the legacy `haptic_feedback_touch_intensity` key. The original device settings were restored. A framework click and a synthetic ringtone request are not a specific UI gesture, an incoming call, or proof of tactile quality. The tested generic Settings row and edge-back gesture navigated but did not trigger a traced effect. A real incoming call is still required to validate the 4,350 mV ceiling under the telephony path.
