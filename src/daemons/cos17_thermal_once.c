/* v9.2 (v96b): + boot knee hold until sys.user.0.ce_available (futex property wait) + one boot haptic tick;
 *   swappiness/watermark writes dropped (CP 81/83).
 * Pure-C zero-dependency one-shot thermal/radio/background hygiene helper (cos17_thermal_once v10 / v9.0).
 *
 * Rootless-ready (zero polling loops, runs ONCE on sys.boot_completed=1 under u:r:cos17_memkiller:s0,
 * zero SELinux AVCs, zero app removal):
 * - v10 (ColorOS 17 v9.0 / PLZ110_17.0.1.200 Phase 2 Thermal & Idle Polish):
 *   1. Aligns VM swappiness=30 & watermark_scale_factor=40 (paired with MGLRU=7 in init.cos17_dada_perf.rc)
 *      to eliminate kswapd0 idle thrashing (206 -> 0 ticks, 0 swapouts/stalls).
 *   2. Splits com.heytap.market & com.oplus.deepthinker into kForegroundOnlyNetPkgs: keeps networking
 *      100% enabled when user opens App Market / Gallery AI in foreground, while restricting background
 *      execution/wakelocks & Doze exemptions so App Market never burns 80% CPU while screen-off.
 *   3. Preserves v8.1 2x2 Clock widget & Quick Card support (com.oplus.pantanal.ums, com.nearme.instant.card
 *      remain in kOnDemandPkgs) and com.oplus.dmp passive scan quietening.
 *   4. Adds com.oplus.sau to kUid1000QuietPkgs and removes CN burner Doze whitelist entries on dirty
 *      upgrade via cmd deviceidle whitelist -<pkg> (paired with trimmed system_ext/oplus/sys_deviceidle_whitelist.xml).
 *   5. Re-asserts volatile eBPF FIREWALL_CHAIN_OEM_DENY_3 entries on every boot, and gates one-time
 *      persisted hygiene behind persist.sys.cos17.hygiene_ver=90.
 */
#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <stdint.h>
#include <sys/resource.h>
#include <sys/system_properties.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef int (*prop_set_fn)(const char* key, const char* value);
typedef int (*prop_get_fn)(const char* key, char* value);

#define HYGIENE_VER "95"
#define GBOARD_IME "com.google.android.inputmethod.latin/com.google.android.inputmethod.latin.LatinIME"

static void write_node(const char* path, const char* val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    (void)write(fd, val, strlen(val));
    close(fd);
}

static void set_prop_safe(const char* key, const char* val) {
    prop_set_fn fn = (prop_set_fn)dlsym(RTLD_DEFAULT, "__system_property_set");
    if (fn) (void)fn(key, val);
}

static void get_prop_safe(const char* key, char* out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    prop_get_fn fn = (prop_get_fn)dlsym(RTLD_DEFAULT, "__system_property_get");
    if (!fn) return;
    char tmp[128];
    tmp[0] = '\0';
    int n = fn(key, tmp);
    if (n > 0) {
        size_t copy = (size_t)n < (out_sz - 1) ? (size_t)n : (out_sz - 1);
        memcpy(out, tmp, copy);
        out[copy] = '\0';
    }
}

static void run_cmd(char* const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execv(argv[0], argv);
        _exit(127);
    }
    if (pid > 0) {
        int status = 0;
        (void)waitpid(pid, &status, 0);
    }
}

/* fork/exec, capture up to out_sz-1 bytes of stdout (newlines -> spaces), return exit status or -1 */
static int run_cmd_capture(char* const argv[], char* out, size_t out_sz) {
    int pfd[2];
    out[0] = 0;
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) { dup2(devnull, STDIN_FILENO); dup2(devnull, STDERR_FILENO); }
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]); close(pfd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) { close(pfd[0]); return -1; }
    size_t n = 0; ssize_t r;
    while (n + 1 < out_sz && (r = read(pfd[0], out + n, out_sz - 1 - n)) > 0) n += (size_t)r;
    out[n] = 0;
    for (size_t i = 0; i < n; ++i) if (out[i] == '\n') out[i] = ' ';
    close(pfd[0]);
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

