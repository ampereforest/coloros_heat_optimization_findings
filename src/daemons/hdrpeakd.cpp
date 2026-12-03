/*
 * Event-driven Xiaomi 15 (dada / o3_42_0d_0a) HDR Peak Brightness Daemon (hdrpeakd v2)
 *
 * Zero-polling when idle (infinite pthread_cond_wait when SDR / screen-off / keyguard).
 * Uses libbinder_ndk.so to register android.gui.IHdrLayerInfoListener with SurfaceFlingerAIDL,
 * tracks persist.sys.oplus.{hdr_peak_level,sdr2hdr_enable,sdr2hdr_level,keyguard.showing} via
 * __system_property_wait() futexes, drives Xiaomi o3_42_0d_0a HBM via disp_param "22 <dbv>",
 * and syncs vendor.xiaomi.hardware.displayfeature_aidl.IDisplayFeature/default.
 *
 * v2 Fix (Batch-13):
 *   Android SurfaceFlinger reports maxDesiredHdrSdrRatio = 10000/203 = 49.261 for BT2020_ITU_PQ
 *   video layers (YouTube HDR), even though SurfaceFlinger's own DisplayDevice composes at
 *   ITU-R BT.2408 1000/203 = 4.926108x headroom (dimming SDR UI layers by 1/4.926108 = 0.2030).
 *   Old hdrpeakd multiplied sdr_nits * 49.261 -> DBV 8191 (3200 nits), making SDR UI 8.1x too
 *   bright (650 nits instead of 80 nits!).
 *   v2 clamps PQ/unbounded ratios (> 8.0f) to 4.926108f (1000.0f / 203.0f) so hardware panel
 *   luminance matches SurfaceFlinger's SDR dimming factor 1:1 (SDR UI stays 1.00x at every
 *   brightness level while HDR highlights reach full 4.93x -> up to 3200-nit peak), while
 *   preserving Gallery Ultra HDR (desiredRatio ~ 2.0..4.9) and HDR Level slider (50..125%)!
 */
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
extern "C" {
uint32_t __system_property_area_serial(void);
uint32_t __system_property_serial(const prop_info* pi);
}
#include <time.h>
#include <unistd.h>

static constexpr const char* kDispParamPath  = "/sys/class/mi_display/disp-DSI-0/disp_param";
static constexpr const char* kBrightnessPath = "/sys/class/backlight/panel0-backlight/brightness";
static constexpr const char* kBlPowerPath    = "/sys/class/backlight/panel0-backlight/bl_power";

static constexpr const char* kPropHdrLevel   = "persist.sys.oplus.hdr_peak_level";
static constexpr const char* kPropSdr2HdrEn  = "persist.sys.oplus.sdr2hdr_enable";
static constexpr const char* kPropSdr2HdrLvl = "persist.sys.oplus.sdr2hdr_level";
static constexpr const char* kPropKeyguard   = "persist.sys.oplus.keyguard.showing";

static constexpr const char* kSfServiceName  = "SurfaceFlingerAIDL";
static constexpr const char* kSfIface        = "android.gui.ISurfaceComposer";
static constexpr const char* kHdrListenerIf  = "android.gui.IHdrLayerInfoListener";
static constexpr const char* kDfServiceName  = "vendor.xiaomi.hardware.displayfeature_aidl.IDisplayFeature/default";
static constexpr const char* kDfIface        = "vendor.xiaomi.hardware.displayfeature_aidl.IDisplayFeature";

static constexpr float kPqMatchedRatio       = 1000.0f / 203.0f; /* 4.926108f == SF ITU-R BT.2408 ratio */
static constexpr float kPqRatioThreshold     = 8.0f;
static constexpr int   kSdrMaxDbv            = 2173;             /* 0x87d */
static constexpr int   kHbmMaxDbv            = 8191;             /* 0x1fff */
static constexpr int   kSdr2HdrMaxDbv        = 6200;             /* 0x1838 */

