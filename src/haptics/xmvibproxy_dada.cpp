// xmvibproxy_dada.cpp (v4.4) — Xiaomi 15 (dada) Haptics Proxy
// Re-based on haptics_r2_v1 + cos17_dada_haptics_v1.40 tactile architecture:
// Routes all 3 minimalist Settings Haptics Style stops onto Xiaomi's soft-onset, cushioned,
// F0-compatible factory AAC/RichTap /odm/firmware/*_P_RTP.bin waveforms (88_launcherIconSelection,
// 166_feedbackNeutral, 410_longpress, 202_BoundaryBottom, 162/163_GestureBack*, 210_FingerprintUnlock)
// with dynamic live /sys/class/qcom-haptics/fifo_vmax calibration and a smooth convex keyboard
// voltage curve (1,150 mV -> 2,685 mV -> 4,800 mV) strictly below the LRA metallic spring-ringing
// ("eng!") threshold. Calls retain the <= 4,150-4,350 mV soft-attack/release anti-rattle envelope.
//
// Zero stale slider cache (live linearmotor + OplusPrebakedSegment strength on every request).
// Zero background polling threads. Zero FF_GAIN writes during active playback (zero rc=-16 EBUSY).
// Bounded boot-only checkService() discovery (zero waitForService SELinux AVCs).
// Rebootless 3-preset switching via debug.dada.haptics.profile + cold-boot persistence via
// persist.vendor.audio.dada_haptics_profile (SELinux vendor_audio_prop).

#include <android/log.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>

#define TAG "XmVibProxy"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define ALOGD(...) __android_log_print(ANDROID_LOG_DEBUG, TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

// --- Opaque libbinder_ndk types ---
struct AIBinder;
struct AIBinder_Class;
struct AIBinder_DeathRecipient;
struct AParcel;

typedef int32_t binder_status_t;
typedef int32_t binder_exception_t;
typedef uint32_t transaction_code_t;
typedef uint32_t binder_flags_t;

typedef void* (*AIBinder_Class_onCreate)(void* args);
typedef void (*AIBinder_Class_onDestroy)(void* userData);
typedef binder_status_t (*AIBinder_Class_onTransact)(
    AIBinder* binder, transaction_code_t code, const AParcel* in, AParcel* out);
typedef void (*AIBinder_DeathRecipient_onBinderDied)(void* cookie);
typedef bool (*AParcel_int32ArrayAllocator)(void* arrayData, int32_t length, int32_t** outBuffer);

enum : binder_status_t {
    STATUS_OK = 0,
    STATUS_UNKNOWN_ERROR = -2147483647 - 1,
    STATUS_BAD_VALUE = -22,
    STATUS_DEAD_OBJECT = -32,
};
enum : binder_flags_t {
    FLAG_ONEWAY = 1,
};

struct BinderApi {
    AIBinder_Class* (*Class_define)(const char*, AIBinder_Class_onCreate, AIBinder_Class_onDestroy, AIBinder_Class_onTransact);
    AIBinder* (*new_binder)(const AIBinder_Class*, void*);
    void* (*getUserData)(AIBinder*);
    void (*incStrong)(AIBinder*);
    void (*decStrong)(AIBinder*);
    bool (*isRemote)(const AIBinder*);
    bool (*associateClass)(AIBinder*, const AIBinder_Class*);
    bool (*lt)(const AIBinder*, const AIBinder*);
    binder_status_t (*prepareTransaction)(AIBinder*, AParcel**);
    binder_status_t (*transact)(AIBinder*, transaction_code_t, AParcel**, AParcel**, binder_flags_t);
    AIBinder_DeathRecipient* (*DeathRecipient_new)(AIBinder_DeathRecipient_onBinderDied);
    binder_status_t (*linkToDeath)(AIBinder*, AIBinder_DeathRecipient*, void*);
    void (*markVintfStability)(AIBinder*);
    binder_status_t (*getExtension)(AIBinder*, AIBinder**);
    binder_status_t (*setExtension)(AIBinder*, AIBinder*);

    void (*parcel_delete)(AParcel*);
    int32_t (*parcel_getPos)(const AParcel*);
    binder_status_t (*parcel_setPos)(const AParcel*, int32_t);
    int32_t (*parcel_getSize)(const AParcel*);
    binder_status_t (*parcel_appendFrom)(const AParcel*, AParcel*, int32_t, int32_t);
    binder_status_t (*parcel_readInt32)(const AParcel*, int32_t*);
    binder_status_t (*parcel_writeInt32)(AParcel*, int32_t);
    binder_status_t (*parcel_readByte)(const AParcel*, int8_t*);
    binder_status_t (*parcel_writeByte)(AParcel*, int8_t);
    binder_status_t (*parcel_readFloat)(const AParcel*, float*);
    binder_status_t (*parcel_writeFloat)(AParcel*, float);
    binder_status_t (*parcel_readStrongBinder)(const AParcel*, AIBinder**);
    binder_status_t (*parcel_writeStrongBinder)(AParcel*, AIBinder*);
    binder_status_t (*parcel_readInt32Array)(const AParcel*, void*, AParcel_int32ArrayAllocator);
    binder_status_t (*parcel_writeInt32Array)(AParcel*, const int32_t*, int32_t);

    AIBinder* (*checkService)(const char*);
    AIBinder* (*waitForService)(const char*);
    binder_status_t (*addService)(AIBinder*, const char*);
    bool (*setThreadPoolMax)(uint32_t);
    void (*startThreadPool)(void);
    void (*joinThreadPool)(void);
};

static BinderApi B = {};

static bool load_binder_api() {
    void* h = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (!h) {
        ALOGE("dlopen libbinder_ndk.so failed: %s", dlerror());
        return false;
    }
#define LOAD(field, sym)                                           \
    do {                                                           \
        B.field = reinterpret_cast<decltype(B.field)>(dlsym(h, sym)); \
        if (!B.field) {                                            \
            ALOGE("missing symbol %s", sym);                       \
            return false;                                          \
        }                                                          \
    } while (0)
    LOAD(Class_define, "AIBinder_Class_define");
    LOAD(new_binder, "AIBinder_new");
    LOAD(getUserData, "AIBinder_getUserData");
    LOAD(incStrong, "AIBinder_incStrong");
    LOAD(decStrong, "AIBinder_decStrong");
    LOAD(isRemote, "AIBinder_isRemote");
    LOAD(associateClass, "AIBinder_associateClass");
    LOAD(lt, "AIBinder_lt");
    LOAD(prepareTransaction, "AIBinder_prepareTransaction");
    LOAD(transact, "AIBinder_transact");
    LOAD(DeathRecipient_new, "AIBinder_DeathRecipient_new");
    LOAD(linkToDeath, "AIBinder_linkToDeath");
    LOAD(markVintfStability, "AIBinder_markVintfStability");
    LOAD(getExtension, "AIBinder_getExtension");
    LOAD(setExtension, "AIBinder_setExtension");

    LOAD(parcel_delete, "AParcel_delete");
    LOAD(parcel_getPos, "AParcel_getDataPosition");
    LOAD(parcel_setPos, "AParcel_setDataPosition");
    LOAD(parcel_getSize, "AParcel_getDataSize");
    LOAD(parcel_appendFrom, "AParcel_appendFrom");
    LOAD(parcel_readInt32, "AParcel_readInt32");
    LOAD(parcel_writeInt32, "AParcel_writeInt32");
    LOAD(parcel_readByte, "AParcel_readByte");
    LOAD(parcel_writeByte, "AParcel_writeByte");
    LOAD(parcel_readFloat, "AParcel_readFloat");
    LOAD(parcel_writeFloat, "AParcel_writeFloat");
    LOAD(parcel_readStrongBinder, "AParcel_readStrongBinder");
    LOAD(parcel_writeStrongBinder, "AParcel_writeStrongBinder");
    LOAD(parcel_readInt32Array, "AParcel_readInt32Array");
    LOAD(parcel_writeInt32Array, "AParcel_writeInt32Array");

    LOAD(checkService, "AServiceManager_checkService");
    LOAD(waitForService, "AServiceManager_waitForService");
    LOAD(addService, "AServiceManager_addService");
    LOAD(setThreadPoolMax, "ABinderProcess_setThreadPoolMaxThreadCount");
    LOAD(startThreadPool, "ABinderProcess_startThreadPool");
    LOAD(joinThreadPool, "ABinderProcess_joinThreadPool");
#undef LOAD
    return true;
}

static bool i32_vec_alloc(void* data, int32_t len, int32_t** outBuf) {
    auto* v = reinterpret_cast<std::vector<int32_t>*>(data);
    if (len < 0) return false;
    v->resize(static_cast<size_t>(len));
    *outBuf = v->empty() ? nullptr : v->data();
    return true;
}

// --- Monotonic clock helpers ---
static int64_t now_mono_ms() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + ts.tv_nsec / 1000000LL;
}