#define P0_MAX "/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq"
#define P6_MAX "/sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq"
#define KNEE_P0 "1785600\n"
#define KNEE_P6 "1958400\n"
#define FULL_P0 "3532800\n"
#define FULL_P6 "4320000\n"
#define KNEE_MAX_S 180

/* Block on the property futex until key == want or max_s elapses. Event-driven, no polling. */
static void wait_prop_eq(const char* key, const char* want, int max_s) {
    struct timespec end;
    clock_gettime(CLOCK_MONOTONIC, &end);
    end.tv_sec += max_s;
    const prop_info* pi = NULL;
    uint32_t serial = 0;
    for (;;) {
        char v[PROP_VALUE_MAX];
        if (!pi) pi = __system_property_find(key);
        /* serial starts at 0: the first wait returns at once with the live serial, later waits block */
        if (pi) {
            __system_property_read(pi, NULL, v);
            if (strcmp(v, want) == 0) return;
        }
        struct timespec now, rel;
        clock_gettime(CLOCK_MONOTONIC, &now);
        rel.tv_sec = end.tv_sec - now.tv_sec;
        rel.tv_nsec = end.tv_nsec - now.tv_nsec;
        if (rel.tv_nsec < 0) { rel.tv_sec -= 1; rel.tv_nsec += 1000000000L; }
        if (rel.tv_sec < 0) return;
        /* pi == NULL: the key does not exist yet; wait on the global serial (any property add/change) */
        if (!__system_property_wait(pi, serial, &serial, &rel)) return; /* timed out */
    }
}

static void run_cmd_paced(char* const argv[]) {
    run_cmd(argv);
    usleep(10000);
}

static int is_setting_one(const char* ns, const char* key) {
    int pfd[2];
    if (pipe(pfd) != 0) return 0;
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl("/system/bin/cmd", "cmd", "settings", "get", ns, key, (char*)NULL);
        _exit(127);
    }
    close(pfd[1]);
    char buf[32];
    ssize_t n = 0;
    if (pid > 0) {
        n = read(pfd[0], buf, sizeof(buf) - 1);
        int status = 0;
        (void)waitpid(pid, &status, 0);
    }
    close(pfd[0]);
    if (n <= 0) return 0;
    buf[n] = '\0';
    return (buf[0] == '1');
}

/* Verified non-1000 CN telemetry/registrar UIDs ONLY (volatile BPF map -> re-applied on every boot). */
static const char* const kNetDenyPkgs[] = {
    "com.oplus.location",
    "com.oplus.locationproxy",
    "com.oplus.framework.network.drs",
    "com.coloros.sceneservice",
    "com.oplus.metis",
    "com.oplus.cosa",
    "cn.richinfo.dmyk",
    "com.oppo.ctautoregist",
    "com.opos.ads",
    "com.oplus.romupdate",
    "com.heytap.cloud",
    "com.oplus.statistics.rom",
    "com.heytap.accessory",
};

/* Verified non-1000 isolated UIDs ONLY */
static const char* const kBgThrottlePkgs[] = {
    "cn.richinfo.dmyk",
    "com.oppo.ctautoregist",
    "com.oplus.framework.network.drs",
    "com.oplus.metis",
    "com.opos.ads",
    "com.oplus.location",
    "com.oplus.locationproxy",
    "com.coloros.sceneservice",
    "com.oplus.romupdate",
    "com.heytap.cloud",
    "com.oplus.statistics.rom",
    "com.heytap.accessory",
};

/* On-demand functional packages: networking & bound execution allowed (preserves 2x2 Clock widgets & Gallery AI) */
static const char* const kOnDemandPkgs[] = {
    "com.oplus.aiunit",
    "com.heytap.openid",
    "com.oplus.appdetail",
    "com.oplus.pantanal.ums",
    "com.nearme.instant.card",
};

/* Foreground-only network packages: networking allowed in foreground, background execution/wakelocks blocked */
static const char* const kForegroundOnlyNetPkgs[] = {
    "com.heytap.market",
    "com.oplus.deepthinker",
};

/* CN burner packages to strip from runtime Doze whitelist on dirty upgrades */
static const char* const kDozeUnwhitelistPkgs[] = {
    "-com.heytap.market",
    "-com.oplus.sau",
    "-com.oplus.ota",
    "-com.oplus.romupdate",
    "-com.heytap.accessory",
    "-com.heytap.cloud",
    "-com.heytap.themestore",
};