/* libbinder_ndk dynamic symbols (stable across Android 14-17 without vendor headers) */
using WaitForServiceFn = AIBinder* (*)(const char*);
using CheckServiceFn   = AIBinder* (*)(const char*);
using SetMaxThreadsFn  = bool (*)(uint32_t);
using StartPoolFn      = void (*)();

static WaitForServiceFn g_wait_for_service = nullptr;
static CheckServiceFn   g_check_service    = nullptr;

static int g_disp_fd       = -1;
static int g_bl_fd         = -1;
static int g_bl_power_fd   = -1;

static AIBinder_Class* g_df_class  = nullptr;
static AIBinder*       g_df_binder = nullptr;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cond = PTHREAD_COND_INITIALIZER;

static volatile sig_atomic_t g_stop = 0;

static int   g_hdr_layers      = 0;
static float g_hdr_ratio       = 1.0f;
static int   g_hdr_peak_level  = 100;
static int   g_hdr_cap_dbv     = kHbmMaxDbv;
static int   g_sdr2hdr_enable  = 0;
static int   g_sdr2hdr_level   = 50;
static bool  g_keyguard_show   = false;
static bool  g_state_clean     = false;

static bool  g_in_hdr_mode     = false;
static int   g_saved_sdr_dbv   = 0;
static int   g_last_disp_dbv   = -1;
static int   g_last_df_level   = -1;

static void on_signal(int) {
    g_stop = 1;
    pthread_cond_broadcast(&g_cond);
}

static int read_sysfs_int(int fd, int fallback) {
    if (fd < 0) return fallback;
    char buf[32];
    ssize_t n = pread(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return fallback;
    buf[n] = '\0';
    return atoi(buf);
}

static bool write_disp_dbv(int dbv) {
    if (g_disp_fd < 0) return false;
    if (dbv == g_last_disp_dbv) return true;
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "22 %d\n", dbv);
    if (len < 1) return false;
    ssize_t wr = pwrite(g_disp_fd, buf, (size_t)len, 0);
    if (wr == len) {
        g_last_disp_dbv = dbv;
        return true;
    }
    return false;
}

/* Exact Xiaomi 15 (o3_42_0d_0a) 3-segment piecewise DBV <-> 0.1-nit LUT */
static int dbv_to_nits_x10(int dbv) {
    if (dbv < 8) return 20;
    if (dbv <= 2173) {
        return 20 + (int)(((int64_t)(dbv - 7) * 7206) / 2166);
    }
    if (dbv <= 6142) {
        return 7226 + (int)(((int64_t)(dbv - 2173) * 10774) / 3969);
    }
    if (dbv >= 8191) return 32000;
    return 18000 + (int)(((int64_t)(dbv - 6142) * 14000) / 2049);
}

static int nits_x10_to_dbv(int64_t nits_x10) {
    if (nits_x10 <= 20) return 7;
    if (nits_x10 <= 7226) {
        return 7 + (int)(((nits_x10 - 20) * 2166) / 7206);
    }
    if (nits_x10 <= 18000) {
        return 2173 + (int)(((nits_x10 - 7226) * 3969) / 10774);
    }
    if (nits_x10 >= 32000) return 8191;
    return 6142 + (int)(((nits_x10 - 18000) * 2049) / 14000);
}

static int calc_hdr_cap_dbv(int level) {
    if (level <= 50) return 2800;
    if (level <= 75) return 2800 + ((level - 50) * 2400) / 25;
    if (level <= 100) return 5200 + ((level - 75) * 2991) / 25;
    return kHbmMaxDbv;
}

static int calc_sdr2hdr_dbv(int sdr_dbv, int sdr2hdr_en, int sdr2hdr_lvl, int hdr_lvl) {
    if (!sdr2hdr_en || sdr2hdr_lvl < 1) return sdr_dbv;
    int sdr_nits = dbv_to_nits_x10(sdr_dbv);
    int pct = 100 + (sdr2hdr_lvl * hdr_lvl) / 100;
    int64_t target_nits = ((int64_t)sdr_nits * pct) / 100;
    int dbv = nits_x10_to_dbv(target_nits);
    if (dbv > kSdr2HdrMaxDbv) dbv = kSdr2HdrMaxDbv;
    if (dbv < sdr_dbv) dbv = sdr_dbv;
    return dbv;
}