static struct timespec add_ms(struct timespec ts, int64_t ms) {
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (ms % 1000) * 1000000LL;
    if (ts.tv_nsec >= 1000000000LL) {
        ts.tv_sec += ts.tv_nsec / 1000000000LL;
        ts.tv_nsec %= 1000000000LL;
    }
    return ts;
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// --- Active 3-Stop Tactile Profile (0=Clear & Rich, 1=Buzzy & Rich, 2=Buzzy & Clear) ---
static constexpr const char* PROP_LIVE_PROFILE = "debug.dada.haptics.profile";
static constexpr const char* PROP_PERSIST_PROFILE = "persist.vendor.audio.dada_haptics_profile";
static const char* kProfileNames[3] = {"Soft & Punchy", "Velvet & Plush", "Crisp & Tight"};

static std::atomic<int> g_profile{0};

static void init_profile_from_persist() {
    char buf[PROP_VALUE_MAX] = {};
    if (__system_property_get(PROP_LIVE_PROFILE, buf) > 0 && buf[0] >= '0' && buf[0] <= '2') {
        g_profile.store(buf[0] - '0', std::memory_order_relaxed);
    } else if (__system_property_get(PROP_PERSIST_PROFILE, buf) > 0 && buf[0] >= '0' && buf[0] <= '2') {
        g_profile.store(buf[0] - '0', std::memory_order_relaxed);
    }
    ALOGI("initial tactile profile=%d (%s)", g_profile.load(), kProfileNames[g_profile.load()]);
}

// Called on-demand on incoming vibration requests (~20 ns shared-mem prop read, zero polling loops!)
static int read_active_profile() {
    char buf[PROP_VALUE_MAX] = {};
    if (__system_property_get(PROP_LIVE_PROFILE, buf) > 0 && buf[0] >= '0' && buf[0] <= '2') {
        int p = buf[0] - '0';
        int prev = g_profile.exchange(p, std::memory_order_relaxed);
        if (prev != p) {
            char val[2] = {static_cast<char>('0' + p), '\0'};
            __system_property_set(PROP_PERSIST_PROFILE, val);
            ALOGI("profile switched rebootlessly: %d (%s) -> %d (%s)",
                  prev, kProfileNames[prev], p, kProfileNames[p]);
        }
        return p;
    }
    return g_profile.load(std::memory_order_relaxed);
}

// --- Slot mapping onto Xiaomi factory-calibrated AAC/RichTap /odm/firmware/*_P_RTP.bin ---
enum TactileSlot : int {
    SLOT_KEY_LIGHT = 0,
    SLOT_KEY_MED   = 1,
    SLOT_KEY_STRONG= 2,
    SLOT_NAV_PULL  = 3,
    SLOT_NAV_REL   = 4,
    SLOT_UI_BTN    = 5,
    SLOT_UI_SW     = 6,
    SLOT_UI_DET    = 7,
    SLOT_CALL_BEAT = 8,
    SLOT_HEAVY     = 9,
};

static int slot_to_rtp(int profile, TactileSlot slot) {
    // Genuine factory-calibrated Xiaomi AAC/RichTap /odm/firmware/*_P_RTP.bin waveforms
    // audited at 24 kHz for soft onset (1.0-2.2 ms), low off-resonance >250 Hz content,
    // and full tactile body (zero metallic "eng!" LRA spring ring!):
    static const int kRtp[3][10] = {
        // 0: Soft & Punchy (default — r2_v1 + v1.40 plush-yet-solid character)
        //    KEY_L=166(feedbackNeutral 14.3ms 2.1ms onset) KEY_M=88(launcherIconSelection 15.2ms 105Hz RMS=73.9)
        //    KEY_S=410(longpress 21.3ms 120Hz 3.9%>250Hz) NAV_P=162(GestureBackPull 95Hz)
        //    NAV_R=163(GestureBackRelease 100Hz) BTN=166(feedbackNeutral) SW=88(launcherIconSelection)
        //    DET=178(signalClockUnit gentle micro-tick) CALL=210(FingerprintUnlock <=4150mV) HEAVY=410(longpress)
        {166,  88, 410, 162, 163, 166,  88, 178, 210, 410},
        // 1: Velvet & Plush — extra-cushioned rounded body (zero harshness)
        //    KEY_L=88(launcherIconSelection) KEY_M=202(BoundaryBottom 22.5ms 115Hz 3.9%>250Hz)
        //    KEY_S=163(GestureBackRelease 100Hz) NAV_P=162 NAV_R=163 BTN=88 SW=188(signalTab 105Hz)
        //    DET=183(signalList) CALL=210(<=4350mV) HEAVY=408(dislike 25.8ms 90Hz 0.6%>250Hz)
        { 88, 202, 163, 162, 163,  88, 188, 183, 210, 408},
        // 2: Crisp & Tight — shorter cushioned clicks, strictly below metallic ring voltage
        //    KEY_L=178(signalClockUnit 12.2ms) KEY_M=166(feedbackNeutral 14.3ms 2.1ms onset)
        //    KEY_S=88(launcherIconSelection 15.2ms) NAV_P=166 NAV_R=88 BTN=166 SW=410
        //    DET=178 CALL=410(<=3900mV) HEAVY=410
        {178, 166,  88, 166,  88, 166, 410, 178, 410, 410},
    };
    int p = (profile < 0 || profile > 2) ? 0 : profile;
    return kRtp[p][static_cast<int>(slot)];
}

static int slot_duration_ms(int profile, TactileSlot slot) {
    static const int kDur[3][10] = {
        // 0: Soft & Punchy (exact ceil(byte_len / 24 B/ms) of factory RTPs)
        {15, 16, 22, 31, 24, 15, 16, 13, 27, 22},
        // 1: Velvet & Plush
        {16, 23, 24, 31, 24, 16, 26, 12, 27, 26},
        // 2: Crisp & Tight
        {13, 15, 16, 15, 16, 15, 22, 13, 22, 22},
    };
    int p = (profile < 0 || profile > 2) ? 0 : profile;
    return kDur[p][static_cast<int>(slot)];
}

// Live hardware FIFO rail ceiling (/sys/class/qcom-haptics/fifo_vmax, default 8200 mV on dada).
// Dynamically read at startup so target millivolts hit exact SPMI VMAX_CFG (0xf048) on both
// stock 6.6 (8200 mV) and 6.12 (8200 mV / 9500 mV) kernels with zero overdrive!
static std::atomic<float> g_fifo_vmax_mv{8200.0f};

static float read_hw_fifo_vmax_mv() {
    FILE* f = fopen("/sys/class/qcom-haptics/fifo_vmax", "r");
    if (!f) f = fopen("/sys/class/qcom-haptics/mi_custom_vmax_ctrl", "r");
    if (f) {
        int val = 0;
        if (fscanf(f, "%d", &val) == 1 && val >= 4000 && val <= 10500) {
            fclose(f);
            float fv = static_cast<float>(val);
            g_fifo_vmax_mv.store(fv, std::memory_order_relaxed);
            return fv;
        }
        fclose(f);
    }
    return g_fifo_vmax_mv.load(std::memory_order_relaxed);
}

// Live vendor.xiaomi.hardware.vibratorfeature.service (0x1641c) + qcom-hv-haptics.c:
//   magnitude = amp * 29696.0f + 3071.0f   (amp in [0.05 .. 1.00])
//   vmax_mv   = (magnitude * fifo_vmax_mv) / 32767.0f
static int32_t amp_to_hw_mag(float amp) {
    float a = clampf(amp, 0.05f, 1.00f);
    return static_cast<int32_t>(lroundf(a * 29696.0f + 3071.0f));
}

static int32_t amp_to_hw_mv(float amp) {
    float rail = g_fifo_vmax_mv.load(std::memory_order_relaxed);
    return static_cast<int32_t>(lroundf(static_cast<float>(amp_to_hw_mag(amp)) * rail / 32767.0f));
}

static float mv_to_hw_amp(float target_mv) {
    float rail = g_fifo_vmax_mv.load(std::memory_order_relaxed);
    float mv = clampf(target_mv, 950.0f, 6600.0f);
    float mag = mv * 32767.0f / rail;
    return clampf((mag - 3071.0f) / 29696.0f, 0.05f, 0.85f);
}

// Soft, cushioned, punchy keyboard curve (v4.4): strictly below Xiaomi 15's LRA metallic
// spring-ringing ("eng!") threshold (~5.2V+) while preserving crisp, weighty tactile presence:
//   Min  ( 300 /   0%): 1,150 mV (whisper-soft, feather-light)
//   Low  ( 600 /  14%): 1,470 mV (gentle quiet typing)
//   Mid  (1350 /  50%): 2,685 mV (balanced, cushioned everyday punch)
//   Def  (1800 /  71%): 3,545 mV (plush, solid flagship weight)
//   High (1950 /  79%): 3,850 mV (firm & decisive, zero metallic ring)
//   Max  (2400 / 100%): 4,800 mV (authoritative punch, zero spring buzz!)
static constexpr int32_t kKeyMinMv = 1150;
static constexpr int32_t kKeyMaxMv = 4800;

static float key_mv_from_user_strength(int32_t user_strength) {
    if (user_strength <= 300) return static_cast<float>(kKeyMinMv);
    if (user_strength >= 2400) return static_cast<float>(kKeyMaxMv);
    float u = clampf(static_cast<float>(user_strength - 300) / 2100.0f, 0.0f, 1.0f);
    return static_cast<float>(kKeyMinMv) + static_cast<float>(kKeyMaxMv - kKeyMinMv) * powf(u, 1.25f);
}

static float key_mv_to_hw_amp(float target_mv, int32_t rail_mv) {
    // rail_mv is the validated, positive FIFO rail readback (or the 8200 mV default).
    const float max_mv = static_cast<float>(rail_mv < kKeyMaxMv ? rail_mv : kKeyMaxMv);
    const int32_t mv = static_cast<int32_t>(lroundf(clampf(target_mv, static_cast<float>(kKeyMinMv), max_mv)));
    // Invert vibratorfeature's magnitude = amp * 29696 + 3071 and driver's (mag * rail) / 32767.
    const int32_t mag = static_cast<int32_t>((static_cast<int64_t>(mv) * 32767 + rail_mv - 1) / rail_mv);
    return clampf((mag + 0.25f - 3071.0f) / 29696.0f, 0.05f, 0.72f);
}

// Perceptual convex intensity curve across ColorOS Haptic intensity (300..2400):
//   Low  ( 300 /   0%): ~1,150 mV (whisper-soft, feather-refined — zero coarseness!)
//   Mid  (1200 /  43%): ~2,420 mV (poised, clean everyday flagship tap)
//   Def  (2000 /  81%): ~4,080 mV (plush, crisp, refined punch)
//   High (2400 / 100%): ~5,100 mV (authoritative & solid — zero mechanical end-stop rattle!)
static float base_mv_from_user_strength(int32_t user_strength) {
    if (user_strength <= 0) user_strength = 300;
    float u = clampf(static_cast<float>(user_strength - 300) / 2100.0f, 0.0f, 1.0f);
    float curve = powf(u, 1.35f);
    return 1150.0f + 3950.0f * curve;
}

// Refined per-profile voltage tuning (all 3 styles stay strictly inside linear AAC 8151 sweet spot)
static float profile_voltage_mult(int profile) {
    static const float kProf[3] = {
        1.00f,  // 0: Crisp & Rich   — calibrated reference
        1.04f,  // 1: Smooth & Plush — warm velvety body
        0.94f,  // 2: Tight & Snappy — razor-clean, zero ringing
    };
    return kProf[(profile < 0 || profile > 2) ? 0 : profile];
}

// Per-slot relative tactile hierarchy (keyboard, nav gestures, UI controls & anti-rattle calls)
static float slot_voltage_mult(TactileSlot slot) {
    static const float kSlot[10] = {
        0.84f,  // SLOT_KEY_LIGHT  (v4.4 cushioned light key, <= 4,400 mV)
        0.92f,  // SLOT_KEY_MED    (v4.4 plush solid flagship key, <= 4,800 mV)
        0.96f,  // SLOT_KEY_STRONG (v4.4 weighted backspace/enter, <= 4,800 mV)
        0.64f,  // SLOT_NAV_PULL   (gentle velvety edge pull)
        0.72f,  // SLOT_NAV_REL    (smooth crisp back/home release)
        0.88f,  // SLOT_UI_BTN
        0.92f,  // SLOT_UI_SW
        0.66f,  // SLOT_UI_DET     (ultra-fine slider/picker ticks)
        0.82f,  // SLOT_CALL_BEAT  (rich, clean non-rattling incoming call — unchanged)
        0.94f,  // SLOT_HEAVY
    };
    return kSlot[static_cast<int>(slot)];
}

static float compute_hw_amp_for_slot(int profile, TactileSlot slot, int32_t user_strength,
                                     float rel_mult = 1.0f) {
    float max_cap = 4500.0f;
    switch (slot) {
        case SLOT_KEY_LIGHT:  max_cap = 4400.0f; break;
        case SLOT_KEY_MED:    max_cap = 4800.0f; break;
        case SLOT_KEY_STRONG: max_cap = 4800.0f; break;
        case SLOT_NAV_PULL:   max_cap = (profile == 2) ? 3150.0f : 3400.0f; break;
        case SLOT_NAV_REL:    max_cap = (profile == 2) ? 3450.0f : 3750.0f; break;
        case SLOT_UI_BTN:     max_cap = 4500.0f; break;
        case SLOT_UI_SW:      max_cap = 4600.0f; break;
        case SLOT_UI_DET:     max_cap = 3400.0f; break;
        // Incoming call / ringtone strict anti-rattle ceiling (<= 4,350 mV prevents AAC 8151 end-stop clipping!)
        case SLOT_CALL_BEAT:
            max_cap = (profile == 1) ? 4350.0f : ((profile == 2) ? 3900.0f : 4150.0f);
            break;
        case SLOT_HEAVY:      max_cap = 4700.0f; break;
    }
    float mv = base_mv_from_user_strength(user_strength) *
               profile_voltage_mult(profile) *
               slot_voltage_mult(slot) *
               rel_mult;
    return mv_to_hw_amp(clampf(mv, 1140.0f, max_cap));
}

// --- Global Binder References & State ---
static AIBinder_Class* g_cls_vib = nullptr;
static AIBinder_Class* g_cls_mgr = nullptr;
static AIBinder_Class* g_cls_ext = nullptr;
static AIBinder_Class* g_cls_vcb = nullptr;
static AIBinder_Class* g_cls_rcb = nullptr;
static AIBinder_Class* g_cls_lm  = nullptr;

static AIBinder* g_real_mgr = nullptr;
static AIBinder* g_real_vib_default = nullptr;

static pthread_mutex_t g_vf_mu = PTHREAD_MUTEX_INITIALIZER;
static AIBinder* g_vf_vib = nullptr;  // android.hardware.vibrator.IVibrator/vibratorfeature

static pthread_mutex_t g_lm_mu = PTHREAD_MUTEX_INITIALIZER;
static AIBinder* g_lm_svc = nullptr;  // linearmotor (com.oplus.os.ILinearmotorVibratorService)
static int32_t g_cached_touch_str = 2000;
static int32_t g_cached_ring_str = 2400;
static int64_t g_cached_lm_ms = 0;

static pthread_mutex_t g_wrap_mu = PTHREAD_MUTEX_INITIALIZER;
struct WrapEntry {
    AIBinder* real;
    AIBinder* wrap;
};
static std::vector<WrapEntry> g_wrapped_vibs;

static std::atomic<float> g_last_amp{0.80f};
static std::atomic<int64_t> g_last_transient_ms{0};
static std::atomic<int64_t> g_short_rtp_end_ms{0};
static std::atomic<bool> g_worker_active{false};

// --- Ringtone / Notification Pattern Table (/vendor/etc/xmvibproxy.conf) ---
struct RingSeg {
    int32_t dur_ms;
    int32_t amp255;
};
struct RingPattern {
    int32_t id;
    bool loop;
    int32_t total_ms;
    std::vector<RingSeg> segs;
};
static std::unordered_map<int32_t, RingPattern> g_ring_patterns;

static void load_conf(const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) {
        ALOGW("conf %s not found", path);
        return;
    }
    char line[32768];
    while (fgets(line, sizeof(line), f)) {
        char* s = line;
        while (*s == ' ' || *s == '\t') ++s;
        if (*s == '\0' || *s == '#' || *s == '\n' || *s == '@') continue;
        int32_t id = -1;
        char mode[16] = {};
        int n = 0;
        if (sscanf(s, "%d %15s%n", &id, mode, &n) < 2) continue;
        RingPattern pat;
        pat.id = id;
        pat.loop = (strcmp(mode, "loop") == 0);
        pat.total_ms = 0;
        char* p = s + n;
        while (*p) {
            while (*p == ' ' || *p == '\t') ++p;
            if (*p == '\0' || *p == '\n' || *p == '\r') break;
            int32_t dur = 0, amp = 0, used = 0;
            if (sscanf(p, "%d:%d%n", &dur, &amp, &used) == 2 && used > 0) {
                if (dur > 0) {
                    pat.segs.push_back({dur, amp});
                    pat.total_ms += dur;
                }
                p += used;
            } else {
                while (*p && *p != ' ' && *p != '\t' && *p != '\n') ++p;
            }
        }
        if (!pat.segs.empty()) {
            g_ring_patterns[id] = std::move(pat);
        }
    }
    fclose(f);
    ALOGI("conf %s loaded: patterns=%zu", path, g_ring_patterns.size());
}

