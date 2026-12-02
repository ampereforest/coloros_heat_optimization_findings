#!/usr/bin/env python3
"""
Batch-11 Settings.apk Builder (Settings_v90_taro_v5.apk):
Builds cleanly atop canonical Settings_v90_taro_v4.apk (d012a019..., preserving ALL prior
Taro's Menu, New about info card, Dirty flash workaround, MemKillerSliderPreference,
fast Developer options, and 208 non-sig META-INF/* including MainDispatcherFactory).

Batch-11 Part-2 Changes (classes.dex only):
  1. Task 2.1: ScreenRefreshRateFragment.smali
     - refreshOtherPref(int rateMode): show Refresh Rate + Supported Apps in BOTH Auto-select (0)
       and High (1/3), hiding them ONLY in Standard 60 Hz (2).
     - setupRefreshRateSettingPreference / setupRefreshRateSettingEntries / refreshRateSettingSummary /
       lambda$setupRefreshRateSettingEntries$1: keep 100% native ColorOS 17 COUIMenuPreference
       (RefreshRateMenuPreference) drop-down active with ["120 Hz", "90 Hz"] (excluding 60 Hz),
       applying cleanly without switching Auto-select -> High.
  2. Task 2.1 & 2.2: ScreenRefreshUtils.smali
     - getAppSwitchTargets: change OFF target from 0x5a (90 Hz) -> 0x3c (60 Hz) so disabled apps
       in Supported Apps run at 60 Hz LTPO (60 -> 10 -> 1 Hz) instead of 90 Hz.
     - setAppOverrideRefreshRate: persist override across modes 0 (Auto), 1 (90Hz), 3 (120Hz)
       so Supported Apps toggles take effect identically in Auto-select & High.
     - setChoiceModeRate: persist choice_mode_rate + peak_refresh_rate (wakes DisplayModeDirector
       immediately) while keeping Auto-select (0) active if currently in Auto-select.
"""
import hashlib
import os
import shutil
import subprocess
import zipfile
from pathlib import Path

BASE = Path("/run/media/low/Local Disk/Project1")
WORK = BASE / "work-v90/settings_t24"
SRC_APK = BASE / "work-v90/rebased/system_ext/priv-app/Settings/Settings.apk"
OUT_APK = WORK / "Settings_v90_taro_v5.apk"
BUILD = WORK / "build_v5"
BAKSMALI = BASE / "tools/bin/baksmali"
SMALI = BASE / "tools/bin/smali"
ZIPALIGN = BASE / "tools/android-sdk/build-tools-37.0.0/zipalign"
APKSIGNER = BASE / "tools/android-sdk/build-tools-37.0.0/apksigner"
KEYSTORE = BASE / "KEYS/openeuicc-release.p12"
KEYPASS = (BASE / "KEYS/openeuicc.pass").read_text().strip()


def run(cmd):
    print("  +", " ".join(str(x) for x in cmd[:6]), "...")
    subprocess.run([str(x) for x in cmd], check=True)


def replace_exact(path: Path, old: str, new: str, label: str):
    txt = path.read_text(encoding="utf-8")
    cnt = txt.count(old)
    assert cnt == 1, f"[{label}] expected 1 match in {path.name}, got {cnt}"
    path.write_text(txt.replace(old, new, 1), encoding="utf-8")
    print(f"  [OK] {label}")