static void set_df_feature(int feature_id, int value) {
    if (g_df_binder && !AIBinder_isAlive(g_df_binder)) {
        AIBinder_decStrong(g_df_binder);
        g_df_binder = nullptr;
    }
    if (!g_df_binder && g_check_service && g_df_class) {
        AIBinder* b = g_check_service(kDfServiceName);
        if (b) {
            if (AIBinder_associateClass(b, g_df_class)) {
                g_df_binder = b;
            } else {
                AIBinder_decStrong(b);
            }
        }
    }
    if (!g_df_binder) return;

    AParcel* in = nullptr;
    AParcel* out = nullptr;
    if (AIBinder_prepareTransaction(g_df_binder, &in) != STATUS_OK) return;
    AParcel_writeInt32(in, 0);
    AParcel_writeInt32(in, feature_id);
    AParcel_writeInt32(in, value);
    AParcel_writeInt32(in, 255);
    (void)AIBinder_transact(g_df_binder, 7, &in, &out, 0);
    if (out) AParcel_delete(out);
}

static void apply_df_level(int level, bool keep_hdr_mode) {
    if (level == g_last_df_level) return;
    g_last_df_level = level;
    if (level <= 0) {
        set_df_feature(0x46, 0);
        set_df_feature(0x13, 0);
        set_df_feature(0x30, 0);
        set_df_feature(0x01, 0);
        set_df_feature(0x1b, 0);
        set_df_feature(0x33, 0);
        if (!keep_hdr_mode) set_df_feature(0x0a, 0);
    } else if (level == 1) {
        set_df_feature(0x46, 0);
        set_df_feature(0x13, 0);
        set_df_feature(0x30, 0);
        set_df_feature(0x01, 0);
        if (!keep_hdr_mode) set_df_feature(0x0a, 0);
        set_df_feature(0x33, 1);
        set_df_feature(0x1b, 1);
    } else if (level == 2) {
        set_df_feature(0x46, 0);
        set_df_feature(0x13, 0);
        if (!keep_hdr_mode) set_df_feature(0x0a, 0);
        set_df_feature(0x33, 1);
        set_df_feature(0x1b, 1);
        set_df_feature(0x01, 1);
        set_df_feature(0x30, 1);
    } else {
        set_df_feature(0x33, 1);
        set_df_feature(0x1b, 1);
        set_df_feature(0x01, 1);
        set_df_feature(0x30, 1);
        set_df_feature(0x0a, 1);
        set_df_feature(0x13, 1);
        set_df_feature(0x46, 1);
    }
}

static int df_level_for_config(int hdr_lvl, int sdr2hdr_en, int sdr2hdr_lvl) {
    if (hdr_lvl > 119) return 3;
    if (hdr_lvl > 109) return 2;
    if (hdr_lvl > 100) return 1;
    return (sdr2hdr_en && sdr2hdr_lvl > 0) ? 1 : 0;
}

static void exit_hdr_mode(int sdr2hdr_en, int sdr2hdr_lvl, int hdr_lvl) {
    int cur_bl = read_sysfs_int(g_bl_fd, 0);
    int sdr_dbv = (g_saved_sdr_dbv > 0) ? g_saved_sdr_dbv : cur_bl;
    if (sdr_dbv < 0) sdr_dbv = 0;
    if (sdr_dbv > kSdrMaxDbv) sdr_dbv = kSdrMaxDbv;
    g_saved_sdr_dbv = sdr_dbv;

    int target = calc_sdr2hdr_dbv(sdr_dbv, sdr2hdr_en, sdr2hdr_lvl, hdr_lvl);
    write_disp_dbv(target);

    if (cur_bl > sdr_dbv && g_bl_fd >= 0) {
        char buf[24];
        int len = snprintf(buf, sizeof(buf), "%d\n", sdr_dbv);
        if (len > 0) (void)pwrite(g_bl_fd, buf, (size_t)len, 0);
    }
    g_in_hdr_mode = false;
    set_df_feature(0x0a, 0);
    apply_df_level(0, false);
}