// --- Lazy connection to Xiaomi IVibrator/vibratorfeature ---
static AIBinder* get_vf_locked() {
    if (g_vf_vib) return g_vf_vib;
    AIBinder* b = B.checkService("android.hardware.vibrator.IVibrator/vibratorfeature");
    if (b) {
        B.associateClass(b, g_cls_vib);
        g_vf_vib = b;
        float fv = read_hw_fifo_vmax_mv();
        ALOGI("connected IVibrator/vibratorfeature=%p (hw_fifo_vmax=%.0fmV)", b, fv);
    }
    return g_vf_vib;
}

static void reset_vf_locked() {
    if (g_vf_vib) {
        B.decStrong(g_vf_vib);
        g_vf_vib = nullptr;
    }
}

enum class RtpLevel { LegacyAmplitude, KeyTargetMv };

// Pre-upload amplitude + perform on Xiaomi IVibrator/vibratorfeature under one lock.
static bool vf_perform_rtp(int32_t rtp_id, float level, int32_t* out_dur_ms = nullptr,
                           int32_t protect_tail_ms = 0, RtpLevel unit = RtpLevel::LegacyAmplitude,
                           float* applied_amp = nullptr) {
    pthread_mutex_lock(&g_vf_mu);
    AIBinder* vf = get_vf_locked();
    if (!vf) {
        pthread_mutex_unlock(&g_vf_mu);
        return false;
    }
    // Resolve key mV only after connecting: get_vf_locked() may refresh the rail on reconnect.
    const bool is_key = unit == RtpLevel::KeyTargetMv;
    const float amp = is_key
        ? key_mv_to_hw_amp(level, static_cast<int32_t>(g_fifo_vmax_mv.load(std::memory_order_relaxed)))
        : clampf(level, 0.01f, 0.96f);
    if (applied_amp) *applied_amp = amp;

    // 1. Pre-upload amplitude (sets mCurrMagnitudeExtOnce BEFORE EVIOCSFF upload — zero FF_GAIN race!)
    AParcel* in_a = nullptr;
    AParcel* out_a = nullptr;
    binder_status_t amp_status = STATUS_OK;
    bool key_amp_ready = false;
    if (B.prepareTransaction(vf, &in_a) == STATUS_OK) {
        binder_status_t write_status = B.parcel_writeFloat(in_a, amp);
        if (!is_key || write_status == STATUS_OK) {
            amp_status = B.transact(vf, 6 /* setAmplitude */, &in_a, &out_a, 0);
            int32_t ex = -1;
            key_amp_ready = is_key && amp_status == STATUS_OK && out_a &&
                B.parcel_readInt32(out_a, &ex) == STATUS_OK && ex == 0;
        } else {
            B.parcel_delete(in_a);
        }
        if (out_a) B.parcel_delete(out_a);
    }
    if (amp_status == STATUS_DEAD_OBJECT) reset_vf_locked();
    if (amp_status == STATUS_DEAD_OBJECT || (is_key && !key_amp_ready)) {
        // Do not play a v4.3 key RTP at stale/default amplitude; let the caller fall back.
        pthread_mutex_unlock(&g_vf_mu);
        return false;
    }

    // 2. Perform RTP effect (strength byte = 2 STRONG; exact scaling comes from mCurrMagnitudeExtOnce)
    AParcel* in_p = nullptr;
    AParcel* out_p = nullptr;
    bool ok = false;
    bool vf_dead = false;
    if (B.prepareTransaction(vf, &in_p) == STATUS_OK) {
        B.parcel_writeInt32(in_p, rtp_id);
        B.parcel_writeByte(in_p, 2);
        B.parcel_writeStrongBinder(in_p, nullptr);
        binder_status_t st = B.transact(vf, 4 /* perform */, &in_p, &out_p, 0);
        if (st == STATUS_OK && out_p) {
            int32_t ex = -1, dur = 0;
            if (B.parcel_readInt32(out_p, &ex) == STATUS_OK && ex == 0) {
                B.parcel_readInt32(out_p, &dur);
                if (out_dur_ms) *out_dur_ms = dur;
                ok = true;
                if (protect_tail_ms > 0 && protect_tail_ms <= 42) {
                    g_short_rtp_end_ms.store(now_mono_ms() + protect_tail_ms + 3, std::memory_order_relaxed);
                } else {
                    g_short_rtp_end_ms.store(0, std::memory_order_relaxed);
                }
            }
        } else if (st == STATUS_DEAD_OBJECT) {
            reset_vf_locked();
            vf_dead = true;
        }
        if (out_p) B.parcel_delete(out_p);
    }

    // 3. Zero carry-over guarantee (v4.4): immediately clear the SLOT_KEY_* amplitude
    // latch back to safe neutral baseline (0.30f, ~3,000 mV <= call cap) on BOTH success and
    // error paths so key gain can NEVER leak into any subsequent UI or call vibration.
    if (is_key && key_amp_ready && !vf_dead) {
        AParcel* in_r = nullptr;
        AParcel* out_r = nullptr;
        if (B.prepareTransaction(vf, &in_r) == STATUS_OK) {
            if (B.parcel_writeFloat(in_r, 0.30f) == STATUS_OK) {
                binder_status_t rst = B.transact(vf, 6 /* setAmplitude */, &in_r, &out_r, 0);
                if (rst == STATUS_DEAD_OBJECT) reset_vf_locked();
            } else {
                B.parcel_delete(in_r);
            }
            if (out_r) B.parcel_delete(out_r);
        }
    }
    pthread_mutex_unlock(&g_vf_mu);
    return ok;
}

