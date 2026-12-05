# ColorOS 17 Thermal, Stability, Smoothness & Zero-Delay FCM Optimization Findings (`dada` / SM8750)

Reproducible root-cause analysis, verified unified `.patch` files, zero-polling C/C++/Java/smali sources, offset-verified AArch64 ELF patchers, prebuilt 16 KiB-aligned ARM64 runtime artifacts, and KMI-safe GKI kernel configs for eliminating thermal buildup, UI scroll/unlock stutter, `SurfaceFlinger` soft reboots, standby drain, and CN FCM push delays on **ColorOS 17** ported to **Xiaomi 15 (`dada`, Snapdragon 8 Elite / SM8750)**.

> **Complete Standalone ROM Mod Collection:** For all non-thermal ROM mods (eSIM, Camera, HDR/Display, GPU/ANGLE, OpenAlive, OSee, Circle to Search, SystemUI/Settings patches, custom signing pipeline, and Titanium Browser integration), see [`ampereforest/ColorOS-V6-Standalone-Mods`](https://github.com/ampereforest/ColorOS-V6-Standalone-Mods).

---

## Exact Target Base Port

| Attribute | Value |
| :--- | :--- |
| **Target Device** | Xiaomi 15 (`dada`, Qualcomm SM8750 / `sun`, 12 GB RAM, BOLED 1–120 Hz LTPO) |
| **Ported OS Base** | **ColorOS 17 V6 CN — `PLZ110_17.0.1.200(CN01)`** (upgraded from `PLZ110_17.0.0.107(CN01)`, Android 17 / API 37) |
| **Vendor / ODM Hardware Base** | Xiaomi 15 Stock HyperOS `OS4.0.0.11.XOCMIXM` (`vendor` / `odm` HALs & firmware) |
| **Optimization Build Milestone** | **`v9.0`** (`PLZ110_17.0.1.200(CN01)` base upgrade + ART boot-image fix + boot-efficiency knee + WFD Cast fix + Premium Haptics v3; builds on rootless `v7.3.1` foundation) |
| **Companion GKI Kernel** | **`6.6.118-android15-wild-trsy` (`r24`)** ([`ampereforest/GKI_KernelSU_SUSFS`](https://github.com/ampereforest/GKI_KernelSU_SUSFS/releases/tag/r24)) |

> **Important for Porters:** Every unified `.patch` file under [`patches/`](patches/) is generated directly against the exact base V6 `super.img` partitions and verified via `patch --dry-run` + output hash verification against our final `v7.3.1` build. Every ELF patcher under [`scripts/`](scripts/) verifies ELF headers and exact original instruction words before modifying a single byte.

---

## Architectural Principles

Every optimization in this repository obeys five strict engineering rules:

1. **Zero Clock-Capping / Zero Performance Loss:** Never lower `scaling_max_freq` on CPU clusters (`3.53 GHz` Oryon-M / `4.32 GHz` Oryon-L Prime) or Adreno GPU (`1,100 MHz`). Heat is eliminated by removing *wasted work* (polling loops, `QtiImsExtConnector` bind storms, `SCHEDBOOST=2` scroll spikes, 5G TCP retransmit locks, SELinux AVC storms, runaway thermal overrides, and `kswapd0` thrashing), never by handicapping peak performance.
2. **100% Rootless Architecture:** Every init trigger, property override, SELinux CIL rule, Nyako native hook (`overlay.so`, `libNyako_hook_ltpofix.so`, `libNyako_hook_fcmsys.so`, `libNyako_hook_fcmbatt.so`), smali guard (`ims-ext-common.jar`, `fod-bridge.jar`), and pure-C one-shot helper bakes directly into `super.img` with **zero root / zero Magisk / zero KernelSU / zero LSPosed runtime dependency**.
3. **Zero Polling Loops:** Every custom daemon (`hdrpeakd`, `overlay.so`, `ltpofix_plugin.cpp`, `xmvibproxy_v2`, `cos17_thermal_once`, `cos17_dexopt_once`, `cos17_memkiller_ctl`) is either strictly **one-shot** or **kernel futex / AIDL / `CLOCK_MONOTONIC` condvar event-driven** (`0.000%` idle CPU).
4. **Zero Destructive Debloat:** No user-facing ColorOS apps or features are deleted. Background CN telemetry is contained non-destructively via Android 15 kernel eBPF (`FIREWALL_CHAIN_OEM_DENY_3`), per-package/UID `appops`, and `/system/etc/hosts` sinkholing, while keeping `com.heytap.market` (App Market, 100% unrestricted), `com.heytap.mydevices` (Bluetooth UI), Gallery Editor + AI (`com.oplus.aiunit` / `com.oplus.deepthinker`), OpenEUICC eSIM, OShare, Titanium Browser, 1–120 Hz LTPO, 3200-nit HDR, and O-Haptics fully intact.
5. **Strict Enforcing SELinux Hygiene:** Zero DirtySepolicy rules, zero `*qemu*` properties, zero `execmem` (`libnyako_core.so` 256 KiB file-backed COW pool), `0` new SELinux AVCs at boot/runtime, 16 KiB ELF `PT_LOAD` alignment across all compiled binaries/libraries, and `secilc -N` **`NEW_PAIRS=0`**.

---


### `v9.0` (`PLZ110_17.0.1.200(CN01)`) Highlights
- **ART Boot-Image (`boot-framework.oat` `imageless`) Fix:** Stripped 336 stale prebuilt `boot-*` images from `/system/framework/{,arm,arm64}/` + 4-byte `zipalign`ed patched framework JARs so `odsign` generates unified `boot.{art,oat,vdex}` (`0` `imageless` errors, `106 MB` `SystemUI` + `15.7 MB` `SystemUIPlugin` `speed` AOT).
- **Boot-Efficiency Knee (`init.cos17_dada_perf.rc`):** Temporary `1.78 / 1.95 GHz` boot knee (`early-fs` / `post-fs-data`) uncapped to full `3.53 / 4.32 GHz` at `boot_completed=1` (`22.4 s` boot, **`+0.5 °C` battery ΔT**).
- **WFD / Oplus Cast Fix (`Android 17`):** `persist.oplus.wfd.on=1`, `persist.vendor.setWFDInfo.R2=1`, and `com.qualcomm.wfd.service` `ACCESS_LOCAL_NETWORK` pre-grant (`configs/default-permissions-cos17-dada.xml` + `cos17_thermal_once` v11 `HYGIENE_VER=91`).
- **Premium Haptics v3 (`src/haptics/xmvibproxy_v3.cpp`):** Native Xiaomi factory `/odm/firmware/*_P_RTP.bin` waveforms across all 3 `Settings` Haptics Styles with smooth convex `powf(u, 1.35f)` scaling (`1,140 -> 5,022 mV`, `0` `rc=-16 EBUSY`).
- **Hardware LTPO & Display Refresh Rate (`overlay.so` v6.2 + `libNyako_hook_ltpofix.so` v9 + `scripts/build_settings_taro_v5.py`):**
  - **Native COUI `90 Hz` / `120 Hz` Drop-Down in BOTH `Auto-select` & `High`:** Exposes authentic `COUIMenuPreference` / `COUIPopupListWindow` (`120 Hz`, `90 Hz`; zero `60 Hz`) + `Supported apps` in both `Auto-select` (`rateMode=0`) and `High` (`rateMode=3`), hidden cleanly in `Standard` (`rateMode=2`). Overriding `RefreshRateMenuPreference.callChangeListener()` ensures `90 Hz` selection persists `choice_mode_rate=90` and locks SurfaceFlinger to native **`90.0 Hz`** (`sfModeId=6`, `baseModeId=3`) even when third-party LSPosed modules hook `ScreenRefreshRateFragment`.
  - **Per-App `Supported apps` `60 Hz -> 1 Hz` LTPO Override:** Toggling an app OFF writes `2-2-0-2-0` across all modes, strictly caps active scrolling at **`60.00 Hz`** (`sfModeId=7`), steps to `30 Hz` during 30 fps video playback, and drops cleanly to **`1 Hz` hardware LTPO** (`sfModeId=3`, `group=24641792`, `sf_idle=1`) when static/paused.
  - **`ONextBox` System-Side `1 Hz` LTPO (Zero App Edits):** Wakes cleanly to `120 Hz` on touch and steps down to **`1 Hz` hardware LTPO** (`sfModeId=3`, `sf_idle=1`, `0–2%` flat idle CPU) via `LtpoFixHooks` v9 + `overlay.so` v6.2 without touching the app APK.

See [`docs/ROOT-CAUSES.md`](docs/ROOT-CAUSES.md#9-v90-plz110_1701200cn01-art-boot-image-fix-reboot-thermal-knee-wfd-cast--premium-haptics-v3) and [`docs/BENCHMARKS-AND-TELEMETRY.md`](docs/BENCHMARKS-AND-TELEMETRY.md#8-v90-plz110_1701200cn01-art-boot-image-reboot-thermal-dual-scenario-systemui--haptics-v3-telemetry) for full root-cause analysis and telemetry tables.

## Key Benchmark Summary (`BEFORE` vs. `AFTER` on Bare Device, Zero External Fan)

| Test Scenario / Metric | Before (Base ColorOS 17 V6 / Pre-`v7.3.1`) | After (`v7.3.1` Rootless + `wild-trsy r24`) | Delta |
| :--- | :---: | :---: | :---: |
| **Settled Screen-OFF `Asleep` CPU Busy (Pure Non-Root)** | `~10–15%` base / `3.1–3.3%` (`v7.3`) | **`0.79%`** (`99.21%` idle!) | **`-75%` vs `v7.3`** |
| **Unplugged Dual-SIM Idle Current (LTE + AOD Dozing)** | `~350–850 mA` (`3.3–3.9 W`) | **`63 – 72 mA`** (`~0.25 W`) | **`-93%`** |
| **`QtiImsExtConnector` Failed Bind Storm (`34 min`)** | `11,734` hits (`~6–10` Binder IPCs/s) | **`0` hits** (`imsdaemon` 5G/VoLTE intact) | **`-100%`** |
| **Light Active 5G (180s HTTPS + 120 Hz Scroll) — Battery** | `39.0 – 40.0 °C` (`pa_therm0 58.7 °C`) | **`37.2 °C`** (`+0.0 °C` rise, `pa 40.8–41.5 °C`) | **`-17.2 °C` PA** |
| **Simple 120 Hz Scrolling — CPU Die / Jank / `p99`** | `63.7 °C` (`policy0=2.4 GHz`, `sb=2`) | **`47.8 °C`** (`0.23%` jank, **`p99 = 12 ms`**, `sb=0`) | **`-13.9 °C` CPU** |
| **Smart Sidebar -> `"All"` — CPU Die / Jank / `p99`** | `63.3 °C` (`verify`, `p0=1.78–2.4 GHz`) | **`47.8–49.8 °C`** (`speed` AOT, `1.63%` legacy, `p99=22 ms`) | **`-13.5 °C` CPU** |
| **Interactive SystemUI (QS -> Notif -> Expand -> Dismiss)** | `4.98–9.30%` jank (`p99=61–81 ms`, `run-from-apk`) | **`1.95%` jank** (`p99=46 ms`, `101 MB` `speed` `.odex`, `5/5` `120 Hz`) | **`-61%` jank** |
| **Post-Unlock Zygote `Slow operation` Fork Stalls** | `122` stalls (`2.3–2.6 s` each) | **`0` stalls** (`nyako_avc = 0`, `64/64` RX pool free) | **`-100%`** |
| **`SurfaceFlinger` Doze / AOD / 60 Hz `SIGABRT` Soft Reboots** | Deterministic crash on Doze/60 Hz | **`0` restarts** (`10/10` AOD + `5/5` torture + `3/3` reboots) | **`-100%`** |
| **Rootless Deep-Doze FCM Push Wake (Force-Stopped App)** | Blocked / delayed by CN GMS & Hans | **`+3 ms` flag rewrite / `+18 ms` cold wake** (`:5228 ESTAB`) | **Zero-delay** |
| **`kswapd0` Reclaim Thrashing (`swappiness=60`, `wsf=20`; superseded in v9.2 by wsf 68, see [`docs/V92-FINDINGS.md`](docs/V92-FINDINGS.md))** | `20.72 s` / `1.74M` boot swap-outs (`swappiness=100`) | **`0` ticks settled** (`pgscan=0`, `pswpout=0`) | **`-100%`** |
| **240s 120 Hz Light Usage — `CPU0` `NET_RX` Softirqs** | `8,102` (`rmnet=3d`, `rmnet_ipa0=02/00`) | **`798`** (`rps_cpus=3c` on `rmnet_ipa0`/`rmnet_data`/`rndis0`/`wlan*`) | **`-90.2%`** |
| **`oplus-color-mode-sync` (70-min settled)** | `8,854` jiffies (`2 Hz` fork) | **`0` jiffies** (kernel futex sleep) | **`-100%`** |
| **`libcameraopt.so` SELinux AVCs (30 min)** | `21,163+` denials | **`0` denials** (`0` `audit_lost`) | **`-100%`** |
| **HDR Peak (`hdrpeakd`) & Hardware 1–120 Hz LTPO Idle CPU** | `10.8%` / `~4–6%` (`memfd` poll) | **`0.000%`** (`hdrpeakd`) / **`0.06%`** (`overlay.so` v4.1) | **`-98–100%`** |
| **4K60 H.264 Browser Video — SF CPU / Power / CWB** | `251j` / `3,819 mW` / `39` CWB (`200 ms`) | **`44j` (`-82.5%`) / `2,618 mW` (`-31.4%`) / `8` CWB (`1000 ms`)** | **`-1,201 mW`** |
| **GKI Kernel KMI/ABI Drift (`android15-6.6`)** | Stock baseline (`9,317` symbols) | **`0` symbols differ** (`wq_power_efficient=Y`, `rcu_lazy=Y`) | **100% KMI-safe** |

Full raw tables and measurement methodology are documented in [`docs/BENCHMARKS-AND-TELEMETRY.md`](docs/BENCHMARKS-AND-TELEMETRY.md).

---

## Repository Layout

```text
.
├── README.md
├── docs/
│   ├── ROOT-CAUSES.md                         # Forensic analysis of all categories + Thermal Boomerang pitfalls
│   ├── V92-FINDINGS.md                        # v9.2: wsf 68 fix, boot knee + tick, QSH sensor recovery, DCC tombstone, perf HAL, 90 W battery-keyed thermal
│   ├── BENCHMARKS-AND-TELEMETRY.md            # Complete BEFORE vs. AFTER telemetry (Pass 1–3 & v7.1 -> v7.3.1)
│   └── KERNEL-GKI-TWEAKS.md                   # android15-6.6 KMI-safe power tweaks & runtime verification guide
├── prebuilt/                                  # Ready-to-deploy 16 KiB-aligned ARM64 binaries & Nyako hooks (see prebuilt/README.md)
│   ├── README.md
│   ├── SHA256SUMS / MD5SUMS
│   ├── system/etc/mifod/fod-bridge.jar
│   ├── system/lib64/{libnyako_core.so,overlay.so,libNyako_hook_ltpofix.so,libNyako_hook_fcmsys.so,libNyako_hook_fcmbatt.so}
│   └── vendor/bin/{cos17_thermal_once,cos17_dexopt_once,cos17_memkiller_ctl,hdrpeakd,xtouch_tune,hw/xmvibproxy}
├── patches/
│   ├── 01-thermal-perf/                       # PerfBreak neutralization, v7.3.1 perfboostsconfig, perfconfigstore, sys_thermal_config, thermallevel_to_fps
│   ├── 02-display-ltpo-cwb/                   # CWB 1000ms throttle, ALS always-on off, UniRender off, ltpo_overlay.rc, hdrblfollow.rc disable
│   ├── 03-telephony-wifi-rps/                 # 4G/5G Fast Dormancy (0x1AA708), 31-domain CN hosts sinkhole, netd.rc, init.oplus.debug.rc, midasd/ostats*/odm/wpa_supplicant RCs, build.prop hygiene, WCNSS_qcom_cfg, complete SELinux CIL/contexts/nyako patches
│   ├── 04-memory-vm-props/                    # post_boot RamSizeGB>=11 -> 12 GB branch (wsf 68, v9.2), complete system & vendor build.prop patches
│   ├── 05-kernel-gki-defconfig/               # thermal-efficiency.fragment, GitHub Action, build.yml hook patch
│   ├── 06-stability-fcm-ims/                  # v7.3.1 QtiImsExtConnector.smali, MiFodBridge.smali, dual cn.google.services removals, DeviceIdle GMS whitelist
│   └── 07-v92-boot-stability/                 # v9.2 DCC rc ro.debuggable gate, cos17_thermal_once v96b CIL, OPlus perf HAL vendor CIL
├── src/
│   ├── daemons/                               # cos17_thermal_once.c (v96b), cos17_dexopt_once.c (v2), cos17_memkiller_ctl.c, hdrpeakd.cpp, xtouch_tune.c, build_ndk.sh
│   ├── fcm/                                   # fcm_plugin.cpp, java/com/nyako/fcm/FcmHooks.java, build_fcm.sh
│   ├── haptics/                               # xmvibproxy_v2.cpp
│   ├── init/                                  # init.cos17_dada_perf.rc, cos17_daemons.rc (swappiness 60), cos17_dexopt.rc, hdrpeak.rc, ltpo_overlay.rc
│   ├── ltpo/                                  # overlay.cpp (v4.1), ltpofix_plugin.cpp (v8), embed_dex.S, Java LtpoFixHooks (v8.1)/PanelSafety/PointerMonitor
│   ├── nyako/                                 # nyako_noexec_stub.c (Step A zero-execmem COW pool), nyako_scope_filter.c (Step B 17-scope fast-path)
│   └── ui/                                    # VideoBlurSuppressionController.java
└── scripts/
    ├── patch_color_mode_sync.py               # Offset-verified ELF patcher: eliminate 2 Hz settings fork storm
    ├── patch_libnyako_core.py                 # Step A offset-verified ELF patcher: zero-execmem 256 KiB PT_LOAD[4] COW pool
    ├── patch_libnyako_scope.py                # Step B offset-verified ELF patcher: 17-scope fast-path + UID-0 chmod + fsetxattr=0
    ├── patch_libopex.py                       # Offset-verified ELF patcher: libopex.so static opex bypass
    ├── patch_pass2_culprits.py                # Offset-verified ELF patcher: libcameraopt, citsensorservice, libatlasservice, horae
    ├── patch_sensors_qsh_cct.py               # Offset-verified ELF patcher: sensors.qsh.so 0x1fa2672 -> 0x1fa2692
    ├── patch_sensors_qsh_abort.py             # v9.2 md5-guarded 4-byte patch: QSH aborts on SEE attribute timeout (102/102 sensors every boot)
    ├── patch_mi_thermald_battery_sensor.py    # v9.2 decrypt/patch/encrypt odm thermal-*.conf: charge limiter keyed on battery temp
    └── patch_surfaceflinger_renderintent.py   # Offset-verified ELF patcher: SurfaceFlinger RenderIntent translation
```

---

## How Porters Apply These Fixes

### 1. Apply Unified Config, XML, Init, Property & SELinux Patches (`patches/`)
From the root of your unpacked ROM tree (containing `system/`, `system_ext/`, `product/`, `my_product/`, `my_region/`, `my_stock/`, `vendor/`, `odm/`):

```bash
# 01 — Thermal HAL & Perf Moderation (v7.3.1: zero scroll SCHEDBOOST=2, zero GPU 680 MHz floor, zero max-clock caps)
patch -p1 < patches/01-thermal-perf/vendor_thermalbreakboostconfig.patch
cp patches/01-thermal-perf/odm_thermalbreakboostconfig.xml odm/etc/thermalbreakboostconfig.xml
patch -p1 < patches/01-thermal-perf/vendor_perfboostsconfig.patch
patch -p1 < patches/01-thermal-perf/vendor_perfconfigstore.patch
patch -p1 < patches/01-thermal-perf/odm_sys_thermal_config.patch
patch -p1 < patches/01-thermal-perf/my_stock_sys_thermal_config.patch
patch -p1 < patches/01-thermal-perf/vendor_thermallevel_to_fps.patch

# 02 — Display, LTPO, UniRender & CWB
patch -p1 < patches/02-display-ltpo-cwb/my_product_display_brightness_als.patch
patch -p1 < patches/02-display-ltpo-cwb/my_product_unirender_disable.patch
patch -p1 < patches/02-display-ltpo-cwb/system_ltpo_overlay_rc.patch
patch -p1 < patches/02-display-ltpo-cwb/vendor_hdrblfollow_rc.patch

# 03 — Active 5G Fast Dormancy, CN Sinkhole, Wi-Fi Offload, Init & SELinux Hygiene
patch -p1 < patches/03-telephony-wifi-rps/vendor_dpm_fast_dormancy.patch
patch -p1 < patches/03-telephony-wifi-rps/system_ext_dpm_fast_dormancy.patch
patch -p1 < patches/03-telephony-wifi-rps/system_hosts_cn_telemetry_sinkhole.patch
patch -p1 < patches/03-telephony-wifi-rps/vendor_wcnss_qcom_cfg.patch
patch -p1 < patches/03-telephony-wifi-rps/vendor_wpa_supplicant_rc.patch
patch -p1 < patches/03-telephony-wifi-rps/system_init_rc_hygiene.patch
patch -p1 < patches/03-telephony-wifi-rps/system_netd_oplus_dnsproxyd.patch
patch -p1 < patches/03-telephony-wifi-rps/system_plat_file_contexts_dnsproxyd.patch
patch -p1 < patches/03-telephony-wifi-rps/system_plat_property_contexts.patch
patch -p1 < patches/03-telephony-wifi-rps/system_nyako_cil.patch
patch -p1 < patches/03-telephony-wifi-rps/system_nyako_rule.patch
patch -p1 < patches/03-telephony-wifi-rps/system_ext_init_oplus_debug_rc.patch
patch -p1 < patches/03-telephony-wifi-rps/system_ext_midasd_rc.patch
patch -p1 < patches/03-telephony-wifi-rps/system_ext_ostatsd_rc.patch
patch -p1 < patches/03-telephony-wifi-rps/system_ext_ostats_pullerd_rc.patch
patch -p1 < patches/03-telephony-wifi-rps/system_ext_ostats_tpd_rc.patch
patch -p1 < patches/03-telephony-wifi-rps/odm_thermalmntcfg_rc.patch
patch -p1 < patches/03-telephony-wifi-rps/odm_mitrustedui_rc.patch
patch -p1 < patches/03-telephony-wifi-rps/odm_build_prop_hygiene.patch
patch -p1 < patches/03-telephony-wifi-rps/product_build_prop_qspa.patch
patch -p1 < patches/03-telephony-wifi-rps/my_product_ims_audio_props.patch
patch -p1 < patches/03-telephony-wifi-rps/my_product_cust_cn_regionlock.patch
patch -p1 < patches/03-telephony-wifi-rps/vendor_file_contexts.patch
patch -p1 < patches/03-telephony-wifi-rps/vendor_sepolicy_cil.patch

# 04 — Memory VM & Rootless Build Properties (includes CWB 1000ms & HDR/LTPO props)
patch -p1 < patches/04-memory-vm-props/vendor_post_boot_memory_watermark.patch
patch -p1 < patches/04-memory-vm-props/system_build_prop_hygiene.patch
patch -p1 < patches/04-memory-vm-props/vendor_build_prop_thermal_hygiene.patch
# (Or apply patches/02-display-ltpo-cwb/vendor_cwb_display_props.patch standalone if you only want CWB)

# 06 — Rootless Zero-Delay FCM & QtiImsExtConnector Bind-Storm Elimination (v7.3.1)
patch -p1 < patches/06-stability-fcm-ims/my_product_cn_gms_features.patch
patch -p1 < patches/06-stability-fcm-ims/odm_gnss_bds_preference.patch
patch -p1 < patches/06-stability-fcm-ims/my_region_deviceidle_whitelist.patch

# 07 — v9.2 boot stability (stops the per-boot init SIGABRT tombstone from the QTI DCC rc)
patch -p1 < patches/07-v92-boot-stability/vendor_trace_debug_sun_rc.patch
```

v9.2 SELinux: merge [`patches/07-v92-boot-stability/plat_sepolicy_cos17_thermal_once_v96b.cil`](patches/07-v92-boot-stability/plat_sepolicy_cos17_thermal_once_v96b.cil) into `plat_sepolicy.cil` (and `plat_sepolicy_debug.cil`), and [`vendor_sepolicy_oplus_performance_hal.cil`](patches/07-v92-boot-stability/vendor_sepolicy_oplus_performance_hal.cil) into `vendor_sepolicy.cil`. Then rebuild `odm/etc/selinux/precompiled_sepolicy`. With `secilc -N` expect rc 0 and exactly **one** new neverallow pair (`hal_vibrator.te:6`, from the `hal_vibrator_service find` rule). Keep the system and odm `plat_sepolicy_and_mapping.sha256` sidecars equal: init compares the two strings, and if they differ it recompiles the policy at boot.

For `product/framework/ims-ext-common.jar` (`patches/06-stability-fcm-ims/product_ims_ext_common_qti_connector.smali.patch`), disassemble via `baksmali`, apply the smali patch, reassemble with `smali a -a 28`, repack 4-byte aligned `ZIP_STORED`, and **remove the 6 stale `product/framework/oat/{arm,arm64}/ims-ext-common.{odex,vdex,fsv_meta}` files** (see [`patches/06-stability-fcm-ims/stability_fcm_ims_notes.md`](patches/06-stability-fcm-ims/stability_fcm_ims_notes.md)). For `system/etc/mifod/fod-bridge.jar`, either drop in `prebuilt/system/etc/mifod/fod-bridge.jar` or apply `patches/06-stability-fcm-ims/system_fod_bridge_smali.patch`.

Merge [`patches/03-telephony-wifi-rps/system_sepolicy_cos17_snippet.cil`](patches/03-telephony-wifi-rps/system_sepolicy_cos17_snippet.cil) into both `/system/etc/selinux/plat_sepolicy.cil` and `/system_ext/etc/selinux/plat_sepolicy_debug.cil`, validate with `secilc -N` (`NEW_PAIRS=0`), and update `/system/etc/selinux/plat_sepolicy_and_mapping.sha256` & `/system_ext/etc/selinux/plat_sepolicy_and_mapping_debug.sha256`.

### 2. Install Prebuilt Custom Binaries (`prebuilt/`) or Compile From Source (`src/`)
The fastest verified route is installing the 16 KiB-aligned ARM64 binaries directly from [`prebuilt/`](prebuilt/README.md) alongside `src/init/*.rc`:
- `prebuilt/vendor/bin/{cos17_thermal_once,cos17_dexopt_once,cos17_memkiller_ctl,hdrpeakd,xtouch_tune}` & `prebuilt/vendor/bin/hw/xmvibproxy` -> `/vendor/bin/` (`0755`, matching `vendor_file_contexts` labels)
- `prebuilt/system/lib64/{libnyako_core.so,overlay.so,libNyako_hook_ltpofix.so,libNyako_hook_fcmsys.so,libNyako_hook_fcmbatt.so}` -> `/system/lib64/` (`0644`, `system_file`)
- `prebuilt/system/etc/mifod/fod-bridge.jar` -> `/system/etc/mifod/fod-bridge.jar` (`0644`, `system_file`)
- `src/init/{init.cos17_dada_perf,cos17_daemons,cos17_dexopt,hdrpeak}.rc` -> `/vendor/etc/init/` (`0644`)
- `src/init/ltpo_overlay.rc` -> `/system/etc/init/` (`0644`)

Or compile from source using Android NDK r29+:
```bash
ANDROID_NDK_HOME=/path/to/android-ndk-r29 bash src/daemons/build_ndk.sh ./out/arm64-v8a
ANDROID_NDK_HOME=/path/to/android-ndk-r29 \
ANDROID_BUILD_TOOLS=/path/to/android-sdk/build-tools/37.0.0 \
LIBNYAKO_CORE_SO=prebuilt/system/lib64/libnyako_core.so \
bash src/fcm/build_fcm.sh ./out/fcm
```

### 3. Run Offset-Verified AArch64 Binary Patchers (`scripts/`)
Every script checks ELF headers and exact original instructions before patching (use `--verify-only` first to dry-run):

```bash
python3 scripts/patch_surfaceflinger_renderintent.py -i system/bin/surfaceflinger -o out/surfaceflinger
python3 scripts/patch_color_mode_sync.py             -i odm/bin/hw/oplus-color-mode-sync -o out/oplus-color-mode-sync
python3 scripts/patch_sensors_qsh_cct.py             -i vendor/lib64/sensors.qsh.so -o out/sensors.qsh.so
python3 scripts/patch_libopex.py                     -i system_ext/lib64/libopex.so -o out/libopex.so

# v9.2 (positional args, md5-guarded; refuse anything but the known stock input)
python3 scripts/patch_sensors_qsh_abort.py           vendor/lib64/sensors.qsh.so out/sensors.qsh.so
python3 scripts/patch_mi_thermald_battery_sensor.py  odm/etc out/odm_etc   # needs the openssl CLI; writes the 83 changed confs

# Two-step libnyako_core.so pipeline (already baked into prebuilt/system/lib64/libnyako_core.so):
ANDROID_NDK_HOME=/path/to/android-ndk-r29 \
python3 scripts/patch_libnyako_core.py               -i base/system/lib64/libnyako_core.so -o out/libnyako_core_v61.so
ANDROID_NDK_HOME=/path/to/android-ndk-r29 \
python3 scripts/patch_libnyako_scope.py              -i out/libnyako_core_v61.so -o out/libnyako_core.so

python3 scripts/patch_pass2_culprits.py \
  --libcameraopt    vendor/lib64/libcameraopt.so \
  --citsensor       odm/bin/hw/vendor.xiaomi.sensor.citsensorservice.aidl \
  --libatlasservice system_ext/lib64/libatlasservice.so \
  --horae           system_ext/bin/horae \
  --out-dir         out/pass2
```

### 4. Companion GKI Kernel Config (`patches/05-kernel-gki-defconfig/`)
See [`docs/KERNEL-GKI-TWEAKS.md`](docs/KERNEL-GKI-TWEAKS.md) for adding `CONFIG_WQ_POWER_EFFICIENT_DEFAULT=y` and `# CONFIG_RCU_LAZY_DEFAULT_OFF is not set` to any `android15-6.6` GKI kernel build with zero KMI/ABI drift.

---

## Critical Pitfalls & Thermal Boomerang Lessons Learned (Read Before Porting!)

1. **NEVER stop `vendor.diag-router` on SM8750 (`sun`):** Qualcomm `libdiag.so` enters a **100% CPU `error:111` busy-loop** if the `diag-router` socket closes.
2. **NEVER set `persist.vendor.debug.cwb.disable=true` on Xiaomi 15 (`dada`):** Disabling Client WriteBack breaks Xiaomi 15's under-display BOLED TCS3720 ALS/Auto-Brightness & Proximity readings. Throttle CWB via `ro.vendor.cwb.timeout=1000` (`-79.5%` captures, 100% ALS accuracy) and include the `cwb.disable=false` dirty-flash reset in `init.cos17_dada_perf.rc`.
3. **NEVER drop raw Stock `OS4.0.0.11` `perfboostsconfig.xml` into ColorOS 17:** Raw Stock re-introduces a **`5000 ms` `680 MHz` GPU floor** on `0x00001097` (`Large Comp Hint`) and `2745/4089` boost floors/caps, causing an immediate **`+0.9 °C` thermal boomerang in 75 seconds**. Always use `patches/01-thermal-perf/vendor_perfboostsconfig.patch` (zero `SCHEDBOOST=2` on scroll hints, zero GPU floor, zero CPU/GPU max-clock caps).
4. **NEVER set `up_rate_limit_us=10000` (`10 ms`) on a `120 Hz` (`8.33 ms` frame) display:** Waiting `10 ms` to scale up exceeds a full `120 Hz` Vsync period and regresses Smart Sidebar `"All"` jank from `2.52% -> 11.32%`. Use the **`4000 µs` (`4 ms`) / `960 MHz` `input_boost` (`60 ms`) / `sched_ed_boost=0`** sweet spot (verified `0.23%` scroll jank at `47.8 °C`).
5. **NEVER block UID-1000 packages via `cmd connectivity set-package-networking-enabled false` (`OEM_DENY_3`):** `OEM_DENY_3` keys on **UID**, not package name — blocking UID `1000` (`com.heytap.mcs`, `com.oplus.obrain`, `com.oplus.midas`, `com.oplus.onetrace`) blocks `system_server` networking system-wide! Restrict UID-1000 packages via per-package `appops` (NEVER `--uid`) and `/system/etc/hosts` sinkholing; also remember `OEM_DENY_3` is **volatile in kernel BPF RAM** and resets on reboot unless re-applied every boot (`cos17_thermal_once` v8).
6. **NEVER forget `cos17_daemons.rc` `disable_mem_killer=0` -> `swappiness` conflict:** Leaving `write /proc/sys/vm/swappiness 100` in the `disable_mem_killer=0` trigger silently overwrites `swappiness=60` on clean flash and caused `1.74M` boot-time swap-outs (`kswapd0` `56 s` CPU) with `6.8 GB` RAM free.
7. **NEVER put `system_prop` / `vendor_ims_prop` or `proc_watermark_scale_factor` writes in `vendor_init`:** Under Enforcing SELinux, `vendor_init` is denied `system_prop` / `vendor_ims_prop` writes. Place system/radio triggers in `/system/etc/init/hw/init.rc` or `/system_ext/etc/init/init.oplus.debug.rc` (`u:r:init:s0`) and set `WatermarkScale=20` inside `/vendor/bin/init.kernel.post_boot-memory.sh` + `cos17_thermal_once`.

---

## License

All custom C/C++/Java sources, Python patch scripts, init files, and documentation in this repository are licensed under the [MIT License](LICENSE). Prebuilt binaries under [`prebuilt/`](prebuilt/) comprise our custom-compiled helpers and patched Nyako runtime hooks required for ColorOS 17 V6 integration; no proprietary Qualcomm/Xiaomi/OPPO stock HAL blobs are redistributed here.


---

## v9.0 Batch-2 Update (`PLZ110_17.0.1.200` — Idle Cooling, Haptics v3.1, USB Dialog & LTPO v6)
- **Aggressive Idle Cooling (`cos17_thermal_once` v12, `xtouch_tune` v2, `init.cos17_dada_perf.rc`):** Eliminated `xtouch_tune` 4 Hz sleep polling, phantom `dream:doze` AOD wakelock, and 125–250 Hz `memlat`/`bwmon` bus polling (`sample_ms=20`, `policy0 hispeed=384000`, `GPU 160 MHz`). Idle CPU under USB + 5G + Wi-Fi Hotspot dropped `3.10% -> 1.15%–1.39%`, with `policy0` at `97.5%–98.5%` on `384 MHz` and `policy6` `100.0%` on `1017.6 MHz` (zero active performance loss).
- **Haptics v3.1 + Settings Cleanup (`xmvibproxy_v3.cpp`, `Settings.apk`):** Zero-TTL `linearmotor` reads and verified **5.36× live PMIC `0xf048` voltage sweep (`1,100 -> 2,450 -> 5,900 mV`)** while preserving Xiaomi factory RTP waveforms; removed custom `Haptics Style` slider cleanly from Settings.
- **USB `"Use USB for..."` Popup Fix (`SystemUI.apk`):** Fixed Xiaomi CDP/USB-C `PlugType=1` (`AC powered=true, USB=false`) & clean-flash early-return in `UsbstartReceiver` and `UsbService.isUsbConnected()` using sticky `USB_STATE` `configured=true` detection (zero wall-charger false popups).
- **`17.0.1.200` LTPO Rebase (`src/ltpo/overlay.cpp` v6 + `configs/oplus_vrr_config.json`):** Rebased `overlay.so` to `17.0.1.200` `surfaceflinger` Build ID `50c3cecc6f37566e293dd7a20e157aba` (`v6-hw-ltpo-std60-200-ready`). Verified `High` (`120 -> 10 -> 1 Hz`), `Standard` (`60 -> 10 -> 1 Hz`), 15-second Full-Screen AoD (0 soft reboots), and TikTok `High` + `Supported Apps` (`30/60 Hz` video -> `1 Hz` paused -> `120 Hz` comments, zero `90 Hz` fallback).

### v9.0 Batch-3 Refinements (`PLZ110_17.0.1.200(CN01)`)
- **LTPO Idle Step-Down Tuning (`src/ltpo/overlay.cpp` v6.1, `v6.1-hw-ltpo-std60-200-ready`):** Tightened zero-CPU futex-pipe idle debounce to `kIdle10Ms = 240 ms` (10 Hz) and `kIdle1Ms = 680 ms` (1 Hz) with `kWindowNs = 240 ms` (~320 ms faster 1 Hz step-down in both `High` `120 -> 10 -> 1 Hz` and `Standard` `60 -> 10 -> 1 Hz` modes, zero polling loops, zero thrashing).
- **Fast `Settings > Developer options` Launch:** Eliminated synchronous main-thread `ProcStatsData.setDuration()` / `refreshStats(true)` in `MemoryUsagePreferenceController.displayPreference()` (moving lazy init onto the existing background worker), removed duplicate `IOverlayManager` IPC in `OverlayCategoryPreferenceController.onDeveloperOptionsSwitchEnabled()`, skipped redundant `Settings.Global` write & `addAllCategory()` re-attaches on already-enabled `onStart()`, and deferred `refreshDashboardTiles()` / `updatePreferenceStates()` via `ThreadUtils.postOnMainThread()` (~31–35% faster warm launch: `516–555 ms -> 338–399 ms`, 0 crashes).
- **`Settings > About device` Visual Parity:** Restored ColorOS 17 translucent Frosted Glass capsule pill (`COUIButton` `Widget.COUI.Button.Small.ButtonNew.Translate`) behind `"Version up to date"` and matched the hero live liquid animation (`ColorOS1506.mp4`) and fallback WebPs to the emerald-green ColorOS 17 wallpaper via 33³ RGB color-transfer LUT (`MAE = 4.37/255`).
### v9.0 Batch-4 Refinements (`PLZ110_17.0.1.200(CN01)`)
- **Zero-Polling ColorOS 17 `lmkd` Disable Gate (`/system/bin/lmkd`, `Taro's Menu` + `com.dada.memfill` Verified):**
  - Disassembly of ColorOS 17 `17.0.1.200` `/system/bin/lmkd` proved why property-only disabling still triggered background & foreground kills at `0 MB`: (1) `ro.lmk.psi_complete_stall_ms_dup` (`0x10168`) unconditionally overwrites `psi_complete_stall_ms` on every `--reinit`, (2) `sys.lmk.minfree_levels` (`0x16818`) is write-only from `LMK_TARGET`, and (3) Oplus `file cache & free is low` (`fn_195c0`) / `direct reclaim` / `compaction` hardcode `min_score = 0/100/200/201` ignoring `lowmem_min_oom_score`.
  - Added three PAC/BTI-safe AArch64 short-circuit trampolines (`0x1de60..0x1dec4` inside existing `LOAD[3]` zero-padding) gating `mp_event_psi`, `kill_one_process`, and `mp_event_common` on `[0x29164]` (`lowmem_min_oom_score > 1000`). Zero syscalls, zero polling loops, zero SELinux AVCs, 100% stock behavior whenever `Disable memory killer` is OFF or `floor_mb > 0`.
  - Verified live on Xiaomi 15 (`dada`) using `com.dada.memfill` (`xorshift64` incompressible allocator): allocated **6,638 MB** (`6,829,524 KB` Native Heap) down to `MemFree=4 MB` / `MemAvailable=665 MB` and held 40+ seconds with **`lmkd_kill_count = 0`** (down from 16+ kills), **0 crashes**, **0 ANRs**, `system_server` intact, `lmkd` at `0.1%` CPU, and `cos17_memkiller` stopped (pure one-shot).
- **Native COUI `Settings > System & update > Taro's Menu` (`Settings.apk`):**
  - Moved all 5 custom tweaks (`Disable memory killer`, `Disable cutout`, `Enable CPU boost`, `Enable Oplus Camera`, `ANGLE graphics driver`) out of `Developer options` (keeping `Developer options` warm launch at **`297 ms`**) into a dedicated native COUI `TaroMenuFragment` inside `Settings > System & update` (`MoreSystemSettingsFragment`).
  - Remapped all 6 `17.0.0.107 -> 17.0.1.200` shifted resource IDs in `MemKillerSliderPreference` (`COUISeekBar` + labels) so the floor slider renders `"Minimum free RAM floor"` | `"0 MB (Fully Disabled)"` natively.
- **Band-Free High-Bitrate Green `About device` Hero Animation (`ColorOS1506.mp4` + Lossless Fallback WebPs):**
  - Replaced the banded 4.49 Mbps LUT encode with a 16-bit debanded (`gradfun(3.0,24)` + edge-preserving `bilateral`), degree-4 C-infinity global polynomial color-transfer (`35` terms, `MAE = 4.24/255`), `1.05 LSB` triangular-PDF dithered `libx264 -preset slow -crf 11 aq-mode=3` `bt709` `+faststart` encode (`12.73 MB`, `25.46 Mbps`, `1080x1080`, `30 fps`, `yuv420p`) plus lossless WebP fallbacks (`About device` warm launch `327 ms`, zero banding/macroblocks).
### v9.0 Batch-5 Refinements (`PLZ110_17.0.1.200(CN01)`)
- **Ultra-HD 3K (`2160x2160`) 10-Bit HEVC Main 10 Green Hero Video (`ColorOS1506.mp4` + 2x UHD Lossless WebPs):**
  - Replaced the 8-bit `1080x1080` `yuv420p` encode (which still showed dark-navy gradient banding due to 8-bit luma step quantization and post-dither bilateral filtering) with a true 16-bit float pipeline: temporal `hqdn3d`, multi-scale edge-preserving Guided Filter (`r=36/16/24`), `2160x2160` Lanczos4 + edge-masked micro-sharpening, C-infinity degree-4 emerald-navy transfer, post-filter 10-bit triangular PDF dithering, and `libx265` Main 10 (`yuv420p10le`, `hvc1`, `sao=0`, `crf 10`, `aq-mode=3`, full `bt709`, `+faststart`, `2.49 MB`, `Avg QP 10.80`).
  - Hardware-decoded on Snapdragon 8 Elite via `c2.qti.hevc.decoder [2160*2160]` with zero banding, zero macroblocks, and **`132-136 ms`** `About device` warm launch (faster than the 12.7 MB 8-bit file). All 9 `_17` fallback WebPs in `Settings.apk` upgraded to 2x UHD lossless WebP.
- **`Settings > System & update > Taro's Menu` `"New about info card"` Toggle (`Settings.apk`):**
  - Added native COUI switch `"New about info card"` (`Settings.Global` key `cos17_new_about_info_card`, clean-flash default `0`).
  - When enabled (`1`), hides the classic centered `ColorOS 17.0` block plus both `"Version up to date"` text and its Frosted Glass pill, renders a crisp native top-right vector `"17"` + `"ColorOS"` overlay, and wires card-wide tap with COUI bouncy press-back spring animation (`0.96f/120ms -> 1.0f/260ms OvershootInterpolator(2.2f)`) to launch `com.oplus.ota/com.oplus.otaui.activity.EntryActivity`. Cleanly restores classic layout when toggled OFF (`0`).
### v9.0 Batch-6 Refinements (`PLZ110_17.0.1.200(CN01)`)
- **Stock `17.0.1.200` Purple/Orange `About device` Hero Restored + `New about info card` Polish (`Settings.apk`):**
  - Restored authentic stock `PLZ110_17.0.1.200(CN01)` `ColorOS1506.mp4` (`3,650,928 B`) and all 9 stock purple/orange `_17` fallback WebPs inside `Settings.apk`.
  - Pixel-matched top-right `"17"` (`128dp` SemiBold, `28.2%` card height) and `"ColorOS"` (`28.5dp` Medium) inside `NewAboutCardHelper` with dead-equal tight top/right margins (`8.8%` / `8.8%`, `top/right = 1.01`) and snug `3.6%` vertical gap.
  - Guarded `AboutDeviceOtaUpdatePreference.showEasterEggVideo()` and `startLogoFadeInAnimation()` via `NewAboutCardHelper.hideEasterEggLogoIfEnabled()` so long-pressing the About card plays the fireworks Easter egg cleanly with **zero** centered `"ColorOS"` (`mColorEasterEggLogo`) overlap when `New about info card` is enabled (classic mode untouched when OFF).

### v9.0 Batch-7 Refinements (`PLZ110_17.0.1.200(CN01)`)
- **Official Android 17 Google Play Store System Integration (`/product/priv-app/Phonesky/Phonesky.apk`):**
  - Integrated official Android 17 `Phonesky.apk` (`com.android.vending`, `versionCode=85124430`, `51.2.44-31`, `103,896,900 B`, 16 KB aligned, untouched Google V1/V2/V3 signature) and `/product/etc/permissions/com.android.vending.xml` (`156` privapp permissions) ONLY into `/product`.
  - Existing ColorOS `GmsCore`, `GoogleServicesFramework`, and OPPO App Market (`KeKeMarket`) remain completely untouched and verified side-by-side with zero crashes or privapp allowlist denials.
- **Zero-Loop, Zero-AVC `"Dirty flash workaround"` (`Taro's Menu` + `cos17_dirty_clean.rc` + `cos17_dexopt_once` v4):**
  - Added `"Dirty flash workaround"` (`SettingsSimpleJumpPreference`) to `Settings > System & update > Taro's Menu` (`Settings.apk`), backed by native ColorOS 17 `COUIAlertDialogBuilder` (`"Dirty flash workaround"` / `"This will take a while"` / `"Cancel"` | `"Continue"`).
  - Tapping `"Continue"` sets `persist.sys.cos17.dirty_flash_clean=1` and triggers `PowerManager.reboot("dirty_flash_clean")`.
  - `/system_ext/etc/init/cos17_dirty_clean.rc` invokes one-shot `/vendor/bin/cos17_dexopt_once --check-ota` (`u:r:cos17_memkiller:s0`) during `post-fs-data` (detecting either manual `dirty_flash_clean=1` OR automatic OTA change `ro.build.version.ota != persist.sys.cos17.last_ota`), then synchronously executes stock `init -> toolbox` (`rm -rf /data/system/package_cache` + `mkdir 0700 system system`) during `on early-boot && property:sys.cos17.run_pkg_clean=1` before `zygote` starts — achieving **0 polling loops, 0 idle CPU/heat, 0 SELinux AVCs, and `secilc-upstream -N NEW_PAIRS=0`**.
  - Resets `dirty_flash_clean=0` and clears `persist.sys.cos17.dexopt_ota` so post-boot `cos17_dexopt_once` automatically recompiles fresh AOT profiles (including `com.android.camera` and `com.android.vending`) once and exits.

### v9.0 Batch-13 Refinements (`PLZ110_17.0.1.200(CN01)` + Linux `6.12.120-android16`)
- **True YouTube / Ultra HDR Boost without SDR UI Washout (`surfaceflinger` + `hdrpeakd` v2 + ODM QDCM):**
  - Fixed an inverted floating-point operand order in `surfaceflinger` (`0x2f80b0`: `fdiv s0, s8, s0` -> `fdiv s0, s0, s8`, `0x1e281800`) that collapsed `sdrWhitePointNits` / `dimmingRatio` during HDR playback.
  - Rebuilt `hdrpeakd` v2 (`src/daemons/hdrpeakd.cpp`, 16 KiB BTI+PAC, `-static-libstdc++`, strictly event-driven `0.0%` idle CPU `futex_wait_queue`): clamps `BT2020_ITU_PQ` headroom from `49.261x` (`10000/203`) to **`4.926108x` (`1000/203`)**, matching SurfaceFlinger's exact SDR dim factor (`dimmingRatio=0.203004`, boosting `281 -> 1379 DBV` at `screen_brightness=1500` instead of saturating to `8191`, preserving `1.00x` SDR UI luminance and restoring cleanly to `281 DBV` on exit).
  - Added `hal_dcip3_hdr`, `hal_srgb_hdr`, and `hal_native_hdr` calibration modes to `odm/etc/display/qdcm_calib_data_xiaomi_o3_42_0d_0a_cmd_mode_dsc_dsi_panel.json`.
- **Idle Thermal Hygiene & Zero-Crash Services (`init.cos17_dada_perf.rc`, `cos17_thermal_once` v14, `init.target.rc`, JAR alignment):**
  - Eliminated broken `vendor.qvirtservice_rs` / `vendor.qvirtvendorservice` linker crash-loops in `vendor/etc/init/hw/init.target.rc` (`0` restarting services) and 4-byte zipaligned `oplus-telephony-common.jar` and `oplus-wifi-service.jar`.
  - Tuned event-driven idle efficiency without capping peak clocks (`policy0 = 3.53 GHz`, `policy6 = 4.32 GHz`, `GPU = 1,100 MHz`): `vm.stat_interval = 10`, `vm.dirty_writeback_centisecs = 1500`, `vm.dirty_expire_centisecs = 3000`, `kgsl-3d0/idle_timer = 50`, `persist.traced.enable = 0`, and `com.oplus.subsys` quietening (`HYGIENE_VER=94`), achieving **`0.78%–0.84%`** 30s screen-off CPU busy and `160 MHz` idle GPU.
- **Crisper Keyboard Typing Haptics (`xmvibproxy` v4.2):**
  - Raised `mv_to_hw_amp` ceiling to `6600 mV` (`0.85f`), tuned `SLOT_KEY_{LIGHT,MED,STRONG}` multipliers (`1.14 / 1.22 / 1.28`) and caps (`5800 / 6200 / 6400 mV`), and routed short `vib_on(<=35 ms)` clicks onto `SLOT_KEY_*` while keeping incoming-call `SLOT_CALL_BEAT <= 4350 mV` unchanged. Live Gboard typing at High drives **`6,200 mV`** (`rtp=181`, `0` `rc=-16` EBUSY faults).
- **Post-Unlock Smoothness & Secondary-DEX AOT (`cos17_dexopt_once` v5 + `init.cos17_dada_perf.rc`):**
  - Added `--secondary-dex -m speed` AOT compilation (`DEXOPT_VER=91`) for `com.android.systemui`, `com.oplus.systemui.plugins`, `com.oplus.blur`, `com.android.launcher`, and `com.android.settings`, plus responsive `uclamp.min = 5` on `display`/`systemui`/`top-app` and `input_boost` / `powerkey_input_boost` tuning (`SystemUI` jank `-31.1%`: `6.56% -> 4.52%`, P99 `53 ms -> 42 ms`).
- **ColorOS 17 `17.0.1.200` `Settings.apk` Resource Parity:**
  - Remapped all 26 stale `107 -> 200` resource IDs across `HdrLevelBannerPreference`, `HdrLevelFragment`, `HdrLevelSliderPreference`, `HdrLevelUi`, and `InlineSdrSaturationPreference`, restoring crash-free `Screen color mode` (`Standard`/`Natural`/`Vivid` + `Saturation` COUI slider) and `HDR Level` (top banner + live `persist.sys.oplus.hdr_peak_level` slider).

### v9.0 Batch-14 Refinements (`PLZ110_17.0.1.200(CN01)` + Permanent Native `6.12.120-android16`)
- **Haptics v4.3 Zero Carry-Over (`src/haptics/xmvibproxy_dada.cpp`):** Per-event `SLOT_KEY_*` voltage curve (`50%` slider -> `6,150 mV` PMIC `0x7b`, `100%` slider -> `8,200 mV` PMIC `0xa4`, `10/10` rapid Gboard taps with `0` `rc=-16` EBUSY faults) with immediate post-`perform()` neutral amplitude latch reset (`0.45f`) on both success and error paths so elevated key gain never carries over to UI or incoming-call (`<= 4,350 mV`) vibrations.
- **Exponential `STREAM_MUSIC` Speaker Curve (`scripts/build_exp_music_curve.py` -> `/odm/etc/audio_policy_engine_stream_volumes_mi.xml`):** 100-point C1-convex exponential curve starting at `x=1` so index `0` (`0%`) triggers native `VOLUME_MIN_DB` (`-758.00 dB`, `0.000000` gain true mute), `1%` sits at `-68.50 dB` (gentle whisper), `10%` at `-56.77 dB`, `50%` at `-27.90 dB`, `70%` at `-19.39 dB`, and `100%` at `-0.30 dB` (all 17 `STREAM_RING` steps untouched).
- **Anti-Kill RAM & Unlock Efficiency (`init.cos17_dada_perf.rc`, `cos17_thermal_once` v15, `cos17_dexopt_once` v6):** MGLRU `min_ttl_ms = 0`, `vm.swappiness = 100`, `vm.page-cluster = 0`, `vm.vfs_cache_pressure = 50`, `vm.watermark_scale_factor = 50` (**v9.2 correction:** this `vendor_init` write is SELinux-denied and never applied; wsf is now set by the patched `post_boot-memory.sh`, see [`docs/V92-FINDINGS.md`](docs/V92-FINDINGS.md)), `zram0` `zstd` secondary recompression (`CONFIG_ZRAM_MULTI_COMP=y`), efficiency-only touch/powerkey WALT boost (`policy6=0`), `uclamp.min 3/3/2` (`SystemUI` P95 `24 -> 19 ms`, P99 `48 -> 42 ms`, `Launcher` jank `4.30% -> 2.97%`), and `speed` AOT for `com.android.camera` & `com.coloros.gallery3d` (`DEXOPT_VER=92`, `HYGIENE_VER=95`).
- **Native Rootless `6.12.120-android16` ROM Integration (`src/init/vendor_modprobe.sh` + `init.cos17_dada_perf.rc`):** Supplier-first parallel `vendor_dlkm` / `system_dlkm` module loading, `0`-NEON `oplus_hans.ko` & `oplus_network_vnet.ko` bridges, and native `card_state`/`ttyHS0`/`cnss`/`ssusb`/`qcom-haptics` readiness baked directly into `super.img` for both `BakaSU` and `Clean-DroidSpaces` kernels.

## v9.2 Update (`PLZ110_17.0.1.200(CN01)` + `6.12.120-android16`) — Boot Reclaim, Boot Heat, Sensors, Tombstones & 90 W

Full analysis: [`docs/V92-FINDINGS.md`](docs/V92-FINDINGS.md).

- **`watermark_scale_factor` 68 instead of 20:** dada's 11.30 GB `MemTotal` made QTI `post_boot-memory.sh` take its 8 GB branch, which overrode the AOSP value (68) with 20. The patched script treats `RamSizeGB >= 11` as 12 GB. Cold-boot `allocstall_normal`: **610 @158 s → 0 until 57 s, 4 @59 s**. The old `65 -> 20` patch is superseded.
- **`cos17_thermal_once` v96b:** holds the early-boot efficiency knee until `sys.user.0.ce_available` (futex property wait, no polling, no `service.sh` loop), then restores full frequency. It also plays one 53 ms `IVibrator` boot tick that replaces the 6.6 driver's calibration buzz. It no longer writes swappiness or wsf.
- **Sensors every boot:** the QSH sub-HAL now aborts on the SEE attribute timeout, before it registers, so init restarts it. **8/8 cold boots = 102 sensors** (before: ~1 boot in 4 had only 2). No `system_server` restart.
- **No more per-boot `init` tombstone:** the stock QTI DCC rc is gated on `ro.debuggable=1`. Its seclabel doesn't exist on user builds.
- **OPlus performance HAL** no longer crash-loops every 5 s (5 vendor CIL rules).
- **90 W wired charging** follows battery temperature, not the CPU-weighted skin sensor (83 battery-keyed `mi_thermald` confs).
- **Battery UI "Charging speed" row** (notes only): needs a scoped `platform` mac_permissions entry and the `OplusAppPlatform` signature-whitelist entry for your signer.
- **Removed** the Mi Wallet stack (`Miwallet`, `MITSMClient`, `MINextpay`, `PaymentService`, `UPTsmService`). Google Wallet / HCE payments don't use it.