static int read_prop_int(const char* name, int def_val) {
    char val[PROP_VALUE_MAX] = {};
    if (__system_property_get(name, val) < 1) return def_val;
    char* end = nullptr;
    long v = strtol(val, &end, 10);
    if (!end || *end != '\0') return def_val;
    return (int)v;
}

static void refresh_props_locked() {
    int lvl = read_prop_int(kPropHdrLevel, 100);
    if (lvl < 50) lvl = 50;
    if (lvl > 125) lvl = 125;
    g_hdr_peak_level = lvl;
    g_hdr_cap_dbv = calc_hdr_cap_dbv(lvl);

    g_sdr2hdr_enable = (read_prop_int(kPropSdr2HdrEn, 0) == 1) ? 1 : 0;

    int s2h = read_prop_int(kPropSdr2HdrLvl, 50);
    if (s2h < 0) s2h = 0;
    if (s2h > 100) s2h = 100;
    g_sdr2hdr_level = s2h;

    char kg[PROP_VALUE_MAX] = {};
    __system_property_get(kPropKeyguard, kg);
    g_keyguard_show = (strcmp(kg, "true") == 0);
}

static void* prop_watcher_thread(void* arg) {
    const char* prop_name = static_cast<const char*>(arg);
    uint32_t area_serial = __system_property_area_serial();
    const prop_info* pi = nullptr;
    uint32_t serial = 0;

    while (!g_stop) {
        if (!pi) {
            pi = __system_property_find(prop_name);
            if (!pi) {
                uint32_t next = area_serial;
                __system_property_wait(nullptr, area_serial, &next, nullptr);
                area_serial = next;
                continue;
            }
            serial = __system_property_serial(pi);
            pthread_mutex_lock(&g_lock);
            refresh_props_locked();
            g_state_clean = false;
            pthread_cond_signal(&g_cond);
            pthread_mutex_unlock(&g_lock);
        }
        uint32_t next = serial;
        __system_property_wait(pi, serial, &next, nullptr);
        serial = next;
        pthread_mutex_lock(&g_lock);
        refresh_props_locked();
        g_state_clean = false;
        pthread_cond_signal(&g_cond);
        pthread_mutex_unlock(&g_lock);
    }
    return nullptr;
}

static void* noop_create(void*) { return nullptr; }
static void  noop_destroy(void*) {}
static binder_status_t noop_transact(AIBinder*, transaction_code_t, const AParcel*, AParcel*) {
    return STATUS_UNKNOWN_TRANSACTION;
}

static binder_status_t hdr_listener_transact(
        AIBinder*, transaction_code_t code, const AParcel* in, AParcel*) {
    if (code != FIRST_CALL_TRANSACTION) {
        return STATUS_UNKNOWN_TRANSACTION;
    }
    int32_t num_layers = 0, max_w = 0, max_h = 0, flags = 0;
    float desired_ratio = 1.0f;
    AParcel_readInt32(in, &num_layers);
    AParcel_readInt32(in, &max_w);
    AParcel_readInt32(in, &max_h);
    AParcel_readInt32(in, &flags);
    AParcel_readFloat(in, &desired_ratio);

    if (num_layers < 1 || !isfinite(desired_ratio) || desired_ratio < 1.5f) {
        num_layers = 0;
        desired_ratio = 1.0f;
    } else if (desired_ratio > kPqRatioThreshold) {
        /* BT2020_ITU_PQ reports 10000/203 (49.261), while SurfaceFlinger composes at
         * ITU-R BT.2408 1000/203 (4.926108) and dims SDR UI layers by 1/4.926108 = 0.2030.
         * Matching SF's exact 4.926108 ratio keeps SDR UI at 1.00x (zero washout/brightening)
         * while letting HDR highlights use the full headroom up to 3200 nits! */
        desired_ratio = kPqMatchedRatio;
    }

    pthread_mutex_lock(&g_lock);
    if (num_layers != g_hdr_layers || fabsf(desired_ratio - g_hdr_ratio) > 0.02f) {
        g_hdr_layers = num_layers;
        g_hdr_ratio = desired_ratio;
        g_state_clean = false;
        pthread_cond_signal(&g_cond);
    }
    pthread_mutex_unlock(&g_lock);
    return STATUS_OK;
}