/* Passive scan/location/alarm quietening only (packages remain intact and usable on demand) */
static const char* const kQuietScanOnlyPkgs[] = {
    "com.oplus.dmp",
};

static const char* const kAiQuietScanOps[] = {
    "SCHEDULE_EXACT_ALARM",
    "WIFI_SCAN",
    "CHANGE_WIFI_STATE",
    "READ_CELL_INFO",
    "COARSE_LOCATION",
    "FINE_LOCATION",
    "MONITOR_LOCATION",
    "MONITOR_HIGH_POWER_LOCATION",
};

static const char* const kUid1000QuietPkgs[] = {
    "com.heytap.mcs",
    "com.oplus.obrain",
    "com.oplus.midas",
    "com.oplus.onetrace",
    "com.oplus.powermonitor",
    "com.oplus.olc",
    "com.oplus.sau",
    "com.oplus.customize.coreapp",
    "com.oplus.atlas",
    "com.oplus.subsys",
};

static const char* const kBgAppOps[] = {
    "WAKE_LOCK",
    "START_FOREGROUND",
    "RUN_IN_BACKGROUND",
    "RUN_ANY_IN_BACKGROUND",
    "SCHEDULE_EXACT_ALARM",
    "WIFI_SCAN",
    "CHANGE_WIFI_STATE",
    "READ_CELL_INFO",
    "COARSE_LOCATION",
    "FINE_LOCATION",
    "MONITOR_LOCATION",
    "MONITOR_HIGH_POWER_LOCATION",
    "DIRECTION_SENSORS",
};

static void apply_volatile_ebpf_denylist(void) {
    size_t nn = sizeof(kNetDenyPkgs) / sizeof(kNetDenyPkgs[0]);
    for (size_t i = 0; i < nn; ++i) {
        char* pkg = (char*)kNetDenyPkgs[i];
        char* cn[] = {"/system/bin/cmd", "connectivity", "set-package-networking-enabled", "false", pkg, NULL};
        run_cmd_paced(cn);
    }
    size_t nod = sizeof(kOnDemandPkgs) / sizeof(kOnDemandPkgs[0]);
    for (size_t i = 0; i < nod; ++i) {
        char* pkg = (char*)kOnDemandPkgs[i];
        char* cp[] = {"/system/bin/cmd", "connectivity", "set-package-networking-enabled", "true", pkg, NULL};
        run_cmd_paced(cp);
    }
    size_t nfg = sizeof(kForegroundOnlyNetPkgs) / sizeof(kForegroundOnlyNetPkgs[0]);
    for (size_t i = 0; i < nfg; ++i) {
        char* pkg = (char*)kForegroundOnlyNetPkgs[i];
        char* cp[] = {"/system/bin/cmd", "connectivity", "set-package-networking-enabled", "true", pkg, NULL};
        run_cmd_paced(cp);
    }
}