static bool vf_perform_key_rtp(int32_t rtp_id, int32_t user_strength, float rel_amp,
                               float& applied_amp, int32_t* out_dur_ms, int32_t protect_tail_ms,
                               int profile = 0, TactileSlot slot = SLOT_KEY_MED) {
    float slot_mult = (slot == SLOT_KEY_LIGHT) ? 0.90f : ((slot == SLOT_KEY_STRONG) ? 1.06f : 1.00f);
    const float target_mv = key_mv_from_user_strength(user_strength) *
                            profile_voltage_mult(profile) * slot_mult * rel_amp;
    return vf_perform_rtp(rtp_id, target_mv, out_dur_ms, protect_tail_ms,
                          RtpLevel::KeyTargetMv, &applied_amp);
}

static bool vf_on(int32_t ms, float amp) {
    pthread_mutex_lock(&g_vf_mu);
    AIBinder* vf = get_vf_locked();
    if (!vf) {
        pthread_mutex_unlock(&g_vf_mu);
        return false;
    }
    amp = clampf(amp, 0.01f, 0.96f);
    AParcel* in_a = nullptr;
    AParcel* out_a = nullptr;
    if (B.prepareTransaction(vf, &in_a) == STATUS_OK) {
        B.parcel_writeFloat(in_a, amp);
        B.transact(vf, 6 /* setAmplitude */, &in_a, &out_a, 0);
        if (out_a) B.parcel_delete(out_a);
    }
    AParcel* in_o = nullptr;
    AParcel* out_o = nullptr;
    bool ok = false;
    if (B.prepareTransaction(vf, &in_o) == STATUS_OK) {
        B.parcel_writeInt32(in_o, ms);
        B.parcel_writeStrongBinder(in_o, nullptr);
        binder_status_t st = B.transact(vf, 3 /* on */, &in_o, &out_o, 0);
        ok = (st == STATUS_OK);
        if (st == STATUS_DEAD_OBJECT) reset_vf_locked();
        if (out_o) B.parcel_delete(out_o);
    }
    pthread_mutex_unlock(&g_vf_mu);
    return ok;
}

static void vf_off() {
    pthread_mutex_lock(&g_vf_mu);
    AIBinder* vf = get_vf_locked();
    if (vf) {
        AParcel* in_p = nullptr;
        AParcel* out_p = nullptr;
        if (B.prepareTransaction(vf, &in_p) == STATUS_OK) {
            binder_status_t st = B.transact(vf, 2 /* off */, &in_p, &out_p, 0);
            if (st == STATUS_DEAD_OBJECT) reset_vf_locked();
            if (out_p) B.parcel_delete(out_p);
        }
    }
    pthread_mutex_unlock(&g_vf_mu);
}

// --- On-demand ColorOS linearmotor intensity reader (300 ms TTL, zero background polling) ---
static int32_t lm_call_int_locked(uint32_t code, int32_t fallback) {
    if (!g_lm_svc) {
        AIBinder* b = B.checkService("linearmotor");
        if (b) {
            B.associateClass(b, g_cls_lm);
            g_lm_svc = b;
        }
    }
    if (!g_lm_svc) return fallback;
    AParcel* in_p = nullptr;
    AParcel* out_p = nullptr;
    int32_t result = fallback;
    if (B.prepareTransaction(g_lm_svc, &in_p) == STATUS_OK) {
        binder_status_t st = B.transact(g_lm_svc, code, &in_p, &out_p, 0);
        if (st == STATUS_OK && out_p) {
            int32_t ex = -1, val = fallback;
            if (B.parcel_readInt32(out_p, &ex) == STATUS_OK && ex == 0 &&
                B.parcel_readInt32(out_p, &val) == STATUS_OK && val > 0 && val <= 3200) {
                result = val;
            }
        } else if (st == STATUS_DEAD_OBJECT) {
            B.decStrong(g_lm_svc);
            g_lm_svc = nullptr;
        }
        if (out_p) B.parcel_delete(out_p);
    }
    return result;
}

static void refresh_lm_strengths(int32_t& touch_str, int32_t& ring_str) {
    int64_t now = now_mono_ms();
    pthread_mutex_lock(&g_lm_mu);
    // Zero stale TTL: read live linearmotor intensity on every request (<0.08 ms binder read)
    g_cached_touch_str = lm_call_int_locked(5 /* touch */, g_cached_touch_str);
    g_cached_ring_str = lm_call_int_locked(6 /* ringtone */, g_cached_ring_str);
    g_cached_lm_ms = now;
    touch_str = g_cached_touch_str;
    ring_str = g_cached_ring_str;
    pthread_mutex_unlock(&g_lm_mu);
}

// Resolve effective user intensity (300..2400) + relative strength multiplier (LIGHT/MED/STRONG)
static void resolve_intensity(int32_t strength, bool is_ringtone, int32_t& out_user_int, float& out_rel_mult) {
    if (strength >= 100) {
        // Explicit ColorOS stepless strength passed directly (e.g., slider preview / IOplusVibrator code=15)
        out_user_int = strength;
        out_rel_mult = 1.0f;
        return;
    }
    int32_t touch_s = 2000, ring_s = 2400;
    refresh_lm_strengths(touch_s, ring_s);
    out_user_int = is_ringtone ? ring_s : touch_s;
    if (strength <= 0) {
        out_rel_mult = 0.78f;  // LIGHT
    } else if (strength == 1) {
        out_rel_mult = 0.90f;  // MEDIUM
    } else {
        out_rel_mult = 1.00f;  // STRONG
    }
}

// --- Callback firing helpers (oneway) ---
static void fire_vib_callback(AIBinder* cb) {
    if (!cb) return;
    B.associateClass(cb, g_cls_vcb);
    AParcel* in_p = nullptr;
    AParcel* out_p = nullptr;
    if (B.prepareTransaction(cb, &in_p) == STATUS_OK) {
        B.transact(cb, 1 /* onComplete */, &in_p, &out_p, FLAG_ONEWAY);
        if (out_p) B.parcel_delete(out_p);
    }
}

static void fire_richtap_callback(AIBinder* cb) {
    if (!cb) return;
    B.associateClass(cb, g_cls_rcb);
    AParcel* in_p = nullptr;
    AParcel* out_p = nullptr;
    if (B.prepareTransaction(cb, &in_p) == STATUS_OK) {
        B.parcel_writeInt32(in_p, 0);
        B.transact(cb, 1 /* onCallback */, &in_p, &out_p, FLAG_ONEWAY);
        if (out_p) B.parcel_delete(out_p);
    }
}

// --- Event-Driven Worker Thread (CLOCK_MONOTONIC condvar, zero polling!) ---
enum JobKind {
    JOB_NONE = 0,
    JOB_RING,
    JOB_HE,
    JOB_COMPOSE,
    JOB_TIMED_ON,
};

struct HeEvent {
    int32_t type;        // 0x1001 transient, 0x1000 continuous
    int32_t abs_time_ms;
    int32_t dur_ms;
    int32_t intensity;   // 1..100
    int32_t freq;        // 0..100
};

struct ComposeItem {
    int32_t delay_ms;
    int32_t primitive;
    float scale;
};

struct WorkerJob {
    JobKind kind = JOB_NONE;
    uint64_t gen = 0;
    int profile = 0;
    int32_t user_int = 2000;
    float base_scale = 1.0f;
    AIBinder* vib_cb = nullptr;
    AIBinder* rich_cb = nullptr;

    // JOB_RING
    RingPattern ring;
    // JOB_HE
    std::vector<HeEvent> he_events;
    int32_t he_looper = 1;
    int32_t he_interval = 0;
    int32_t he_total_ms = 0;
    // JOB_COMPOSE
    std::vector<ComposeItem> compose_items;
    // JOB_TIMED_ON
    int32_t timed_ms = 0;
};

static pthread_mutex_t g_work_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_work_cv;
static std::atomic<uint64_t> g_gen{1};
static std::atomic<float> g_he_dyn_scale{1.0f};
static WorkerJob g_pending_job;
static bool g_has_job = false;

static void release_job_cbs(WorkerJob& j) {
    if (j.vib_cb) { B.decStrong(j.vib_cb); j.vib_cb = nullptr; }
    if (j.rich_cb) { B.decStrong(j.rich_cb); j.rich_cb = nullptr; }
}

static uint64_t cancel_worker_locked() {
    uint64_t next = g_gen.fetch_add(1, std::memory_order_acq_rel) + 1;
    release_job_cbs(g_pending_job);
    g_pending_job.kind = JOB_NONE;
    g_has_job = false;
    pthread_cond_broadcast(&g_work_cv);
    return next;
}

// Smart off/stop: immediately cancels any active worker/long span, while protecting a short
// transient RTP (<= 42 ms) from premature 20 ms framework VibrationThread off() truncation!
static bool cancel_worker_and_maybe_stop_hw() {
    bool was_worker = g_worker_active.load(std::memory_order_acquire);
    pthread_mutex_lock(&g_work_mu);
    bool had_pending = g_has_job;
    cancel_worker_locked();
    pthread_mutex_unlock(&g_work_mu);

    if (!was_worker && !had_pending && now_mono_ms() < g_short_rtp_end_ms.load(std::memory_order_relaxed)) {
        // Let hardware qcom-hv-haptics FIFO complete its remaining few ms naturally!
        return false;
    }
    g_short_rtp_end_ms.store(0, std::memory_order_relaxed);
    vf_off();
    return true;
}

static bool sleep_until_or_cancel(struct timespec target, uint64_t my_gen) {
    pthread_mutex_lock(&g_work_mu);
    while (g_gen.load(std::memory_order_acquire) == my_gen) {
        int rc = pthread_cond_timedwait(&g_work_cv, &g_work_mu, &target);
        if (rc != 0) break;  // ETIMEDOUT
    }
    bool alive = (g_gen.load(std::memory_order_acquire) == my_gen);
    pthread_mutex_unlock(&g_work_mu);
    return alive;
}

static TactileSlot primitive_to_slot(int32_t prim) {
    switch (prim) {
        case 1: return SLOT_UI_BTN;     // PRIMITIVE_CLICK
        case 2: return SLOT_HEAVY;      // PRIMITIVE_THUD
        case 3: return SLOT_UI_SW;      // PRIMITIVE_SPIN
        case 4: return SLOT_NAV_PULL;   // PRIMITIVE_QUICK_RISE
        case 5: return SLOT_NAV_PULL;   // PRIMITIVE_SLOW_RISE
        case 6: return SLOT_NAV_REL;    // PRIMITIVE_QUICK_FALL
        case 7: return SLOT_UI_DET;     // PRIMITIVE_TICK
        case 8: return SLOT_KEY_LIGHT;  // PRIMITIVE_LOW_TICK
        default: return SLOT_UI_BTN;
    }
}