static bool register_hdr_listener(AIBinder_Class* sf_class, AIBinder* listener) {
    if (!g_wait_for_service || !sf_class || !listener) return false;
    AIBinder* sf = g_wait_for_service(kSfServiceName);
    if (!sf) return false;
    if (!AIBinder_associateClass(sf, sf_class)) {
        AIBinder_decStrong(sf);
        return false;
    }

    /* 1. getPhysicalDisplayIds() (code 6) */
    AParcel* in = nullptr;
    AParcel* out = nullptr;
    int64_t display_id = 0;
    bool ok = false;
    if (AIBinder_prepareTransaction(sf, &in) == STATUS_OK &&
        AIBinder_transact(sf, 6, &in, &out, 0) == STATUS_OK && out) {
        int32_t exc = 0, count = 0;
        if (AParcel_readInt32(out, &exc) == STATUS_OK && exc == 0 &&
            AParcel_readInt32(out, &count) == STATUS_OK && count >= 1 &&
            AParcel_readInt64(out, &display_id) == STATUS_OK) {
            ok = true;
        }
        AParcel_delete(out);
    }
    if (!ok) {
        AIBinder_decStrong(sf);
        return false;
    }

    /* 2. getPhysicalDisplayToken(display_id) (code 7) */
    in = nullptr;
    out = nullptr;
    AIBinder* display_token = nullptr;
    if (AIBinder_prepareTransaction(sf, &in) == STATUS_OK) {
        AParcel_writeInt64(in, display_id);
        if (AIBinder_transact(sf, 7, &in, &out, 0) == STATUS_OK && out) {
            int32_t exc = 0;
            if (AParcel_readInt32(out, &exc) == STATUS_OK && exc == 0) {
                AParcel_readStrongBinder(out, &display_token);
            }
            AParcel_delete(out);
        }
    }
    if (!display_token) {
        AIBinder_decStrong(sf);
        return false;
    }

    /* 3. addHdrLayerInfoListener(display_token, listener) (code 56 = 0x38) */
    in = nullptr;
    out = nullptr;
    bool registered = false;
    if (AIBinder_prepareTransaction(sf, &in) == STATUS_OK) {
        AParcel_writeStrongBinder(in, display_token);
        AParcel_writeStrongBinder(in, listener);
        if (AIBinder_transact(sf, 0x38, &in, &out, 0) == STATUS_OK && out) {
            int32_t exc = 0;
            if (AParcel_readInt32(out, &exc) == STATUS_OK && exc == 0) {
                registered = true;
            }
            AParcel_delete(out);
        }
    }
    AIBinder_decStrong(display_token);
    AIBinder_decStrong(sf);
    return registered;
}

static int compute_target_hdr_dbv(int sdr_dbv, float ratio, int hdr_lvl, int cap_dbv) {
    /* Scale effective ratio by hdr_peak_level (50..125%; at default 100% -> 1.00x exact match) */
    double eff_ratio = (double)ratio * ((double)hdr_lvl / 100.0);
    if (eff_ratio < 1.0) eff_ratio = 1.0;

    int sdr_nits = dbv_to_nits_x10(sdr_dbv);
    int64_t target_nits = (int64_t)llround((double)sdr_nits * eff_ratio);
    if (target_nits > 32000) target_nits = 32000;

    int target_dbv = nits_x10_to_dbv(target_nits);
    if (target_dbv > cap_dbv) target_dbv = cap_dbv;
    if (target_dbv < sdr_dbv) target_dbv = sdr_dbv;
    return target_dbv;
}