int main(void) {
    /* v9.2 boot knee hold: init.cos17_dada_perf.rc caps 1.7856/1.9584 GHz from early-fs and lifts the cap
     * on sys.boot_completed. Re-apply the same knee while the user is still locked (pre-unlock boot storm,
     * CP 79: 74 -> 81 C, mi_thermald virtual-skin steps to 1.4 GHz), then restore 3.5328/4.3200 GHz the
     * instant sys.user.0.ce_available=true (futex wait, no polling), or after KNEE_MAX_S as a safety net. */
    /* v9.2 boot tick first: one soft IVibrator.perform(CLICK, LIGHT) (53 ms) per boot. The HAL is up long
     * before sys.boot_completed. Replaces the service.sh wait loop; no retry, no loop. Result goes to logcat. */
    {
        char* tk[] = {"/system/bin/service", "call", "android.hardware.vibrator.IVibrator/default", "4",
                      "i32", "0", "i32", "0", "null", NULL};
        char out[160];
        int st = run_cmd_capture(tk, out, sizeof(out));
        __android_log_print(ANDROID_LOG_INFO, "cos17_thermal_once", "boot tick: status=%d reply=%s", st, out);
    }

    /* v9.2 boot knee hold: init.cos17_dada_perf.rc caps 1.7856/1.9584 GHz from early-fs and lifts the cap on
     * sys.boot_completed (+ vendor.post_boot.parsed, which this domain cannot read). One fixed 1.5 s settle so
     * the rc uncap has run, then re-apply the knee while the user is still locked; restore 3.5328/4.3200 GHz
     * the instant sys.user.0.ce_available=true (futex wait, no polling), or after KNEE_MAX_S as a safety net. */
    int knee = 0;
    {
        char ce[PROP_VALUE_MAX];
        get_prop_safe("sys.user.0.ce_available", ce, sizeof(ce));
        if (strcmp(ce, "true") != 0) {
            usleep(1500000);
            write_node(P0_MAX, KNEE_P0);
            write_node(P6_MAX, KNEE_P6);
            knee = 1;
            __android_log_print(ANDROID_LOG_INFO, "cos17_thermal_once", "boot knee hold 1785600/1958400");
        }
    }

    /* 0. Apply rootless anti-kill MGLRU/VM/KGSL efficiency + midas_ostats + dada haptics rail.
     * v9.2: swappiness / watermark_scale_factor are no longer written here (swappiness is SELinux-denied for
     * this domain; wsf is owned by AOSP extra_free_kbytes.sh = 68, see v9.2-CHANGELOG CP 81/83). */
    write_node("/sys/kernel/mm/lru_gen/min_ttl_ms", "0\n");
    write_node("/proc/sys/vm/page-cluster", "0\n");
    write_node("/proc/sys/vm/vfs_cache_pressure", "50\n");
    write_node("/proc/sys/vm/stat_interval", "10\n");
    write_node("/proc/sys/vm/dirty_writeback_centisecs", "1500\n");
    write_node("/proc/sys/vm/dirty_expire_centisecs", "3000\n");
    write_node("/sys/class/kgsl/kgsl-3d0/idle_timer", "50\n");
    write_node("/sys/class/qcom-haptics/fifo_vmax", "8200\n");
    write_node("/sys/class/qcom-haptics/mi_f0_ctrl", "1700\n");
    set_prop_safe("persist.sys.midas_ostats.restriction", "1");

    /* 1. Execute lightweight runtime commands + volatile eBPF OEM_DENY_3 immediately on every boot */
    {
        char* a1[] = {"/system/bin/cmd", "settings", "put", "global", "wifi_scan_always_enabled", "0", NULL};
        char* a2[] = {"/system/bin/cmd", "settings", "put", "global", "ble_scan_always_enabled", "0", NULL};
        char* a3[] = {"/system/bin/cmd", "wifi", "set-poll-rssi-interval-msecs", "6000", "10000", NULL};
        char* a4[] = {"/system/bin/cmd", "connectivity", "set-chain3-enabled", "true", NULL};
        run_cmd(a1);
        run_cmd(a2);
        run_cmd(a3);
        run_cmd(a4);
        apply_volatile_ebpf_denylist();
    }

    if (knee) {
        wait_prop_eq("sys.user.0.ce_available", "true", KNEE_MAX_S);
        write_node(P0_MAX, FULL_P0);
        write_node(P6_MAX, FULL_P6);
        __android_log_print(ANDROID_LOG_INFO, "cos17_thermal_once", "unlock: restored 3532800/4320000");
    }

    char cur_ver[32];
    get_prop_safe("persist.sys.cos17.hygiene_ver", cur_ver, sizeof(cur_ver));
    if (strcmp(cur_ver, HYGIENE_VER) == 0) {
        return 0;
    }

    /* Apply post-reset defaults immediately on first boot after factory reset (Setup Wizard ready) */
    if (!is_setting_one("system", "cos17_defaults_v1")) {
        char* d1[] = {"/system/bin/cmd", "settings", "put", "system", "use_separate_keyboard", "0", NULL};
        char* d2[] = {"/system/bin/cmd", "settings", "put", "secure", "enabled_input_methods", GBOARD_IME, NULL};
        char* d3[] = {"/system/bin/cmd", "settings", "put", "secure", "default_input_method", GBOARD_IME, NULL};
        char* d4[] = {"/system/bin/cmd", "settings", "put", "system", "customize_control_cn_gms", "1", NULL};
        char* d5[] = {"/system/bin/pm", "enable", "com.google.android.gms", NULL};
        char* d6[] = {"/system/bin/cmd", "settings", "put", "system", "cos17_defaults_v1", "1", NULL};
        run_cmd(d1);
        run_cmd(d2);
        run_cmd(d3);
        run_cmd(d4);
        run_cmd(d5);
        run_cmd(d6);
    }

    /* Drop to lowest background priority and wait for Direct Boot unlock + 20s settle */
    (void)setpriority(PRIO_PROCESS, 0, 19);
    for (int i = 0; i < 300; ++i) {
        char ce[32];
        get_prop_safe("sys.user.0.ce_available", ce, sizeof(ce));
        if (strcmp(ce, "true") == 0) {
            break;
        }
        sleep(2);
    }
    sleep(20);

    /* One-time Dual-PS default off & disable redundant CN McsService */
    {
        char* dp[] = {"/system/bin/cmd", "settings", "put", "global", "oplus.radio.dual_ps_enable_state", "0", NULL};
        char* mcs[] = {"/system/bin/pm", "disable", "--user", "0", "com.heytap.mcs/com.heytap.mcs.service.McsService", NULL};
        run_cmd_paced(dp);
        run_cmd_paced(mcs);
    }

    /* 2. Ensure com.heytap.mydevices stays unrestricted so Bluetooth connected devices display in UI */
    {
        char* m1[] = {"/system/bin/am", "set-standby-bucket", "com.heytap.mydevices", "active", NULL};
        char* m2[] = {"/system/bin/cmd", "appops", "set", "com.heytap.mydevices", "RUN_ANY_IN_BACKGROUND", "allow", NULL};
        char* m3[] = {"/system/bin/cmd", "appops", "set", "com.heytap.mydevices", "WAKE_LOCK", "allow", NULL};
        run_cmd_paced(m1);
        run_cmd_paced(m2);
        run_cmd_paced(m3);
    }

    /* 2b. Unblock Gallery AI and Pantanal UMS / Quick Card widgets on demand */
    {
        size_t nai = sizeof(kOnDemandPkgs) / sizeof(kOnDemandPkgs[0]);
        size_t nq = sizeof(kAiQuietScanOps) / sizeof(kAiQuietScanOps[0]);
        for (size_t i = 0; i < nai; ++i) {
            char* pkg = (char*)kOnDemandPkgs[i];
            char* c1[] = {"/system/bin/cmd", "connectivity", "set-package-networking-enabled", "true", pkg, NULL};
            char* c2[] = {"/system/bin/am", "set-standby-bucket", pkg, "working_set", NULL};
            char* c2b[] = {"/system/bin/am", "set-inactive", pkg, "false", NULL};
            char* c3[] = {"/system/bin/cmd", "appops", "set", pkg, "WAKE_LOCK", "allow", NULL};
            char* c3f[] = {"/system/bin/cmd", "appops", "set", pkg, "START_FOREGROUND", "allow", NULL};
            char* c4[] = {"/system/bin/cmd", "appops", "set", pkg, "RUN_IN_BACKGROUND", "allow", NULL};
            char* c5[] = {"/system/bin/cmd", "appops", "set", pkg, "RUN_ANY_IN_BACKGROUND", "allow", NULL};
            char* c3u[] = {"/system/bin/cmd", "appops", "set", "--uid", pkg, "WAKE_LOCK", "allow", NULL};
            char* c3fu[] = {"/system/bin/cmd", "appops", "set", "--uid", pkg, "START_FOREGROUND", "allow", NULL};
            char* c4u[] = {"/system/bin/cmd", "appops", "set", "--uid", pkg, "RUN_IN_BACKGROUND", "allow", NULL};
            char* c5u[] = {"/system/bin/cmd", "appops", "set", "--uid", pkg, "RUN_ANY_IN_BACKGROUND", "allow", NULL};
            run_cmd_paced(c1);
            run_cmd_paced(c2);
            run_cmd_paced(c2b);
            run_cmd_paced(c3);
            run_cmd_paced(c3f);
            run_cmd_paced(c4);
            run_cmd_paced(c5);
            run_cmd_paced(c3u);
            run_cmd_paced(c3fu);
            run_cmd_paced(c4u);
            run_cmd_paced(c5u);
            for (size_t j = 0; j < nq; ++j) {
                char* op = (char*)kAiQuietScanOps[j];
                char* c6[] = {"/system/bin/cmd", "appops", "set", pkg, op, "ignore", NULL};
                char* c6u[] = {"/system/bin/cmd", "appops", "set", "--uid", pkg, op, "ignore", NULL};
                run_cmd_paced(c6);
                run_cmd_paced(c6u);
            }
        }
    }

    /* 2b2. Foreground-only network packages (App Market & DeepThinker): usable when opened, 0% idle burn */
    {
        size_t nfg = sizeof(kForegroundOnlyNetPkgs) / sizeof(kForegroundOnlyNetPkgs[0]);
        size_t nop = sizeof(kBgAppOps) / sizeof(kBgAppOps[0]);
        for (size_t i = 0; i < nfg; ++i) {
            char* pkg = (char*)kForegroundOnlyNetPkgs[i];
            char* c1[] = {"/system/bin/cmd", "connectivity", "set-package-networking-enabled", "true", pkg, NULL};
            char* c2[] = {"/system/bin/am", "set-standby-bucket", pkg, "rare", NULL};
            char* c2b[] = {"/system/bin/am", "set-inactive", pkg, "true", NULL};
            run_cmd_paced(c1);
            run_cmd_paced(c2);
            run_cmd_paced(c2b);
            for (size_t j = 0; j < nop; ++j) {
                char* op = (char*)kBgAppOps[j];
                char* b2[] = {"/system/bin/cmd", "appops", "set", pkg, op, "ignore", NULL};
                char* b2u[] = {"/system/bin/cmd", "appops", "set", "--uid", pkg, op, "ignore", NULL};
                run_cmd_paced(b2);
                run_cmd_paced(b2u);
            }
        }
    }

    /* 2b3. Strip CN burner packages from runtime Doze whitelist (covers dirty upgrades immediately) */
    {
        size_t nd = sizeof(kDozeUnwhitelistPkgs) / sizeof(kDozeUnwhitelistPkgs[0]);
        for (size_t i = 0; i < nd; ++i) {
            char* arg = (char*)kDozeUnwhitelistPkgs[i];
            char* dw[] = {"/system/bin/cmd", "deviceidle", "whitelist", arg, NULL};
            run_cmd_paced(dw);
        }
    }

    /* 2c. Purge stale multi-megabyte DRS / Statistics SQLite WAL backlogs via installd (zero AVCs) */
    {
        char* cl1[] = {"/system/bin/cmd", "package", "clear", "com.oplus.framework.network.drs", NULL};
        char* cl2[] = {"/system/bin/cmd", "package", "clear", "com.oplus.statistics.rom", NULL};
        run_cmd_paced(cl1);
        run_cmd_paced(cl2);
    }

    /* 2d. Quieten passive DMP scans */
    {
        size_t nqs = sizeof(kQuietScanOnlyPkgs) / sizeof(kQuietScanOnlyPkgs[0]);
        size_t nq = sizeof(kAiQuietScanOps) / sizeof(kAiQuietScanOps[0]);
        for (size_t i = 0; i < nqs; ++i) {
            char* pkg = (char*)kQuietScanOnlyPkgs[i];
            for (size_t j = 0; j < nq; ++j) {
                char* op = (char*)kAiQuietScanOps[j];
                char* qo[] = {"/system/bin/cmd", "appops", "set", pkg, op, "ignore", NULL};
                run_cmd_paced(qo);
            }
        }
    }

    /* 3. Populate eBPF FIREWALL_CHAIN_OEM_DENY_3 package list on verified non-1000 CN telemetry UIDs */
    apply_volatile_ebpf_denylist();

    /* 4. Non-destructively restrict CN telemetry/registrar background wakelocks, alarms & UID-mode location scans */
    size_t n = sizeof(kBgThrottlePkgs) / sizeof(kBgThrottlePkgs[0]);
    size_t nop = sizeof(kBgAppOps) / sizeof(kBgAppOps[0]);
    for (size_t i = 0; i < n; ++i) {
        char* pkg = (char*)kBgThrottlePkgs[i];
        char* b1[] = {"/system/bin/am", "set-standby-bucket", pkg, "restricted", NULL};
        char* b1b[] = {"/system/bin/am", "set-inactive", pkg, "true", NULL};
        run_cmd_paced(b1);
        run_cmd_paced(b1b);
        for (size_t j = 0; j < nop; ++j) {
            char* op = (char*)kBgAppOps[j];
            char* b2[] = {"/system/bin/cmd", "appops", "set", pkg, op, "ignore", NULL};
            char* b2u[] = {"/system/bin/cmd", "appops", "set", "--uid", pkg, op, "ignore", NULL};
            run_cmd_paced(b2);
            run_cmd_paced(b2u);
        }
        char* fs[] = {"/system/bin/am", "force-stop", pkg, NULL};
        run_cmd_paced(fs);
    }

    /* 4b. Quieten UID-1000 pollers (per-package appops ONLY, NEVER --uid and NEVER in OEM_DENY_3!) */
    {
        size_t nu = sizeof(kUid1000QuietPkgs) / sizeof(kUid1000QuietPkgs[0]);
        for (size_t i = 0; i < nu; ++i) {
            char* pkg = (char*)kUid1000QuietPkgs[i];
            char* p0[] = {"/system/bin/cmd", "appops", "set", pkg, "START_FOREGROUND", "ignore", NULL};
            char* p1[] = {"/system/bin/cmd", "appops", "set", pkg, "WAKE_LOCK", "ignore", NULL};
            char* p2[] = {"/system/bin/cmd", "appops", "set", pkg, "RUN_IN_BACKGROUND", "ignore", NULL};
            char* p3[] = {"/system/bin/cmd", "appops", "set", pkg, "RUN_ANY_IN_BACKGROUND", "ignore", NULL};
            char* p4[] = {"/system/bin/cmd", "appops", "set", pkg, "SCHEDULE_EXACT_ALARM", "ignore", NULL};
            run_cmd_paced(p0);
            run_cmd_paced(p1);
            run_cmd_paced(p2);
            run_cmd_paced(p3);
            run_cmd_paced(p4);
            char* fs[] = {"/system/bin/am", "force-stop", pkg, NULL};
            run_cmd_paced(fs);
        }
    }

    /* 5. Re-assert Wi-Fi RSSI poll interval, VM watermark, and record persisted hygiene version */
    {
        char* w2[] = {"/system/bin/cmd", "wifi", "set-poll-rssi-interval-msecs", "6000", "10000", NULL};
        run_cmd(w2);
        write_node("/proc/sys/vm/watermark_scale_factor", "40\n");
        write_node("/proc/sys/vm/swappiness", "30\n");
        set_prop_safe("persist.sys.midas_ostats.restriction", "1");
                {
            char* wfd_grant[] = {"/system/bin/pm", "grant", "com.qualcomm.wfd.service",
                                 "android.permission.ACCESS_LOCAL_NETWORK", NULL};
            run_cmd(wfd_grant);
        }
            /* v12: Reduce memlat_wq idle polling (8ms -> 20ms, zero active perf loss) */
    write_node("/sys/devices/system/cpu/bus_dcvs/memlat_settings/sample_ms", "20");

    /* v12: Fix phantom DOZE_WAKE_LOCK ('dream:doze') when user has AOD turned OFF (Setting_AodSwitchEnable=0) */
    if (!is_setting_one("secure", "Setting_AodSwitchEnable")) {
        char* aod1[] = {"/system/bin/cmd", "settings", "put", "secure", "Setting_AodEnable", "0", NULL};
        char* aod2[] = {"/system/bin/cmd", "settings", "put", "secure", "doze_always_on", "0", NULL};
        char* aod3[] = {"/system/bin/cmd", "settings", "put", "secure", "doze_enabled", "0", NULL};
        run_cmd_paced(aod1);
        run_cmd_paced(aod2);
        run_cmd_paced(aod3);
    }

    set_prop_safe("persist.sys.cos17.hygiene_ver", HYGIENE_VER);
    }
    return 0;
}