static TactileSlot he_event_to_slot(const HeEvent& ev) {
    if (ev.type == 0x1000) {  // continuous
        if (ev.dur_ms >= 140) return SLOT_CALL_BEAT;
        if (ev.dur_ms >= 55) return SLOT_HEAVY;
        return (ev.freq >= 55) ? SLOT_NAV_REL : SLOT_NAV_PULL;
    }
    // transient (0x1001)
    if (ev.freq >= 78) return (ev.intensity < 45) ? SLOT_UI_DET : SLOT_KEY_MED;
    if (ev.freq >= 58) return (ev.intensity < 65) ? SLOT_UI_BTN : SLOT_KEY_STRONG;
    if (ev.freq >= 36) return (ev.intensity < 65) ? SLOT_UI_BTN : SLOT_NAV_REL;
    return (ev.intensity < 70) ? SLOT_UI_SW : SLOT_HEAVY;
}

// Plays a sustained active span (call/ringtone or long timed on) using a clean, non-rattling
// soft attack/release envelope capped strictly at <= 4,350 mV with a 20 ms mechanical breather!
static bool play_profile_span(int initial_profile, int32_t dur_ms, int32_t user_int,
                              float rel_scale, uint64_t my_gen, bool is_ring_mode = true) {
    if (dur_ms <= 0) return true;
    int p = read_active_profile();  // honor mid-ringtone rebootless switch too!
    if (p < 0 || p > 2) p = initial_profile;

    if (dur_ms <= 40) {
        TactileSlot sl = is_ring_mode
            ? SLOT_CALL_BEAT
            : ((dur_ms <= 16) ? SLOT_KEY_LIGHT : (dur_ms <= 26 ? SLOT_UI_BTN : SLOT_CALL_BEAT));
        float env_scale = (is_ring_mode && dur_ms <= 15) ? (rel_scale * 0.84f) : rel_scale;
        float amp = compute_hw_amp_for_slot(p, sl, user_int, env_scale);
        int rtp_id = (is_ring_mode && dur_ms <= 22)
            ? ((p == 1) ? 210 : 166)  // short crisp ringtone accent beat (14..26 ms)
            : slot_to_rtp(p, sl);
        if (!vf_perform_rtp(rtp_id, amp)) {
            vf_on(dur_ms, clampf(amp, 0.25f, 0.72f));
        }
        struct timespec now_ts {};
        clock_gettime(CLOCK_MONOTONIC, &now_ts);
        return sleep_until_or_cancel(add_ms(now_ts, dur_ms), my_gen);
    }

    // Distinct anti-rattle cadence & waveform texture per profile (20 ms mechanical recovery breather
    // prevents AAC 8151 resonant overshoot from slamming end-stops!):
    //   0 (Crisp & Rich):   210 (26ms 170.6Hz F0 beat) every 46ms (20ms breather), cap 4,150 mV
    //   1 (Smooth & Plush): 210 (26ms 170.6Hz F0 beat) every 44ms (18ms breather), cap 4,350 mV
    //   2 (Tight & Snappy): 410 (21ms crisp beat) every 42ms (21ms breather), cap 3,900 mV
    const int step_ms = (p == 0) ? 46 : ((p == 1) ? 44 : 42);
    const int total_beats = (dur_ms + step_ms - 1) / step_ms;

    struct timespec start_ts {};
    clock_gettime(CLOCK_MONOTONIC, &start_ts);
    int32_t elapsed = 0;
    int beat_idx = 0;
    while (elapsed < dur_ms && g_gen.load(std::memory_order_acquire) == my_gen) {
        int cur_p = read_active_profile();
        int rtp_id = slot_to_rtp(cur_p, SLOT_CALL_BEAT);
        // Smooth soft-attack & soft-release envelope (0.78 -> 1.00 -> 0.82) eliminates initial snap rattle
        float env = 1.0f;
        if (beat_idx == 0 && total_beats >= 2) {
            env = 0.78f;
        } else if (beat_idx == total_beats - 1 && total_beats >= 3) {
            env = 0.82f;
        }
        float amp = compute_hw_amp_for_slot(cur_p, SLOT_CALL_BEAT, user_int, rel_scale * env);
        if (!vf_perform_rtp(rtp_id, amp)) {
            // Strict preservation fallback: never silence calls, safely attenuated!
            vf_on(dur_ms - elapsed, clampf(amp, 0.25f, 0.72f));
            return sleep_until_or_cancel(add_ms(start_ts, dur_ms), my_gen);
        }
        int32_t next_t = elapsed + step_ms;
        if (next_t > dur_ms) next_t = dur_ms;
        if (!sleep_until_or_cancel(add_ms(start_ts, next_t), my_gen)) return false;
        elapsed = next_t;
        ++beat_idx;
    }
    return (g_gen.load(std::memory_order_acquire) == my_gen);
}

static void* worker_main(void*) {
    while (true) {
        WorkerJob job;
        pthread_mutex_lock(&g_work_mu);
        while (!g_has_job) {
            pthread_cond_wait(&g_work_cv, &g_work_mu);
        }
        job = std::move(g_pending_job);
        g_pending_job = WorkerJob{};
        g_has_job = false;
        pthread_mutex_unlock(&g_work_mu);

        g_worker_active.store(true, std::memory_order_release);
        const uint64_t my_gen = job.gen;
        bool completed = true;

        if (job.kind == JOB_RING) {
            do {
                for (const auto& seg : job.ring.segs) {
                    if (g_gen.load(std::memory_order_acquire) != my_gen) { completed = false; break; }
                    if (seg.amp255 <= 0) {
                        struct timespec ts {};
                        clock_gettime(CLOCK_MONOTONIC, &ts);
                        if (!sleep_until_or_cancel(add_ms(ts, seg.dur_ms), my_gen)) { completed = false; break; }
                    } else {
                        float seg_rel = clampf((seg.amp255 / 255.0f) * job.base_scale, 0.25f, 1.0f);
                        if (!play_profile_span(job.profile, seg.dur_ms, job.user_int, seg_rel, my_gen)) {
                            completed = false;
                            break;
                        }
                    }
                }
            } while (job.ring.loop && completed && g_gen.load(std::memory_order_acquire) == my_gen);
        } else if (job.kind == JOB_TIMED_ON) {
            completed = play_profile_span(job.profile, job.timed_ms, job.user_int, job.base_scale, my_gen);
        } else if (job.kind == JOB_COMPOSE) {
            for (const auto& item : job.compose_items) {
                if (g_gen.load(std::memory_order_acquire) != my_gen) { completed = false; break; }
                if (item.delay_ms > 0) {
                    struct timespec ts {};
                    clock_gettime(CLOCK_MONOTONIC, &ts);
                    if (!sleep_until_or_cancel(add_ms(ts, item.delay_ms), my_gen)) { completed = false; break; }
                }
                int p = read_active_profile();
                TactileSlot sl = primitive_to_slot(item.primitive);
                float amp = compute_hw_amp_for_slot(p, sl, job.user_int, clampf(item.scale * job.base_scale, 0.20f, 1.0f));
                vf_perform_rtp(slot_to_rtp(p, sl), amp);
                struct timespec ts {};
                clock_gettime(CLOCK_MONOTONIC, &ts);
                int wait_ms = slot_duration_ms(p, sl);
                if (!sleep_until_or_cancel(add_ms(ts, wait_ms), my_gen)) { completed = false; break; }
            }
        } else if (job.kind == JOB_HE) {
            int32_t loops = (job.he_looper <= 0) ? 1 : job.he_looper;
            for (int32_t lp = 0; lp < loops && completed; ++lp) {
                struct timespec t0 {};
                clock_gettime(CLOCK_MONOTONIC, &t0);
                int32_t last_fire_ms = -100;
                for (const auto& ev : job.he_events) {
                    if (g_gen.load(std::memory_order_acquire) != my_gen) { completed = false; break; }
                    if (ev.abs_time_ms > 0) {
                        if (!sleep_until_or_cancel(add_ms(t0, ev.abs_time_ms), my_gen)) { completed = false; break; }
                    }
                    if (ev.abs_time_ms - last_fire_ms < 12) continue;  // 12ms micro-burst debounce
                    last_fire_ms = ev.abs_time_ms;
                    int p = read_active_profile();
                    TactileSlot sl = he_event_to_slot(ev);
                    float dyn = g_he_dyn_scale.load(std::memory_order_relaxed);
                    float ev_rel = clampf((ev.intensity / 100.0f) * job.base_scale * dyn, 0.20f, 1.0f);
                    if (ev.type == 0x1000 && ev.dur_ms >= 55) {
                        int32_t span_ms = (p == 1) ? static_cast<int32_t>(ev.dur_ms * 1.15f) : ev.dur_ms;
                        if (!play_profile_span(p, span_ms, job.user_int, ev_rel, my_gen, false)) {
                            completed = false;
                            break;
                        }
                    } else {
                        float amp = compute_hw_amp_for_slot(p, sl, job.user_int, ev_rel);
                        vf_perform_rtp(slot_to_rtp(p, sl), amp);
                    }
                }
                if (completed && lp + 1 < loops && job.he_interval > 0) {
                    struct timespec ts {};
                    clock_gettime(CLOCK_MONOTONIC, &ts);
                    if (!sleep_until_or_cancel(add_ms(ts, job.he_interval), my_gen)) completed = false;
                }
            }
        }

        g_worker_active.store(false, std::memory_order_release);
        if (completed && g_gen.load(std::memory_order_acquire) == my_gen) {
            if (job.vib_cb) fire_vib_callback(job.vib_cb);
            if (job.rich_cb) fire_richtap_callback(job.rich_cb);
        }
        release_job_cbs(job);
    }
    return nullptr;
}

static void submit_job(WorkerJob&& job) {
    pthread_mutex_lock(&g_work_mu);
    uint64_t next_gen = cancel_worker_locked();
    job.gen = next_gen;
    g_pending_job = std::move(job);
    g_has_job = true;
    pthread_cond_broadcast(&g_work_cv);
    pthread_mutex_unlock(&g_work_mu);
}