int main() {
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGHUP, on_signal);

    g_disp_fd = open(kDispParamPath, O_RDWR | O_CLOEXEC);
    if (g_disp_fd < 0) return 0;
    g_bl_fd = open(kBrightnessPath, O_RDWR | O_CLOEXEC);
    g_bl_power_fd = open(kBlPowerPath, O_RDONLY | O_CLOEXEC);

    if (getuid() == 0) {
        (void)setgid(1000);
        (void)setuid(1000);
    }

    void* binder_dl = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (!binder_dl) return 1;
    g_wait_for_service = reinterpret_cast<WaitForServiceFn>(dlsym(binder_dl, "AServiceManager_waitForService"));
    g_check_service    = reinterpret_cast<CheckServiceFn>(dlsym(binder_dl, "AServiceManager_checkService"));
    auto set_max_thr   = reinterpret_cast<SetMaxThreadsFn>(dlsym(binder_dl, "ABinderProcess_setThreadPoolMaxThreadCount"));
    auto start_pool    = reinterpret_cast<StartPoolFn>(dlsym(binder_dl, "ABinderProcess_startThreadPool"));
    if (!g_wait_for_service || !start_pool) return 1;

    AIBinder_Class* sf_class = AIBinder_Class_define(kSfIface, noop_create, noop_destroy, noop_transact);
    g_df_class = AIBinder_Class_define(kDfIface, noop_create, noop_destroy, noop_transact);

    if (set_max_thr) set_max_thr(2);
    start_pool();

    pthread_mutex_lock(&g_lock);
    refresh_props_locked();
    pthread_mutex_unlock(&g_lock);

    const char* watched_props[] = {kPropHdrLevel, kPropSdr2HdrEn, kPropSdr2HdrLvl, kPropKeyguard};
    for (const char* p : watched_props) {
        pthread_t th;
        if (pthread_create(&th, nullptr, prop_watcher_thread, const_cast<char*>(p)) == 0) {
            pthread_detach(th);
        }
    }

    AIBinder_Class* listener_cls = AIBinder_Class_define(
        kHdrListenerIf, noop_create, noop_destroy, hdr_listener_transact);
    AIBinder* listener = AIBinder_new(listener_cls, nullptr);

    while (!g_stop) {
        if (register_hdr_listener(sf_class, listener)) break;
        sleep(2);
    }

    /* Seed initial SDR DBV */
    if (!g_stop) {
        int cur_bl = read_sysfs_int(g_bl_fd, 0);
        if (cur_bl >= 2) {
            g_saved_sdr_dbv = (cur_bl > kSdrMaxDbv) ? kSdrMaxDbv : cur_bl;
            int init_dbv = calc_sdr2hdr_dbv(g_saved_sdr_dbv, g_sdr2hdr_enable, g_sdr2hdr_level, g_hdr_peak_level);
            write_disp_dbv(init_dbv);
        }
    }

    while (!g_stop) {
        pthread_mutex_lock(&g_lock);
        while (!g_stop && g_state_clean) {
            if (!g_in_hdr_mode && !g_sdr2hdr_enable) {
                /* 100% idle: ZERO polling, infinite futex sleep until HDR or prop event! */
                pthread_cond_wait(&g_cond, &g_lock);
            } else {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 250000000L; /* 250ms brightness slider tracking ONLY while HDR/SDR2HDR active */
                if (ts.tv_nsec >= 1000000000L) {
                    ts.tv_sec += 1;
                    ts.tv_nsec -= 1000000000L;
                }
                if (pthread_cond_timedwait(&g_cond, &g_lock, &ts) == ETIMEDOUT) break;
            }
        }
        int hdr_layers = g_hdr_layers;
        float hdr_ratio = g_hdr_ratio;
        int hdr_lvl = g_hdr_peak_level;
        int hdr_cap = g_hdr_cap_dbv;
        int sdr2hdr_en = g_sdr2hdr_enable;
        int sdr2hdr_lvl = g_sdr2hdr_level;
        bool kg_show = g_keyguard_show;
        g_state_clean = true;
        pthread_mutex_unlock(&g_lock);

        if (g_stop) break;

        int cur_bl = read_sysfs_int(g_bl_fd, 0);
        int bl_power = read_sysfs_int(g_bl_power_fd, 0);

        /* Screen off or brightness == 0 */
        if (cur_bl < 1 || bl_power != 0) {
            if (g_in_hdr_mode) {
                exit_hdr_mode(sdr2hdr_en, sdr2hdr_lvl, hdr_lvl);
            } else if (g_last_df_level > 0) {
                apply_df_level(0, false);
            }
            continue;
        }

        int sdr_clamped = (cur_bl > kSdrMaxDbv) ? kSdrMaxDbv : cur_bl;

        /* Active HDR path (suppressed on lockscreen) */
        if (hdr_layers >= 1 && !kg_show) {
            if (g_in_hdr_mode) {
                /* Track manual brightness slider changes while in HDR */
                if (cur_bl >= 2 && abs(sdr_clamped - g_saved_sdr_dbv) >= 6) {
                    g_saved_sdr_dbv = sdr_clamped;
                }
                int df_lvl = df_level_for_config(hdr_lvl, sdr2hdr_en, sdr2hdr_lvl);
                apply_df_level(df_lvl, true);
                int target = compute_target_hdr_dbv(g_saved_sdr_dbv, hdr_ratio, hdr_lvl, hdr_cap);
                int cur_disp = g_last_disp_dbv;
                if (cur_disp < 1) {
                    write_disp_dbv(target);
                } else {
                    int diff = abs(target - cur_disp);
                    int hyst = cur_disp >> 3;
                    if (hyst < 24) hyst = 24;
                    if (diff > hyst || (target == g_saved_sdr_dbv && target != cur_disp)) {
                        write_disp_dbv(target);
                    }
                }
            } else {
                /* Entering HDR: smooth 6-step ramp (60ms total) */
                if (cur_bl >= 2) g_saved_sdr_dbv = sdr_clamped;
                int base_dbv = calc_sdr2hdr_dbv(g_saved_sdr_dbv, sdr2hdr_en, sdr2hdr_lvl, hdr_lvl);
                int start_dbv = (g_last_disp_dbv > base_dbv) ? g_last_disp_dbv : base_dbv;
                int target = compute_target_hdr_dbv(g_saved_sdr_dbv, hdr_ratio, hdr_lvl, hdr_cap);
                g_in_hdr_mode = true;

                int df_lvl = df_level_for_config(hdr_lvl, sdr2hdr_en, sdr2hdr_lvl);
                apply_df_level(df_lvl, true);

                if (target > start_dbv) {
                    struct timespec step_ts = {0, 10000000L}; /* 10ms x 6 = 60ms smooth ramp */
                    for (int s = 1; s <= 6 && !g_stop; ++s) {
                        if (read_sysfs_int(g_bl_power_fd, 0) != 0) break;
                        if (read_sysfs_int(g_bl_fd, 0) < 1) break;
                        int step_dbv = (s == 6) ? target : (start_dbv + ((target - start_dbv) * s) / 6);
                        if (!write_disp_dbv(step_dbv)) break;
                        if (step_dbv == target) break;
                        nanosleep(&step_ts, nullptr);
                    }
                } else {
                    write_disp_dbv(target);
                }
                set_df_feature(0x0a, 1);
            }
        } else {
            /* SDR path */
            if (g_in_hdr_mode) {
                exit_hdr_mode(sdr2hdr_en, sdr2hdr_lvl, hdr_lvl);
            } else if (cur_bl >= 2) {
                g_saved_sdr_dbv = sdr_clamped;
                int target = calc_sdr2hdr_dbv(sdr_clamped, sdr2hdr_en, sdr2hdr_lvl, hdr_lvl);
                if (g_last_disp_dbv < 0 || abs(target - g_last_disp_dbv) >= 5) {
                    write_disp_dbv(target);
                }
            }
        }
    }

    if (g_in_hdr_mode) {
        exit_hdr_mode(0, 0, 100);
    }
    if (g_df_binder) AIBinder_decStrong(g_df_binder);
    if (listener) AIBinder_decStrong(listener);
    if (g_disp_fd >= 0) close(g_disp_fd);
    if (g_bl_fd >= 0) close(g_bl_fd);
    if (g_bl_power_fd >= 0) close(g_bl_power_fd);
    return 0;
}
