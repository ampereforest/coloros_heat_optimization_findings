# v9.2 Findings — Boot Reclaim, Boot Heat, Sensor Stability, Per-Boot Tombstones & 90 W Charging (`dada` / SM8750)

Base: ColorOS 17 `PLZ110_17.0.1.200(CN01)` port on Xiaomi 15 (`dada`), HyperOS OS4.0.0.11 vendor, native `6.12.120-android16` kernel.
All numbers below come from cold-boot measurements on the device. A fix counts as verified only when the live result shows it.

## 1. `watermark_scale_factor` 20 was the boot direct-reclaim source (fix: `-ge 11`)

- **Measured:** `MemTotal` is 11.30 GB (12 GB part minus carve-outs), so QTI `init.kernel.post_boot-memory.sh` computes `RamSizeGB=11` and takes the **8 GB branch**. That branch writes `watermark_scale_factor` (65 stock, 20 with this repo's old patch) and overrides the AOSP `extra_free_kbytes.sh` value (**68**), which runs earlier.
- With wsf 20, the low/high watermarks are only 22/44 MB above min. The boot + unlock burst (6.06 GB read from UFS, ~75 `BOOT_COMPLETED` receivers in 9 s) then stalls in direct reclaim: **`allocstall_normal` 610 @158 s**.
- **Fix:** `patches/04-memory-vm-props/vendor_post_boot_memory_watermark.patch` (now the v9.2 patch) treats `RamSizeGB >= 11` as the 12 GB branch, so wsf stays at 68. Same cold-boot test: **`allocstall_normal` 0 until 57 s, 4 @59 s**.
- **Pitfall:** `write /proc/sys/vm/watermark_scale_factor` in a vendor `.rc` is SELinux-denied for `vendor_init` (`proc_watermark_scale_factor`), so it silently does nothing. Earlier README text that listed `vm.watermark_scale_factor = 50` from `init.cos17_dada_perf.rc` described a no-op. `cos17_thermal_once` v96b no longer writes wsf or swappiness at all.

## 2. Boot heat: hold the efficiency knee until CE unlock (`cos17_thermal_once` v96b)

- **Measured:** heat builds **before** `boot_completed`: `cpu-0-4-1` went 57.5 → 81.4 °C between 12.5 and 25.3 s. `mi_thermald`'s skin VIRTUAL-SENSOR-FORMULA weights `cpu_therm` at 0.512, so the boot CPU alone pushes "skin" past 40 °C and caps cpu6 at 1.40 GHz well into first use.
- **Fix (`src/daemons/cos17_thermal_once.c` v96b, prebuilt `vendor/bin/cos17_thermal_once`):** started once by the existing `cos17_dexopt.rc` on `sys.boot_completed=1`. It keeps the early-boot knee while the device is locked and restores full frequency on `sys.user.0.ce_available=true`. It waits with a futex-based property wait: no polling loop and no `service.sh`. It also plays one boot haptic tick (`IVibrator.perform(CLICK, LIGHT)`, 53 ms). The 6.6 driver's boot LRA calibration buzz is gone on the 6.12 `qcom-hv-haptics` port, so this replaces it.
- **SELinux:** `patches/07-v92-boot-stability/plat_sepolicy_cos17_thermal_once_v96b.cil` (6 allows). `secilc -N` rc 0. Exactly **one** new neverallow pair (`hal_vibrator.te:6`, our `hal_vibrator_service find`), counted in NEW_PAIRS.
- **Pitfall:** don't put `cos17_memkiller` into `hal_vibrator_client` / `halclientdomain`. Applied at runtime through KernelSU, that typeattribute edit lost every QSH sensor on the next boot.
- **Pitfall:** a binary bind-mounted from `/data` inherits `nosuid`. init's domain transition into it is then denied (`process2 nosuid_transition`), so the service silently never runs. Test from the real partition, or allow the transition only for the test.

## 3. Sensors: ~1 boot in 4 lost every SEE sensor (fix: QSH aborts instead of giving up)

- **Measured:** on bad boots, `dumpsys sensorservice` lists **2** hardware sensors instead of **102**. QSH discovery finishes, then `sensor_factory::retrieve_attributes()` hits its fixed 3 s budget (30 ms × 100) with `pending = 10`. It publishes no SEE sensors for the rest of the boot. This is pre-existing: the unmodified ROM failed 1 of 4 cold boots the same way.
- Rejected: 12 s budget (SEE never answers on bad boots: still 1 of 8 lost, boot_completed +7–9 s); deleting `sensors_list.txt` (still 1 of 10 lost, boot_completed +3–7 s); lifting the early CPU knee (still 2 of 8 lost). A late HAL restart recovers the sensors but restarts `system_server` (a soft reboot).
- **Fix:** `scripts/patch_sensors_qsh_abort.py`, a 4-byte patch at file offset `0x45f84` (`bl abort@plt` right after the timeout log). The sub-HAL aborts before it registers, and init restarts it. **8/8 cold boots = 102 sensors.** The recovery fired on 3 of 8 boots, and `system_server` started once per boot every time. Cost: +2–6 s to `boot_completed` on recovered boots only.

## 4. One `init` SIGABRT tombstone on every boot (fix: gate QTI DCC rc on `ro.debuggable`)

- **Measured:** every boot ~9.8 s: `init second_stage` child abort (`Service::Start` → `RunService` → `LogMessage` FATAL). The service is `dcc_dump-script-8750` from stock QTI `/vendor/etc/init/trace.debug-sun.rc`. Its `seclabel u:r:vendor-qti-testscripts:s0` doesn't exist in a user build's policy, so `setexeccon` fails in the forked child.
- **Fix:** `patches/07-v92-boot-stability/vendor_trace_debug_sun_rc.patch` adds `&& property:ro.debuggable=1` to both DCC triggers. The script never ran on user builds, so no function is lost. The rc is parsed before any module mount, so this can only be verified from a built image.

## 5. OPlus performance AIDL HAL crash-loop (fix: 5 vendor CIL rules)

- **Measured:** `/odm/bin/hw/vendor-oplus-hardware-performance-V1-service` aborted every ~5 s (`Check failed: status == STATUS_OK`). It runs as `hal_allocator_default`, and its `addService` was denied. `system_server` logged `Failed to get performance hal service`.
- **Fix:** `patches/07-v92-boot-stability/vendor_sepolicy_oplus_performance_hal.cil` (`add` for the HAL, `find` for `system_server`, `surfaceflinger`, `audioserver`, `platform_app`). After the boot-time policy load: service `running`, the interface is listed, and the HAL logs 0 AVCs. Applying the rules at runtime did not fix it; it took a boot.

## 6. 90 W wired charging capped by CPU heat, not battery heat (fix: battery-keyed `mi_thermald` confs)

- **Measured:** under "Full Speed", `wired_chg_curr` sat at 4.5–6 A (`wired_ctrl_limit` 11/12) with a cool battery. `mi_thermald` `[GL-NORMAL-MONITOR-BAT]` drives `thermal_message/charger_temp` from the skin virtual sensor, not from `battery`.
- The `/odm/etc/thermal-*.conf` scene files are AES-128-CBC encrypted with key = IV = `thermalopenssl.h` (the string `mi_thermald` itself passes to `EVP_aes_128_cbc`). A patched conf placed in `/data/vendor/thermal/config/` is loaded after a `mi_thermald` restart, which makes a live test easy.
- **Fix:** `scripts/patch_mi_thermald_battery_sensor.py` re-keys every `*-MONITOR-BAT` / `*-SIC-BAT` section on `sensor battery` (83 of 87 confs carry them). Live: GL-NORMAL MONITOR-BAT and SIC-BAT both use `battery`, 0 AVCs. A 90 W adapter run below 70 % SoC is still to be done.

## 7. Battery UI "Charging speed" row: re-signed system apps need two platform-side changes

Notes only. The APKs are vendor code and aren't published here.

- A re-signed `com.oplus.battery` (uid 1000) gets seinfo `default`, and zygote aborts its process (`seapp_context_lookup_internal: No match for app with uid 1000`). Fix: a scoped `<package name="com.oplus.battery"><seinfo value="platform"/>` entry under your signer in `system_ext_mac_permissions.xml`.
- Even then, `OplusBatteryService` crash-loops, because Oplus settings writes go through `com.oplus.appplatform`'s `SignatureCheckUtil` whitelist (`DEFAULT_OPLUS_APP_SIGNATURE_LIST`, 144 uppercase SHA-256 digests). Fix: one `ArrayList.add(<your cert digest>)` in its `<clinit>`. Re-sign `OplusAppPlatform.apk` with the same key and give it the same scoped `platform` mac_permissions entry.
- `COUIMenuPreference`'s flyout only attaches its touch/click listeners in `poplist/e.h(true)`. A custom preference that calls only `e.e(...)` + `e.j(...)` renders correctly but never opens. Call `e.g(true)` and `e.h(true)` on every bind.
- When testing APKs bind-mounted from `/data`, remount the bind `ro`. ArtService judges the APK location by its mount flags and fails `speed` compiles on an `rw` bind over a read-only partition.

## 8. Removed: Mi Wallet stack

`product/app/{Miwallet, MITSMClient, MINextpay, PaymentService, UPTsmService}` were removed. Standard NFC payments don't use them: the `WALLET` role and `nfc_payment_default_component` both point at Google Play services `TpHceService`, and `MITSMClient` registers only a transit-card reader activity. `NfcNci` has no dependency on them. The cert-based `canJoinSharedUserId` services patch stays and simply no longer matches anything.

## Still open (measured, not fixed)

- The unlock storm: ~75 app process starts in 9 s from `BOOT_COMPLETED` receivers is the remaining allocstall source.
- After unlock, `mi_thermald`'s skin `freq_qos` keeps a temperature-tracking cap (about 2.4 / 1.96 GHz while warm). It's left on purpose for the heat budget.