// --- Map ColorOS OplusPrebaked Waveform IDs & AOSP Effect IDs -> TactileSlot ---
static bool classify_effect_id(int32_t id, TactileSlot& out_slot, const char*& out_cat) {
    switch (id) {
        // Keyboard typing (ColorOS IME + 3rd-party Gboard/SwiftKey weak/med/strong)
        case 110: case 157:
            out_slot = SLOT_KEY_LIGHT; out_cat = "key_light"; return true;
        case 111: case 158: case 49: case 50: case 51: case 52: case 53:
        case 152: case 153: case 154:
            out_slot = SLOT_KEY_MED; out_cat = "key_med"; return true;
        case 112: case 159:
            out_slot = SLOT_KEY_STRONG; out_cat = "key_strong"; return true;

        // System navigation gestures (ColorOS side-back id=2, recents id=309, virtual nav keys id=310, back pull/release)
        case 5: case 162: case 72: case 309:
            out_slot = SLOT_NAV_PULL; out_cat = "nav_pull"; return true;
        case 2: case 6: case 163: case 13: case 201: case 202: case 203: case 304: case 310:
            out_slot = SLOT_NAV_REL; out_cat = "nav_release"; return true;

        // UI Controls — Toggles & Switches
        case 88: case 187: case 302: case 306:
            out_slot = SLOT_UI_SW; out_cat = "ui_switch"; return true;

        // UI Controls — Sliders, Seekbars, Wheel/Clock Detents (fixes 308 -> 164_alert!)
        case 7: case 14: case 21: /* AOSP TEXTURE_TICK */ case 84: case 178:
        case 183: case 186: case 188: case 303: case 305: case 308:
            out_slot = SLOT_UI_DET; out_cat = "ui_detent"; return true;

        // UI Controls — Buttons, Standard Clicks, Pop, Double Click
        case 0: /* CLICK / weakest_short */ case 1: /* DOUBLE_CLICK / weak_short */
        case 4: /* POP */ case 8: case 10: case 11: case 12: case 166:
        case 175: case 181: case 217: case 307:
            out_slot = SLOT_UI_BTN; out_cat = "ui_button"; return true;

        // Heavy / Long Press / Thud / Alerts
        case 3: /* THUD / moderate_short */ case 9: case 56: case 68: case 69:
        case 164: case 165: case 167: case 173: case 207: case 210: case 410:
            out_slot = SLOT_HEAVY; out_cat = "ui_heavy"; return true;

        default:
            return false;
    }
}

// --- RichTap HE 1.0 / 2.0 Parser ---
static bool parse_he_pattern(const std::vector<int32_t>& pat, std::vector<HeEvent>& out, int32_t& out_dur) {
    out.clear();
    out_dur = 0;
    if (pat.size() < 2) return false;
    int32_t ver = pat[0];
    if (ver == 1) {
        for (size_t pos = 1; pos + 5 <= pat.size(); pos += 17) {
            HeEvent ev{};
            ev.type = pat[pos + 0];
            ev.abs_time_ms = pat[pos + 1];
            ev.intensity = pat[pos + 2];
            ev.freq = pat[pos + 3];
            ev.dur_ms = (ev.type == 0x1000) ? pat[pos + 4] : 25;
            if (ev.intensity > 0) {
                out.push_back(ev);
                int32_t end_ms = ev.abs_time_ms + (ev.dur_ms > 0 ? ev.dur_ms : 25);
                if (end_ms > out_dur) out_dur = end_ms;
            }
        }
        return !out.empty();
    } else if (ver == 2 && pat.size() >= 8) {
        int32_t abs_ms = pat[6];
        int32_t count = pat[7];
        size_t idx = 8;
        while (idx < pat.size()) {
            for (int32_t e = 0; e < count && idx + 7 <= pat.size(); ++e) {
                int32_t type = pat[idx + 0];
                int32_t blen = pat[idx + 1];
                if (blen < 5 || idx + 2 + static_cast<size_t>(blen) > pat.size()) break;
                HeEvent ev{};
                ev.type = type;
                ev.abs_time_ms = abs_ms + pat[idx + 3];
                ev.intensity = pat[idx + 4];
                ev.freq = pat[idx + 5];
                ev.dur_ms = (type == 0x1000) ? pat[idx + 6] : 25;
                if (ev.intensity > 0) {
                    out.push_back(ev);
                    int32_t end_ms = ev.abs_time_ms + (ev.dur_ms > 0 ? ev.dur_ms : 25);
                    if (end_ms > out_dur) out_dur = end_ms;
                }
                idx += 2 + static_cast<size_t>(blen);
            }
            if (idx + 3 < pat.size()) {
                abs_ms = pat[idx + 1];
                count = pat[idx + 2];
                idx += 3;
            } else {
                break;
            }
        }
        return !out.empty();
    }
    return false;
}

// --- Raw Passthrough Helper ---
static binder_status_t forward_raw(AIBinder* target, transaction_code_t code,
                                   const AParcel* in, int32_t in_pos, AParcel* out) {
    AParcel* fwd_in = nullptr;
    AParcel* fwd_out = nullptr;
    binder_status_t st = B.prepareTransaction(target, &fwd_in);
    if (st != STATUS_OK) return st;
    int32_t sz = B.parcel_getSize(in);
    if (sz > in_pos) {
        B.parcel_appendFrom(in, fwd_in, in_pos, sz - in_pos);
    }
    st = B.transact(target, code, &fwd_in, &fwd_out, 0);
    if (st == STATUS_OK && out && fwd_out) {
        int32_t rsz = B.parcel_getSize(fwd_out);
        if (rsz > 0) B.parcel_appendFrom(fwd_out, out, 0, rsz);
    }
    if (fwd_out) B.parcel_delete(fwd_out);
    return st;
}

// --- Shared perform() interceptor for IVibrator (code=4), IOplusVibrator (code=9 & code=15) ---
static bool handle_perform_intercept(int32_t id, int32_t strength, AIBinder* cb, AParcel* out,
                                     bool write_dur = true, bool force_loop = false) {
    int p = read_active_profile();

    // 1. Check ColorOS Ringtone / Notification pattern table (xmvibproxy.conf)
    auto it = g_ring_patterns.find(id);
    if (it != g_ring_patterns.end()) {
        int32_t user_int = 2400;
        float rel = 1.0f;
        resolve_intensity(strength, true, user_int, rel);
        WorkerJob job;
        job.kind = JOB_RING;
        job.profile = p;
        job.user_int = user_int;
        job.base_scale = rel;
        job.ring = it->second;
        if (force_loop) job.ring.loop = true;
        if (cb) { B.incStrong(cb); job.vib_cb = cb; }
        int32_t dur = it->second.total_ms;
        float peak_amp = compute_hw_amp_for_slot(p, SLOT_CALL_BEAT, user_int, rel);
        ALOGI("ringtone id=%d str=%d user_int=%d profile=%d(%s) -> %s %zu segs %dms peak=%dmV (rail=%.0fmV)",
              id, strength, user_int, p, kProfileNames[p], job.ring.loop ? "loop" : "once",
              it->second.segs.size(), dur, amp_to_hw_mv(peak_amp), g_fifo_vmax_mv.load());
        submit_job(std::move(job));
        B.parcel_writeInt32(out, 0);
        if (write_dur) B.parcel_writeInt32(out, dur);
        return true;
    }

    // 2. Check calibrated tactile slot mapping (Keyboard, Nav Gestures, UI Controls, AOSP Effects)
    TactileSlot slot = SLOT_UI_BTN;
    const char* cat = nullptr;
    if (classify_effect_id(id, slot, cat)) {
        // Cancel any lingering ringtone/HE/compose job
        pthread_mutex_lock(&g_work_mu);
        cancel_worker_locked();
        pthread_mutex_unlock(&g_work_mu);

        // Micro-burst debounce (5 ms) for ultra-dense swipe events (zero dropped 20 keys/s typing!)
        int64_t now = now_mono_ms();
        int64_t prev = g_last_transient_ms.exchange(now, std::memory_order_relaxed);
        int32_t slot_dur = slot_duration_ms(p, slot);
        int32_t dur = slot_dur;
        if (now - prev >= 5) {
            int32_t user_int = 2000;
            float rel = 1.0f;
            resolve_intensity(strength, false, user_int, rel);
            int32_t rtp = slot_to_rtp(p, slot);
            int32_t drv_dur = 0;
            float amp = 0.0f;
            bool ok;
            if (slot == SLOT_KEY_LIGHT || slot == SLOT_KEY_MED || slot == SLOT_KEY_STRONG) {
                ok = vf_perform_key_rtp(rtp, user_int, rel, amp, &drv_dur, slot_dur, p, slot);
            } else {
                amp = compute_hw_amp_for_slot(p, slot, user_int, rel);
                ok = vf_perform_rtp(rtp, amp, &drv_dur, slot_dur);
            }
            if (ok && drv_dur > 0) dur = drv_dur;
            ALOGD("perform id=%d(%s) str=%d user_int=%d profile=%d(%s) -> rtp=%d amp=%.3f (%dmV mag=%d) dur=%dms ok=%d",
                  id, cat, strength, user_int, p, kProfileNames[p], rtp, amp,
                  amp_to_hw_mv(amp), amp_to_hw_mag(amp), slot_dur, ok ? 1 : 0);
            if (!ok) {
                // Strict vibration preservation: if custom RTP failed, fall back to real Oplus HAL!
                return false;
            }
        }
        if (cb) fire_vib_callback(cb);
        B.parcel_writeInt32(out, 0);
        if (write_dur) B.parcel_writeInt32(out, dur);
        return true;
    }

    // 3. Unknown/custom effect: strictly preserve by letting real Oplus HAL handle it!
    return false;
}