def main():
    if BUILD.exists():
        shutil.rmtree(BUILD)
    BUILD.mkdir(parents=True)

    print("=== [1/4] Extracting classes.dex & classes9.dex from canonical Settings_v90_taro_v4.apk ===")
    with zipfile.ZipFile(SRC_APK, "r") as zf:
        (BUILD / "classes_orig.dex").write_bytes(zf.read("classes.dex"))
        (BUILD / "classes9_orig.dex").write_bytes(zf.read("classes9.dex"))
    run([BAKSMALI, "d", BUILD / "classes_orig.dex", "-o", BUILD / "smali1"])
    run([BAKSMALI, "d", BUILD / "classes9_orig.dex", "-o", BUILD / "smali9"])

    print("=== [2/4] Patching ScreenRefreshUtils.smali & ScreenRefreshRateFragment.smali ===")
    sru = BUILD / "smali1/com/oplus/settings/feature/display/ScreenRefreshUtils.smali"
    srr = BUILD / "smali1/com/oplus/settings/feature/display/ScreenRefreshRateFragment.smali"

    # 2a. ScreenRefreshUtils.getAppSwitchTargets: OFF target 0x5a (90 Hz) -> 0x3c (60 Hz)
    replace_exact(
        sru,
        """.method public static getAppSwitchTargets(IIZII)[I
    .registers 7

    const/16 v0, 0x5a

    const/16 v1, 0x78""",
        """.method public static getAppSwitchTargets(IIZII)[I
    .registers 7

    const/16 v0, 0x3c

    const/16 v1, 0x78""",
        "ScreenRefreshUtils.getAppSwitchTargets OFF=60Hz (0x3c)",
    )

    # 2b. ScreenRefreshUtils.setAppOverrideRefreshRate: also apply across modes 0 (Auto), 1 (90), 3 (120)
    replace_exact(
        sru,
        """    sget-object v1, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->sSetMethod:Ljava/lang/reflect/Method;

    invoke-static {p1}, Ljava/lang/Integer;->valueOf(I)Ljava/lang/Integer;

    move-result-object p1

    invoke-static {p2}, Ljava/lang/Integer;->valueOf(I)Ljava/lang/Integer;

    move-result-object p2

    filled-new-array {p0, p1, p2}, [Ljava/lang/Object;

    move-result-object p0

    invoke-virtual {v1, v0, p0}, Ljava/lang/reflect/Method;->invoke(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;""",
        """    sget-object v1, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->sSetMethod:Ljava/lang/reflect/Method;

    invoke-static {p2}, Ljava/lang/Integer;->valueOf(I)Ljava/lang/Integer;

    move-result-object v2

    invoke-static {p1}, Ljava/lang/Integer;->valueOf(I)Ljava/lang/Integer;

    move-result-object v3

    filled-new-array {p0, v3, v2}, [Ljava/lang/Object;

    move-result-object v3

    invoke-virtual {v1, v0, v3}, Ljava/lang/reflect/Method;->invoke(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;

    const/4 v3, 0x0

    if-eq p1, v3, :cond_dada_ovr0

    invoke-static {v3}, Ljava/lang/Integer;->valueOf(I)Ljava/lang/Integer;

    move-result-object v3

    filled-new-array {p0, v3, v2}, [Ljava/lang/Object;

    move-result-object v3

    invoke-virtual {v1, v0, v3}, Ljava/lang/reflect/Method;->invoke(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;

    :cond_dada_ovr0
    const/4 v3, 0x1

    if-eq p1, v3, :cond_dada_ovr1

    invoke-static {v3}, Ljava/lang/Integer;->valueOf(I)Ljava/lang/Integer;

    move-result-object v3

    filled-new-array {p0, v3, v2}, [Ljava/lang/Object;

    move-result-object v3

    invoke-virtual {v1, v0, v3}, Ljava/lang/reflect/Method;->invoke(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;

    :cond_dada_ovr1
    const/4 v3, 0x3

    if-eq p1, v3, :cond_dada_ovr3

    invoke-static {v3}, Ljava/lang/Integer;->valueOf(I)Ljava/lang/Integer;

    move-result-object v3

    filled-new-array {p0, v3, v2}, [Ljava/lang/Object;

    move-result-object v3

    invoke-virtual {v1, v0, v3}, Ljava/lang/reflect/Method;->invoke(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;

    :cond_dada_ovr3""",
        "ScreenRefreshUtils.setAppOverrideRefreshRate sync across Auto(0)+90(1)+120(3)",
    )

    # 2c. ScreenRefreshUtils.setChoiceModeRate: persist choice_mode_rate + peak_refresh_rate, preserve Auto-select (0)
    replace_exact(
        sru,
        """.method public static setChoiceModeRate(Landroid/content/Context;I)I
    .registers 5

    invoke-virtual {p0}, Landroid/content/Context;->getContentResolver()Landroid/content/ContentResolver;

    move-result-object v0

    const-string v1, "choice_mode_rate"

    const/4 v2, 0x0

    invoke-static {v0, v1, p1, v2}, Landroid/provider/Settings$Secure;->putIntForUser(Landroid/content/ContentResolver;Ljava/lang/String;II)Z

    invoke-static {p1}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->hzToRateIndex(I)I

    move-result p1

    invoke-static {p0, p1}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->setRateMode(Landroid/content/Context;I)I

    move-result p0

    return p0
.end method""",
        """.method public static setChoiceModeRate(Landroid/content/Context;I)I
    .registers 6

    invoke-virtual {p0}, Landroid/content/Context;->getContentResolver()Landroid/content/ContentResolver;

    move-result-object v0

    const-string v1, "choice_mode_rate"

    const/4 v2, 0x0

    invoke-static {v0, v1, p1, v2}, Landroid/provider/Settings$Secure;->putIntForUser(Landroid/content/ContentResolver;Ljava/lang/String;II)Z

    int-to-float v3, p1

    const-string v1, "peak_refresh_rate"

    invoke-static {v0, v1, v3, v2}, Landroid/provider/Settings$System;->putFloatForUser(Landroid/content/ContentResolver;Ljava/lang/String;FI)Z

    invoke-static {p0}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->getRateMode(Landroid/content/Context;)I

    move-result v3

    if-nez v3, :cond_dada_high

    return v2

    :cond_dada_high
    invoke-static {p1}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->hzToRateIndex(I)I

    move-result p1

    invoke-static {p0, p1}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->setRateMode(Landroid/content/Context;I)I

    move-result p0

    return p0
.end method""",
        "ScreenRefreshUtils.setChoiceModeRate keep Auto-select & sync peak_refresh_rate",
    )

    # 2d. ScreenRefreshRateFragment.refreshOtherPref: show Refresh Rate + Supported Apps in BOTH Auto-select (0) & High (1/3), hide ONLY in Standard (2)
    replace_exact(
        srr,
        """    const/4 v3, 0x0

    const/4 v4, 0x1

    if-eqz v2, :cond_20

    if-eqz v0, :cond_20

    move v2, v4

    goto :goto_21

    :cond_20
    move v2, v3

    :goto_21""",
        """    const/4 v3, 0x0

    const/4 v4, 0x1

    const/4 v5, 0x2

    if-eqz v2, :cond_20

    if-eq p1, v5, :cond_20

    move v2, v4

    goto :goto_21

    :cond_20
    move v2, v3

    :goto_21""",
        "ScreenRefreshRateFragment.refreshOtherPref show extras in Auto-select & High (hide only Standard 60Hz)",
    )

    # 2e. ScreenRefreshRateFragment.setupRefreshRateSettingPreference: ALWAYS keep native COUIMenuPreference drop-down active!
    replace_exact(
        srr,
        """.method private setupRefreshRateSettingPreference()V
    .registers 6

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    if-nez v0, :cond_5

    return-void

    :cond_5
    invoke-static {}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->getExtremeRefreshLevelRate()I

    move-result v0

    const/16 v1, 0x78

    const/4 v2, 0x0

    if-le v0, v1, :cond_10

    const/4 v1, 0x1

    goto :goto_11

    :cond_10
    move v1, v2

    :goto_11
    new-instance v3, Ljava/lang/StringBuilder;

    invoke-direct {v3}, Ljava/lang/StringBuilder;-><init>()V

    const-string/jumbo v4, "setupRefreshRateSetting: extremeLevelRate="

    invoke-virtual {v3, v4}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    invoke-virtual {v3, v0}, Ljava/lang/StringBuilder;->append(I)Ljava/lang/StringBuilder;

    const-string v4, " extremeExists="

    invoke-virtual {v3, v4}, Ljava/lang/StringBuilder;->append(Ljava/lang/String;)Ljava/lang/StringBuilder;

    invoke-virtual {v3, v1}, Ljava/lang/StringBuilder;->append(Z)Ljava/lang/StringBuilder;

    invoke-virtual {v3}, Ljava/lang/StringBuilder;->toString()Ljava/lang/String;

    move-result-object v3

    const-string v4, "ScreenRefreshRateFragment"

    invoke-static {v4, v3}, Lcom/oplus/settings/utils/LogUtils;->d(Ljava/lang/String;Ljava/lang/String;)V

    if-nez v1, :cond_47

    iget-object v1, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    const/4 v3, 0x0

    invoke-virtual {v1, v3}, Lcom/coui/appcompat/preference/COUIPreference;->setJump(Landroid/graphics/drawable/Drawable;)V

    iget-object v1, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    invoke-virtual {v1, v2}, Lcom/coui/appcompat/preference/COUIPreference;->setBackgroundAnimationEnabled(Z)V

    iget-object v1, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mContext:Landroid/app/Activity;

    invoke-static {v1}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->getChoiceModeRate(Landroid/content/Context;)I

    move-result v1

    invoke-direct {p0, v0, v1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->refreshRateSettingSummary(II)V

    return-void

    :cond_47
    iget-object v1, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mContext:Landroid/app/Activity;

    invoke-static {v1}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->getChoiceModeRate(Landroid/content/Context;)I

    move-result v1

    invoke-direct {p0, v0, v1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->refreshRateSettingSummary(II)V

    return-void
.end method""",
        """.method private setupRefreshRateSettingPreference()V
    .registers 4

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    if-nez v0, :cond_5

    return-void

    :cond_5
    const/16 v0, 0x5a

    invoke-direct {p0, v0}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->setupRefreshRateSettingEntries(I)V

    iget-object v1, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mContext:Landroid/app/Activity;

    invoke-static {v1}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->getChoiceModeRate(Landroid/content/Context;)I

    move-result v1

    invoke-direct {p0, v0, v1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->refreshRateSettingSummary(II)V

    return-void
.end method""",
        "ScreenRefreshRateFragment.setupRefreshRateSettingPreference keep native COUIMenuPreference interactive",
    )

    # 2f. ScreenRefreshRateFragment.setupRefreshRateSettingEntries: populate ["120 Hz", "90 Hz"] / ["120", "90"] (excluding 60 Hz)
    replace_exact(
        srr,
        """.method private setupRefreshRateSettingEntries(I)V
    .registers 6

    invoke-static {}, Lcom/oplus/settings/utils/CustomizeFeatureUtils;->isOHCommonDevice()Z

    move-result v0

    iget-object v1, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mContext:Landroid/app/Activity;

    const/16 v2, 0x78

    invoke-static {v2}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->formatRateHz(I)Ljava/lang/String;

    move-result-object v2

    filled-new-array {v2}, [Ljava/lang/Object;

    move-result-object v2

    const v3, 0x7f151073

    invoke-virtual {v1, v3, v2}, Landroid/content/Context;->getString(I[Ljava/lang/Object;)Ljava/lang/String;

    move-result-object v2

    invoke-static {v1, v2}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->bidiWrap(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;

    move-result-object v1

    if-eqz v0, :cond_27

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mContext:Landroid/app/Activity;

    const v2, 0x7f151469

    invoke-static {v0, v2, p1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->extremeRefreshLabel(Landroid/content/Context;II)Ljava/lang/String;

    move-result-object v0

    goto :goto_30

    :cond_27
    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mContext:Landroid/app/Activity;

    const v2, 0x7f151468

    invoke-static {v0, v2, p1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->extremeRefreshLabel(Landroid/content/Context;II)Ljava/lang/String;

    move-result-object v0

    :goto_30
    filled-new-array {v1, v0}, [Ljava/lang/String;

    move-result-object v0

    const-string v1, "120"

    invoke-static {p1}, Ljava/lang/String;->valueOf(I)Ljava/lang/String;

    move-result-object v2

    filled-new-array {v1, v2}, [Ljava/lang/String;

    move-result-object v1

    iget-object v2, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    invoke-virtual {v2, v0}, Lcom/coui/appcompat/preference/COUIMenuPreference;->setEntries([Ljava/lang/CharSequence;)V

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    invoke-virtual {v0, v1}, Lcom/coui/appcompat/preference/COUIMenuPreference;->setEntryValues([Ljava/lang/CharSequence;)V

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    new-instance v1, Lcom/oplus/settings/feature/display/l;

    invoke-direct {v1, p0, p1}, Lcom/oplus/settings/feature/display/l;-><init>(Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;I)V

    invoke-virtual {v0, v1}, Landroidx/preference/Preference;->setOnPreferenceChangeListener(Landroidx/preference/Preference$OnPreferenceChangeListener;)V

    return-void
.end method""",
        """.method private setupRefreshRateSettingEntries(I)V
    .registers 6

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mContext:Landroid/app/Activity;

    const v3, 0x7f152a63

    const/16 v1, 0x78

    invoke-static {v1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->formatRateHz(I)Ljava/lang/String;

    move-result-object v1

    filled-new-array {v1}, [Ljava/lang/Object;

    move-result-object v1

    invoke-virtual {v0, v3, v1}, Landroid/content/Context;->getString(I[Ljava/lang/Object;)Ljava/lang/String;

    move-result-object v1

    invoke-static {v0, v1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->bidiWrap(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;

    move-result-object v1

    const/16 v2, 0x5a

    invoke-static {v2}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->formatRateHz(I)Ljava/lang/String;

    move-result-object v2

    filled-new-array {v2}, [Ljava/lang/Object;

    move-result-object v2

    invoke-virtual {v0, v3, v2}, Landroid/content/Context;->getString(I[Ljava/lang/Object;)Ljava/lang/String;

    move-result-object v2

    invoke-static {v0, v2}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->bidiWrap(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;

    move-result-object v2

    filled-new-array {v1, v2}, [Ljava/lang/String;

    move-result-object v0

    const-string v1, "120"

    const-string v2, "90"

    filled-new-array {v1, v2}, [Ljava/lang/String;

    move-result-object v1

    iget-object v2, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    invoke-virtual {v2, v0}, Lcom/coui/appcompat/preference/COUIMenuPreference;->setEntries([Ljava/lang/CharSequence;)V

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    invoke-virtual {v0, v1}, Lcom/coui/appcompat/preference/COUIMenuPreference;->setEntryValues([Ljava/lang/CharSequence;)V

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    new-instance v1, Lcom/oplus/settings/feature/display/l;

    const/16 v2, 0x5a

    invoke-direct {v1, p0, v2}, Lcom/oplus/settings/feature/display/l;-><init>(Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;I)V

    invoke-virtual {v0, v1}, Landroidx/preference/Preference;->setOnPreferenceChangeListener(Landroidx/preference/Preference$OnPreferenceChangeListener;)V

    return-void
.end method""",
        "ScreenRefreshRateFragment.setupRefreshRateSettingEntries native COUI ['120 Hz', '90 Hz']",
    )

    # 2g. ScreenRefreshRateFragment.lambda$setupRefreshRateSettingEntries$1: apply selectedHz (120 or 90) directly!
    replace_exact(
        srr,
        """    if-ne p3, p1, :cond_1c

    new-instance p3, Lcom/oplus/settings/feature/display/k;

    invoke-direct {p3, p0, p1}, Lcom/oplus/settings/feature/display/k;-><init>(Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;I)V

    invoke-direct {p0, p3}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->showExtremeConfirmDialog(Ljava/lang/Runnable;)V

    return p2

    :cond_1c
    const/16 p1, 0x78

    invoke-direct {p0, p1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->applyRefreshRateSetting(I)V

    const/4 p0, 0x1

    return p0""",
        """    const/16 p1, 0x5a

    if-eq p3, p1, :cond_dada_apply

    const/16 p3, 0x78

    :cond_dada_apply
    invoke-direct {p0, p3}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->applyRefreshRateSetting(I)V

    const/4 p0, 0x1

    return p0""",
        "ScreenRefreshRateFragment dropdown onChange applies 120 Hz / 90 Hz directly",
    )

    # 2h. ScreenRefreshRateFragment.refreshRateSettingSummary: display active 120 Hz or 90 Hz cleanly + sync setValue()!
    srr_txt = srr.read_text(encoding="utf-8")
    m_start = srr_txt.index(".method private refreshRateSettingSummary(II)V")
    m_end = srr_txt.index(".end method", m_start) + len(".end method")
    new_summary = """.method private refreshRateSettingSummary(II)V
    .registers 6

    iget-object v0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    if-nez v0, :cond_5

    return-void

    :cond_5
    const/16 v0, 0x5a

    if-ne p2, v0, :cond_a

    goto :goto_c

    :cond_a
    const/16 v0, 0x78

    :goto_c
    const/16 v1, 0x5a

    invoke-direct {p0, v1}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->setupRefreshRateSettingEntries(I)V

    iget-object v1, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mContext:Landroid/app/Activity;

    invoke-static {v0}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->formatRateHz(I)Ljava/lang/String;

    move-result-object v2

    filled-new-array {v2}, [Ljava/lang/Object;

    move-result-object v2

    const p1, 0x7f152a63

    invoke-virtual {v1, p1, v2}, Landroid/content/Context;->getString(I[Ljava/lang/Object;)Ljava/lang/String;

    move-result-object v2

    invoke-static {v1, v2}, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->bidiWrap(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;

    move-result-object v1

    iget-object v2, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    invoke-virtual {v2, v1}, Lcom/coui/appcompat/preference/COUIPreference;->setAssignment(Ljava/lang/CharSequence;)V

    iget-object p0, p0, Lcom/oplus/settings/feature/display/ScreenRefreshRateFragment;->mRefreshRateSettingPreference:Lcom/oplus/settings/feature/display/RefreshRateMenuPreference;

    invoke-static {v0}, Ljava/lang/String;->valueOf(I)Ljava/lang/String;

    move-result-object v0

    invoke-virtual {p0, v0}, Lcom/coui/appcompat/preference/COUIMenuPreference;->setValue(Ljava/lang/String;)V

    return-void
.end method"""
    srr.write_text(srr_txt[:m_start] + new_summary + srr_txt[m_end:], encoding="utf-8")
    print("  [OK] ScreenRefreshRateFragment.refreshRateSettingSummary displays active 120 Hz / 90 Hz + setValue()")

    # 2i. RefreshRateMenuPreference (classes9.dex): override callChangeListener(Object) directly so
    # selecting 90 Hz / 120 Hz in the native COUI drop-down ALWAYS applies cleanly & stays immune
    # to third-party LSPosed hooks (e.g. ONextBox-LSP) on ScreenRefreshRateFragment!
    rrmp = BUILD / "smali9/com/oplus/settings/feature/display/RefreshRateMenuPreference.smali"
    rrmp_txt = rrmp.read_text(encoding="utf-8")
    override_ccl = """

.method public callChangeListener(Ljava/lang/Object;)Z
    .registers 7

    instance-of v0, p1, Ljava/lang/String;

    if-eqz v0, :cond_dada_super

    move-object v0, p1

    check-cast v0, Ljava/lang/String;

    const-string v1, "90"

    invoke-virtual {v1, v0}, Ljava/lang/String;->equals(Ljava/lang/Object;)Z

    move-result v1

    if-eqz v1, :cond_dada_chk120

    const/16 v1, 0x5a

    goto :goto_dada_apply

    :cond_dada_chk120
    const-string v1, "120"

    invoke-virtual {v1, v0}, Ljava/lang/String;->equals(Ljava/lang/Object;)Z

    move-result v1

    if-eqz v1, :cond_dada_super

    const/16 v1, 0x78

    :goto_dada_apply
    invoke-virtual {p0}, Landroidx/preference/Preference;->getContext()Landroid/content/Context;

    move-result-object v2

    if-eqz v2, :cond_dada_super

    invoke-static {v2, v1}, Lcom/oplus/settings/feature/display/ScreenRefreshUtils;->setChoiceModeRate(Landroid/content/Context;I)I

    invoke-static {v1}, Ljava/lang/String;->valueOf(I)Ljava/lang/String;

    move-result-object v3

    filled-new-array {v3}, [Ljava/lang/Object;

    move-result-object v3

    const v4, 0x7f152a63

    invoke-virtual {v2, v4, v3}, Landroid/content/Context;->getString(I[Ljava/lang/Object;)Ljava/lang/String;

    move-result-object v3

    invoke-virtual {p0, v3}, Lcom/coui/appcompat/preference/COUIPreference;->setAssignment(Ljava/lang/CharSequence;)V

    const/4 v0, 0x1

    return v0

    :cond_dada_super
    invoke-super {p0, p1}, Landroidx/preference/Preference;->callChangeListener(Ljava/lang/Object;)Z

    move-result v0

    return v0
.end method
"""
    rrmp.write_text(rrmp_txt + override_ccl, encoding="utf-8")
    print("  [OK] Added RefreshRateMenuPreference.callChangeListener() direct 90/120 Hz apply (LSPosed-immune)")

    print("=== [3/4] Assembling classes.dex & classes9.dex & repacking Settings_v90_taro_v5.apk ===")
    run([SMALI, "a", "--api", "35", BUILD / "smali1", "-o", BUILD / "classes.dex"])
    run([SMALI, "a", "--api", "35", BUILD / "smali9", "-o", BUILD / "classes9.dex"])

    repack = BUILD / "repack.apk"
    new_dex = (BUILD / "classes.dex").read_bytes()
    new_dex9 = (BUILD / "classes9.dex").read_bytes()
    meta_kept = 0
    with zipfile.ZipFile(SRC_APK, "r") as zin, \
         zipfile.ZipFile(repack, "w", compression=zipfile.ZIP_DEFLATED) as zout:
        for info in zin.infolist():
            fn = info.filename
            if fn.startswith("META-INF/") and (
                fn.endswith(".SF") or fn.endswith(".RSA") or fn.endswith(".DSA")
                or fn.endswith(".EC") or fn == "META-INF/MANIFEST.MF"
            ):
                continue
            if fn.startswith("META-INF/"):
                meta_kept += 1
            if fn == "classes.dex":
                zi = zipfile.ZipInfo(fn, date_time=(2009, 1, 1, 0, 0, 0))
                zi.compress_type = zipfile.ZIP_STORED
                zout.writestr(zi, new_dex)
            elif fn == "classes9.dex":
                zi = zipfile.ZipInfo(fn, date_time=(2009, 1, 1, 0, 0, 0))
                zi.compress_type = zipfile.ZIP_STORED
                zout.writestr(zi, new_dex9)
            else:
                zi = zipfile.ZipInfo(fn, date_time=info.date_time)
                zi.compress_type = info.compress_type
                zi.external_attr = info.external_attr
                zout.writestr(zi, zin.read(fn))
    assert meta_kept >= 200, f"Unexpected META-INF count {meta_kept}"
    print(f"  [OK] Preserved {meta_kept} non-sig META-INF/* entries (including MainDispatcherFactory)")

    print("=== [4/4] 16KB Zipalign & V1/V2/V3 Signing ===")
    aligned = BUILD / "aligned.apk"
    run([ZIPALIGN, "-f", "-P", "16", "4", repack, aligned])
    run([
        APKSIGNER, "sign",
        "--ks", KEYSTORE,
        "--ks-type", "PKCS12",
        "--ks-pass", f"pass:{KEYPASS}",
        "--v1-signing-enabled", "true",
        "--v2-signing-enabled", "true",
        "--v3-signing-enabled", "true",
        "--v4-signing-enabled", "false",
        "--out", OUT_APK,
        aligned,
    ])
    run([ZIPALIGN, "-c", "-P", "16", "4", OUT_APK])
    v = subprocess.run([str(APKSIGNER), "verify", "--min-sdk-version", "21", "--verbose", str(OUT_APK)],
                       capture_output=True, text=True, check=True)
    assert "Verified using v1 scheme (JAR signing): true" in v.stdout
    assert "Verified using v2 scheme (APK Signature Scheme v2): true" in v.stdout
    assert "Verified using v3 scheme (APK Signature Scheme v3): true" in v.stdout
    h = hashlib.sha256(OUT_APK.read_bytes()).hexdigest()
    print(f"  [DONE] {OUT_APK.name}: {OUT_APK.stat().st_size:,} B  sha256={h}")


if __name__ == "__main__":
    main()