// --- IVibrator Wrapper onTransact ---
static binder_status_t vib_onTransact(AIBinder* binder, transaction_code_t code,
                                      const AParcel* in, AParcel* out) {
    AIBinder* real = reinterpret_cast<AIBinder*>(B.getUserData(binder));
    if (!real) return STATUS_DEAD_OBJECT;
    int32_t pos = B.parcel_getPos(in);

    // 1: getCapabilities() -> ensure CAP_AMPLITUDE_CONTROL (1<<2) | CAP_COMPOSE_EFFECTS (1<<5)
    if (code == 1) {
        AParcel* fwd_in = nullptr;
        AParcel* fwd_out = nullptr;
        binder_status_t st = B.prepareTransaction(real, &fwd_in);
        if (st != STATUS_OK) return st;
        st = B.transact(real, 1, &fwd_in, &fwd_out, 0);
        if (st == STATUS_OK && fwd_out) {
            int32_t ex = -1, caps = 0;
            if (B.parcel_readInt32(fwd_out, &ex) == STATUS_OK && ex == 0 &&
                B.parcel_readInt32(fwd_out, &caps) == STATUS_OK) {
                B.parcel_writeInt32(out, 0);
                B.parcel_writeInt32(out, caps | (1 << 2) | (1 << 5) /* AMPLITUDE_CONTROL | COMPOSE_EFFECTS */);
            } else {
                B.parcel_appendFrom(fwd_out, out, 0, B.parcel_getSize(fwd_out));
            }
        }
        if (fwd_out) B.parcel_delete(fwd_out);
        return st;
    }

    // 2: off() — protect short <=42ms RTP tails from 20ms VibrationThread premature cutoff
    if (code == 2) {
        if (!cancel_worker_and_maybe_stop_hw()) {
            B.parcel_writeInt32(out, 0);
            return STATUS_OK;
        }
        return forward_raw(real, code, in, pos, out);
    }

    // 3: on(int32 timeoutMs, IBinder callback)
    if (code == 3) {
        int32_t timeout_ms = 0;
        AIBinder* cb = nullptr;
        B.parcel_readInt32(in, &timeout_ms);
        B.parcel_readStrongBinder(in, &cb);
        int p = read_active_profile();
        float rel_amp = clampf(g_last_amp.load(std::memory_order_relaxed), 0.25f, 1.0f);
        int32_t touch_s = 2000, ring_s = 2400;
        refresh_lm_strengths(touch_s, ring_s);

        if (timeout_ms > 0 && timeout_ms <= 35) {
            // Preserve the existing fixed-key one-shot route. IVibrator::on() carries no usage
            // or originating app; other anonymous short clicks can use this route too.
            pthread_mutex_lock(&g_work_mu);
            cancel_worker_locked();
            pthread_mutex_unlock(&g_work_mu);
            TactileSlot sl = (timeout_ms <= 16) ? SLOT_KEY_LIGHT : (timeout_ms <= 25 ? SLOT_KEY_MED : SLOT_KEY_STRONG);
            int32_t rtp = slot_to_rtp(p, sl);
            int32_t sdur = slot_duration_ms(p, sl);
            float amp = 0.0f;
            bool ok = vf_perform_key_rtp(rtp, touch_s, rel_amp, amp, nullptr, sdur, p, sl);
            ALOGD("on(%dms) short user_int=%d profile=%d(%s) -> rtp=%d amp=%.3f (%dmV mag=%d) ok=%d",
                  timeout_ms, touch_s, p, kProfileNames[p], rtp, amp,
                  amp_to_hw_mv(amp), amp_to_hw_mag(amp), ok ? 1 : 0);
            if (ok) {
                if (cb) { fire_vib_callback(cb); B.decStrong(cb); }
                B.parcel_writeInt32(out, 0);
                return STATUS_OK;
            }
            if (cb) B.decStrong(cb);
            B.parcel_setPos(in, pos);
            return forward_raw(real, code, in, pos, out);
        } else if (timeout_ms > 35) {
            // Long timed vibration (incoming call / alarm / app buzz) -> profile-shaped call span!
            WorkerJob job;
            job.kind = JOB_TIMED_ON;
            job.profile = p;
            job.user_int = ring_s;
            job.timed_ms = timeout_ms;
            job.base_scale = rel_amp;
            if (cb) job.vib_cb = cb;  // ownership transferred to job
            float call_amp = compute_hw_amp_for_slot(p, SLOT_CALL_BEAT, ring_s, rel_amp);
            ALOGI("on(%dms) span ring_int=%d profile=%d(%s) -> rtp=%d amp=%.3f (%dmV)",
                  timeout_ms, ring_s, p, kProfileNames[p], slot_to_rtp(p, SLOT_CALL_BEAT),
                  call_amp, amp_to_hw_mv(call_amp));
            submit_job(std::move(job));
            B.parcel_writeInt32(out, 0);
            return STATUS_OK;
        }
        if (cb) B.decStrong(cb);
        B.parcel_setPos(in, pos);
        return forward_raw(real, code, in, pos, out);
    }

    // 4: perform(int32 effectOrWf, int32 strength, IBinder callback)
    if (code == 4) {
        int32_t id = -1, strength = 1;
        AIBinder* cb = nullptr;
        B.parcel_readInt32(in, &id);
        B.parcel_readInt32(in, &strength);
        B.parcel_readStrongBinder(in, &cb);
        if (handle_perform_intercept(id, strength, cb, out)) {
            if (cb) B.decStrong(cb);
            return STATUS_OK;
        }
        if (cb) B.decStrong(cb);
        pthread_mutex_lock(&g_work_mu);
        cancel_worker_locked();
        pthread_mutex_unlock(&g_work_mu);
        B.parcel_setPos(in, pos);
        return forward_raw(real, code, in, pos, out);
    }

    // 6: setAmplitude(float amplitude) — cache for pre-upload scaling, zero redundant 1.0 blasts!
    if (code == 6) {
        float amp = 1.0f;
        B.parcel_readFloat(in, &amp);
        if (amp > 0.0f && amp <= 1.0f) {
            g_last_amp.store(amp, std::memory_order_relaxed);
            ALOGD("setAmplitude=%.3f", amp);
        }
        B.parcel_writeInt32(out, 0);
        return STATUS_OK;
    }

    // 8: getCompositionDelayMax()
    if (code == 8) {
        B.parcel_writeInt32(out, 0);
        B.parcel_writeInt32(out, 1000);
        return STATUS_OK;
    }

    // 9: getCompositionSizeMax()
    if (code == 9) {
        B.parcel_writeInt32(out, 0);
        B.parcel_writeInt32(out, 64);
        return STATUS_OK;
    }

    // 10: getSupportedPrimitives()
    if (code == 10) {
        static const int32_t kPrims[] = {1, 2, 3, 4, 5, 6, 7, 8};
        B.parcel_writeInt32(out, 0);
        B.parcel_writeInt32Array(out, kPrims, 8);
        return STATUS_OK;
    }

    // 11: getPrimitiveDuration(int32 primitive)
    if (code == 11) {
        int32_t prim = 1;
        B.parcel_readInt32(in, &prim);
        int p = read_active_profile();
        int32_t dur = slot_duration_ms(p, primitive_to_slot(prim));
        B.parcel_writeInt32(out, 0);
        B.parcel_writeInt32(out, dur);
        return STATUS_OK;
    }

    // 12: compose(CompositeEffect[] composite, IBinder callback)
    if (code == 12) {
        int32_t count = 0;
        B.parcel_readInt32(in, &count);
        std::vector<ComposeItem> items;
        if (count > 0 && count <= 64) {
            items.reserve(static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                int32_t non_null = 0;
                if (B.parcel_readInt32(in, &non_null) != STATUS_OK) break;
                if (!non_null) continue;
                int32_t start_pos = B.parcel_getPos(in);
                int32_t parcel_sz = 0;
                if (B.parcel_readInt32(in, &parcel_sz) != STATUS_OK || parcel_sz < 4) break;
                ComposeItem ci{0, 1, 1.0f};
                B.parcel_readInt32(in, &ci.delay_ms);
                B.parcel_readInt32(in, &ci.primitive);
                B.parcel_readFloat(in, &ci.scale);
                B.parcel_setPos(in, start_pos + parcel_sz);
                items.push_back(ci);
            }
        }
        AIBinder* cb = nullptr;
        B.parcel_readStrongBinder(in, &cb);
        int p = read_active_profile();
        int32_t touch_s = 2000, ring_s = 2400;
        refresh_lm_strengths(touch_s, ring_s);
        float sample_amp = compute_hw_amp_for_slot(p, SLOT_UI_BTN, touch_s, 1.0f);
        ALOGD("compose count=%zu user_int=%d profile=%d(%s) ref_amp=%.3f (%dmV)",
              items.size(), touch_s, p, kProfileNames[p], sample_amp, amp_to_hw_mv(sample_amp));
        WorkerJob job;
        job.kind = JOB_COMPOSE;
        job.profile = p;
        job.user_int = touch_s;
        job.base_scale = 1.0f;
        job.compose_items = std::move(items);
        if (cb) job.vib_cb = cb;
        submit_job(std::move(job));
        B.parcel_writeInt32(out, 0);
        return STATUS_OK;
    }

    return forward_raw(real, code, in, pos, out);
}

// --- IOplusVibrator Extension Wrapper onTransact ---
static binder_status_t ext_onTransact(AIBinder* binder, transaction_code_t code,
                                      const AParcel* in, AParcel* out) {
    AIBinder* real = reinterpret_cast<AIBinder*>(B.getUserData(binder));
    if (!real) return STATUS_DEAD_OBJECT;
    int32_t pos = B.parcel_getPos(in);

    // 4, 7, 14: stop / off
    if (code == 4 || code == 7 || code == 14) {
        if (!cancel_worker_and_maybe_stop_hw()) {
            B.parcel_writeInt32(out, 0);
            return STATUS_OK;
        }
        return forward_raw(real, code, in, pos, out);
    }

    // 6: updateHeParameter(intensity, amplitude, freq)
    if (code == 6) {
        int32_t intensity = 0, amp = 0, freq = 0;
        B.parcel_readInt32(in, &intensity);
        B.parcel_readInt32(in, &amp);
        B.parcel_readInt32(in, &freq);
        if (intensity == 0 && amp == 0) {
            cancel_worker_and_maybe_stop_hw();
            ALOGD("updateHeParameter STOP");
        } else {
            float sc = clampf((amp > 0 ? amp / 255.0f : intensity / 100.0f), 0.15f, 1.0f);
            g_he_dyn_scale.store(sc, std::memory_order_relaxed);
            ALOGD("updateHeParameter UPDATE scale=%.3f", sc);
        }
        B.parcel_writeInt32(out, 0);
        return STATUS_OK;
    }

    // 9: IOplusVibrator::perform(int32 id, byte/int32 strength, IBinder cb) -> int32 dur
    if (code == 9) {
        int32_t id = -1, strength = 1;
        AIBinder* cb = nullptr;
        B.parcel_readInt32(in, &id);
        B.parcel_readInt32(in, &strength);
        B.parcel_readStrongBinder(in, &cb);
        if (handle_perform_intercept(id, strength, cb, out, true)) {
            if (cb) B.decStrong(cb);
            return STATUS_OK;
        }
        if (cb) B.decStrong(cb);
        pthread_mutex_lock(&g_work_mu);
        cancel_worker_locked();
        pthread_mutex_unlock(&g_work_mu);
        B.parcel_setPos(in, pos);
        return forward_raw(real, code, in, pos, out);
    }

    // 15: IOplusVibrator::perform(int32 waveformId, int32 strength, bool loop) -> VOID!
    // Closes BOTH the Haptic intensity slider / gesture bypass AND looping incoming-call ringtone bypass!
    if (code == 15) {
        int32_t wf_id = -1, strength = 2000;
        int8_t loop_flag = 0;
        B.parcel_readInt32(in, &wf_id);
        B.parcel_readInt32(in, &strength);
        B.parcel_readByte(in, &loop_flag);
        bool is_ring_pat = (g_ring_patterns.find(wf_id) != g_ring_patterns.end());
        if ((!loop_flag || is_ring_pat) &&
            handle_perform_intercept(wf_id, strength, nullptr, out, false, loop_flag != 0)) {
            return STATUS_OK;
        }
        pthread_mutex_lock(&g_work_mu);
        cancel_worker_locked();
        pthread_mutex_unlock(&g_work_mu);
        B.parcel_setPos(in, pos);
        return forward_raw(real, code, in, pos, out);
    }

    // 12: performHe(looper, interval, amp, freq, int[] pattern, IRichtapCallback cb)
    if (code == 12) {
        int32_t looper = 1, interval = 0, amp = 255, freq = 0;
        std::vector<int32_t> pat;
        AIBinder* cb = nullptr;
        B.parcel_readInt32(in, &looper);
        B.parcel_readInt32(in, &interval);
        B.parcel_readInt32(in, &amp);
        B.parcel_readInt32(in, &freq);
        B.parcel_readInt32Array(in, &pat, i32_vec_alloc);
        B.parcel_readStrongBinder(in, &cb);

        std::vector<HeEvent> events;
        int32_t dur_ms = 0;
        if (parse_he_pattern(pat, events, dur_ms)) {
            int p = read_active_profile();
            int32_t touch_s = 2000, ring_s = 2400;
            refresh_lm_strengths(touch_s, ring_s);
            g_he_dyn_scale.store(1.0f, std::memory_order_relaxed);
            WorkerJob job;
            job.kind = JOB_HE;
            job.profile = p;
            job.user_int = touch_s;
            job.base_scale = clampf(amp / 255.0f, 0.25f, 1.0f);
            job.he_events = std::move(events);
            job.he_looper = looper;
            job.he_interval = interval;
            job.he_total_ms = dur_ms;
            if (cb) job.rich_cb = cb;
            float ref_a = compute_hw_amp_for_slot(p, SLOT_UI_BTN, touch_s, job.base_scale);
            ALOGI("performHe events=%zu dur=%dms amp=%d user_int=%d profile=%d(%s) ref=%dmV",
                  job.he_events.size(), dur_ms, amp, touch_s, p, kProfileNames[p], amp_to_hw_mv(ref_a));
            submit_job(std::move(job));
            B.parcel_writeInt32(out, 0);
            B.parcel_writeInt32(out, dur_ms);
            return STATUS_OK;
        }
        if (cb) B.decStrong(cb);
        B.parcel_setPos(in, pos);
        return forward_raw(real, code, in, pos, out);
    }

    // Any other extension call: cancel active worker if it triggers playback, forward cleanly
    if (code == 1 || code == 2 || code == 3 || code == 5 || code == 8 || code == 10 || code == 11 || code == 13) {
        ALOGD("ext_onTransact passthrough code=%u", code);
        pthread_mutex_lock(&g_work_mu);
        cancel_worker_locked();
        pthread_mutex_unlock(&g_work_mu);
    }
    return forward_raw(real, code, in, pos, out);
}

// --- Wrap an IVibrator binder and attach wrapped IOplusVibrator extension ---
static AIBinder* wrap_vibrator(AIBinder* real_vib) {
    pthread_mutex_lock(&g_wrap_mu);
    for (const auto& e : g_wrapped_vibs) {
        if (!B.lt(e.real, real_vib) && !B.lt(real_vib, e.real)) {
            B.incStrong(e.wrap);
            pthread_mutex_unlock(&g_wrap_mu);
            return e.wrap;
        }
    }
    B.associateClass(real_vib, g_cls_vib);
    B.incStrong(real_vib);
    AIBinder* wrap = B.new_binder(g_cls_vib, real_vib);
    if (B.markVintfStability) B.markVintfStability(wrap);

    AIBinder* real_ext = nullptr;
    binder_status_t st = B.getExtension(real_vib, &real_ext);
    if (st == STATUS_OK && real_ext) {
        B.associateClass(real_ext, g_cls_ext);
        AIBinder* wrap_ext = B.new_binder(g_cls_ext, real_ext);
        if (B.markVintfStability) B.markVintfStability(wrap_ext);
        binder_status_t sst = B.setExtension(wrap, wrap_ext);
        ALOGI("attached IOplusVibrator extension real_ext=%p ext_wrap=%p st=%d", real_ext, wrap_ext, sst);
        B.decStrong(wrap_ext);
    } else {
        ALOGW("real_vib %p has no extension (st=%d)", real_vib, st);
    }

    g_wrapped_vibs.push_back({real_vib, wrap});
    B.incStrong(wrap);  // caller ref
    ALOGI("wrapped IVibrator slot %zu real=%p wrap=%p", g_wrapped_vibs.size() - 1, real_vib, wrap);
    pthread_mutex_unlock(&g_wrap_mu);
    return wrap;
}

// --- IVibratorManager Wrapper onTransact ---
static binder_status_t mgr_onTransact(AIBinder*, transaction_code_t code,
                                      const AParcel* in, AParcel* out) {
    if (!g_real_mgr) return STATUS_DEAD_OBJECT;
    int32_t pos = B.parcel_getPos(in);

    // 3: getVibrator(int32 id) -> wrap returned IVibrator
    if (code == 3) {
        AParcel* fwd_in = nullptr;
        AParcel* fwd_out = nullptr;
        binder_status_t st = B.prepareTransaction(g_real_mgr, &fwd_in);
        if (st != STATUS_OK) return st;
        int32_t sz = B.parcel_getSize(in);
        if (sz > pos) B.parcel_appendFrom(in, fwd_in, pos, sz - pos);
        st = B.transact(g_real_mgr, 3, &fwd_in, &fwd_out, 0);
        if (st == STATUS_OK && fwd_out) {
            int32_t ex = -1;
            if (B.parcel_readInt32(fwd_out, &ex) == STATUS_OK && ex == 0) {
                AIBinder* real_v = nullptr;
                B.parcel_readStrongBinder(fwd_out, &real_v);
                B.parcel_writeInt32(out, 0);
                if (real_v) {
                    AIBinder* wrap_v = wrap_vibrator(real_v);
                    B.parcel_writeStrongBinder(out, wrap_v);
                    B.decStrong(wrap_v);
                    B.decStrong(real_v);
                } else {
                    B.parcel_writeStrongBinder(out, nullptr);
                }
            } else {
                B.parcel_appendFrom(fwd_out, out, 0, B.parcel_getSize(fwd_out));
            }
        }
        if (fwd_out) B.parcel_delete(fwd_out);
        return st;
    }

    return forward_raw(g_real_mgr, code, in, pos, out);
}

static void* noop_create(void* args) { return args; }
static void noop_destroy(void*) {}
static binder_status_t noop_transact(AIBinder*, transaction_code_t, const AParcel*, AParcel*) {
    return STATUS_OK;
}

static void on_real_died(void* cookie) {
    const char* name = cookie ? reinterpret_cast<const char*>(cookie) : "unknown";
    ALOGE("real vibrator hal died (%s), exit", name);
    _exit(1);
}

int main() {
    if (!load_binder_api()) return 1;

    init_profile_from_persist();
    float hw_rail = read_hw_fifo_vmax_mv();
    ALOGI("v4.4 haptics proxy init: hw_fifo_vmax=%.0fmV", hw_rail);
    load_conf("/vendor/etc/xmvibproxy.conf");

    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_work_cv, &cattr);
    pthread_condattr_destroy(&cattr);

    pthread_t th;
    pthread_attr_t tattr;
    pthread_attr_init(&tattr);
    pthread_attr_setdetachstate(&tattr, PTHREAD_CREATE_DETACHED);
    pthread_create(&th, &tattr, worker_main, nullptr);
    pthread_attr_destroy(&tattr);

    g_cls_vib = B.Class_define("android.hardware.vibrator.IVibrator", noop_create, noop_destroy, vib_onTransact);
    g_cls_mgr = B.Class_define("android.hardware.vibrator.IVibratorManager", noop_create, noop_destroy, mgr_onTransact);
    g_cls_ext = B.Class_define("vendor.oplus.hardware.oplusvibrator.IOplusVibrator", noop_create, noop_destroy, ext_onTransact);
    g_cls_vcb = B.Class_define("android.hardware.vibrator.IVibratorCallback", noop_create, noop_destroy, noop_transact);
    g_cls_rcb = B.Class_define("vendor.aac.hardware.richtap.vibrator.IRichtapCallback", noop_create, noop_destroy, noop_transact);
    g_cls_lm  = B.Class_define("com.oplus.os.ILinearmotorVibratorService", noop_create, noop_destroy, noop_transact);

    // Bounded boot-only checkService() discovery (zero waitForService SELinux AVCs / lazy-service spam!)
    for (int tries = 0; tries < 200 && !g_real_vib_default; ++tries) {
        g_real_vib_default = B.checkService("android.hardware.vibrator.IVibrator/default");
        if (!g_real_vib_default) usleep(100000);
    }
    if (!g_real_vib_default || !B.isRemote(g_real_vib_default)) {
        ALOGE("no remote IVibrator/default after bounded boot discovery");
        return 1;
    }
    B.associateClass(g_real_vib_default, g_cls_vib);

    // Refresh hardware rail in case qcom-hv-haptics probed while waiting for IVibrator/default
    read_hw_fifo_vmax_mv();

    // Self-check real IVibrator/default before replacing service entry
    {
        AParcel* in_p = nullptr;
        AParcel* out_p = nullptr;
        int32_t ex = -1, cap = 0;
        binder_status_t st = B.prepareTransaction(g_real_vib_default, &in_p);
        if (st == STATUS_OK) st = B.transact(g_real_vib_default, 1, &in_p, &out_p, 0);
        if (st == STATUS_OK && out_p) {
            B.parcel_readInt32(out_p, &ex);
            B.parcel_readInt32(out_p, &cap);
        }
        if (out_p) B.parcel_delete(out_p);
        ALOGI("self-check getCapabilities st=%d ex=%d cap=0x%x", st, ex, cap);
        if (st != STATUS_OK || ex != 0) {
            ALOGE("self-check failed, keep hal untouched");
            return 1;
        }
    }

    auto* dr = B.DeathRecipient_new(on_real_died);
    B.linkToDeath(g_real_vib_default, dr, const_cast<char*>("IVibrator/default"));

    for (int tries = 0; tries < 50 && !g_real_mgr; ++tries) {
        g_real_mgr = B.checkService("android.hardware.vibrator.IVibratorManager/default");
        if (!g_real_mgr) usleep(100000);
    }
    if (g_real_mgr) {
        B.associateClass(g_real_mgr, g_cls_mgr);
        B.linkToDeath(g_real_mgr, dr, const_cast<char*>("IVibratorManager/default"));
    }

    B.setThreadPoolMax(4);
    B.startThreadPool();

    AIBinder* wrap_vib = wrap_vibrator(g_real_vib_default);
    binder_status_t st1 = B.addService(wrap_vib, "android.hardware.vibrator.IVibrator/default");
    ALOGI("addService android.hardware.vibrator.IVibrator/default -> %d", st1);

    if (g_real_mgr) {
        AIBinder* wrap_mgr = B.new_binder(g_cls_mgr, g_real_mgr);
        if (B.markVintfStability) B.markVintfStability(wrap_mgr);
        binder_status_t st2 = B.addService(wrap_mgr, "android.hardware.vibrator.IVibratorManager/default");
        ALOGI("addService android.hardware.vibrator.IVibratorManager/default -> %d", st2);
    }

    B.joinThreadPool();
    return 0;
}
