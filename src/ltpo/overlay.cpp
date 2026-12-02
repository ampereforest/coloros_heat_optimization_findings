/* Pure-C++ Zero-Polling Xiaomi 15 (o3_42_0d_0a) Hardware LTPO + DisplayManagerPolicy Guard (overlay.so v6 (PLZ110_17.0.1.200))
 *
 * Loaded into /system/bin/surfaceflinger via DT_NEEDED (100% rootless, zero polling loops,
 * zero SELinux AVCs, BTI+PAC safe).
 *
 * Adds RefreshRateSelector::setPolicy (+0x2c3360) pre-guard so isolated 120 Hz LTPO modes
 * (sfModeId 1..3) and non-group-switching 120 Hz policies (sfModeId 0..5) always receive valid
 * [0.0f, >=120.1f] FpsRanges, preventing constructAvailableRefreshRates assertions.
 */
#include <android/log.h>
#include <elf.h>
#include <errno.h>
#include <link.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#define LOG_TAG "NyakoLtpoOverlay"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

namespace {

static constexpr uint8_t kExpectedBuildId[16] = {
    0x50, 0xc3, 0xce, 0xcc, 0x6f, 0x37, 0x56, 0x6e,
    0x29, 0x3d, 0xd7, 0xa2, 0x0e, 0x15, 0x7a, 0xba,
};

static constexpr uintptr_t kOffComposite          = 0x2052b8;
static constexpr uintptr_t kOffAnimBranch         = 0x2074b4;
static constexpr uintptr_t kOffSetPolicy          = 0x2c3360;
static constexpr uintptr_t kOffGetOrCreateBuffers = 0x4d43d0;
static constexpr uintptr_t kOffGetOrCreateNullRet = 0x4d460c;
static constexpr uintptr_t kOffChangeRefreshRate  = 0x4d4814;
static constexpr uintptr_t kOffAnimate            = 0x4d4cc8;

static constexpr uint32_t kAnimBranchOrig  = 0x5401c2c0u; // b.eq 0x20ad0c
static constexpr uint32_t kAnimBranchPatch = 0x14000e16u; // b    0x20ad0c

static constexpr int64_t kIdle10Ms         = 240;
static constexpr int64_t kIdle1Ms          = 680;
static constexpr int64_t kWindowNs         = 240LL * 1000000LL;
static constexpr int64_t kOverlayMinStepNs = 80LL * 1000000LL;
static constexpr int     kRingSize         = 64;

static constexpr float   kSafeLtpoMaxHz       = 120.1f;
static constexpr int64_t kSafeLtpoMaxPeriodNs = 8326394LL; // (int64_t)(1e9f / 120.1f)

using GetOrCreateFn = void* (*)(void*, uint64_t, uint64_t, uint64_t, uint64_t, bool);
using ChangeRateFn  = void  (*)(void*, uint64_t, uint64_t, uint64_t, uint64_t);
using AnimateFn     = void  (*)(void*);
using SetPolicyFn   = int   (*)(void*, const void*);

static GetOrCreateFn g_orig_get_or_create = nullptr;
static ChangeRateFn  g_change_rate        = nullptr;
static AnimateFn     g_orig_animate       = nullptr;
static SetPolicyFn   g_orig_set_policy    = nullptr;

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cv;
static bool            g_cv_ready = false;

static int64_t  g_ts[kRingSize] = {};
static int      g_head  = 0;
static int      g_count = 0;
static int64_t  g_last_real_ns = 0;

static uint64_t g_comp_seq = 0;
static uint64_t g_anim_seq = 0;
static bool     g_overlay_active = false;
static bool     g_overlay_published = false;

static int      g_idle_state = 0; // 0 = active(auto), 10 = idle10, 1 = idle1
static bool     g_watchdog_sleeping = false;
static int64_t  g_idle_probe_ns = 0;

static int64_t  g_self_repaint_until_ns = 0;
static int      g_self_repaint_budget   = 0;

static int      g_last_drawn_hz = -1;
static int64_t  g_last_overlay_update_ns = 0;
static thread_local int g_tls_override_hz = 0;
static uint32_t g_policy_clamp_logged = 0;
static int      g_user_cap_hz = 120;
static int      g_hw_idle_hz  = 0;

static inline int64_t mono_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

static inline float u64_to_float(uint64_t v) {
    uint32_t bits = static_cast<uint32_t>(v);
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static inline uint64_t float_to_u64(float f) {
    uint32_t bits = 0;
    memcpy(&bits, &f, sizeof(bits));
    return static_cast<uint64_t>(bits);
}

static int compute_real_hz_locked(int64_t now, int native_max_hz) {
    if (native_max_hz < 1) native_max_hz = 120;
    if (native_max_hz > 240) native_max_hz = 240;
    int hw_idle = __atomic_load_n(&g_hw_idle_hz, __ATOMIC_ACQUIRE);
    if (hw_idle > 0) {
        return hw_idle;
    }
    int cap_hz = __atomic_load_n(&g_user_cap_hz, __ATOMIC_ACQUIRE);
    if (cap_hz >= 45 && cap_hz < native_max_hz) {
        native_max_hz = cap_hz;
    }

    if (g_count <= 0 || g_last_real_ns <= 0) {
        return (g_idle_state == 1) ? 1 : native_max_hz;
    }

    int64_t age_ns = now - g_last_real_ns;
    if (age_ns < 0) age_ns = 0;
    int64_t age_ms = age_ns / 1000000LL;

    if (age_ms >= kIdle1Ms) return 1;
    if (age_ms >= kIdle10Ms) return (10 < native_max_hz) ? 10 : native_max_hz;

    int k = 0;
    int64_t t_newest = 0;
    int64_t t_oldest = 0;
    int max_check = (g_count < 10) ? g_count : 10;
    for (int i = 0; i < max_check; ++i) {
        int idx = (g_head - 1 - i) & (kRingSize - 1);
        int64_t t = g_ts[idx];
        if (i == 0) {
            t_newest = t;
            t_oldest = t;
            k = 1;
        } else if (now - t <= kWindowNs && t <= t_oldest) {
            t_oldest = t;
            k++;
        } else {
            break;
        }
    }

    int hz = native_max_hz;
    if (k >= 2) {
        int64_t span_ns = t_newest - t_oldest;
        int64_t eff_span = (age_ns > 25000000LL) ? (now - t_oldest) : span_ns;
        if (eff_span < 1000000LL) eff_span = 1000000LL;
        double rate = static_cast<double>(k - 1) * 1e9 / static_cast<double>(eff_span);
        hz = static_cast<int>(llround(rate));
    } else {
        if (age_ns < 45000000LL) {
            hz = native_max_hz;
        } else {
            hz = static_cast<int>(llround(1e9 / static_cast<double>(age_ns)));
        }
    }

    if (hz < 1) hz = 1;
    if (hz > native_max_hz) hz = native_max_hz;
    return hz;
}

static void* watchdog_thread(void*) {
    pthread_mutex_lock(&g_mtx);
    for (;;) {
        int64_t now = mono_ns();

        if (g_overlay_active != g_overlay_published) {
            bool on = g_overlay_active;
            g_overlay_published = on;
            pthread_mutex_unlock(&g_mtx);
            __system_property_set("debug.nyako.ltpo.sf_overlay_on", on ? "1" : "0");
            pthread_mutex_lock(&g_mtx);
            continue;
        }

        int64_t last = g_last_real_ns;
        int want = 0;
        int64_t next_deadline_ns = 0;

        if (last == 0) {
            want = 1;
        } else {
            int64_t elapsed_ms = (now - last) / 1000000LL;
            if (elapsed_ms < 0) elapsed_ms = 0;
            if (elapsed_ms >= kIdle1Ms) {
                want = 1;
            } else if (elapsed_ms >= kIdle10Ms) {
                want = 10;
                next_deadline_ns = last + kIdle1Ms * 1000000LL;
            } else {
                want = 0;
                next_deadline_ns = last + kIdle10Ms * 1000000LL;
            }
        }

        if (want != g_idle_state) {
            g_idle_state = want;
            if (want != 0) {
                g_self_repaint_budget = 10;
                g_self_repaint_until_ns = now + 650LL * 1000000LL;
                g_idle_probe_ns = 0;
            }
            const char* val = (want == 0) ? "0" : ((want == 10) ? "10" : "1");
            pthread_mutex_unlock(&g_mtx);
            __system_property_set("debug.nyako.ltpo.sf_idle", val);
            pthread_mutex_lock(&g_mtx);
            continue;
        }

        if (want == 1) {
            g_watchdog_sleeping = true;
            pthread_cond_wait(&g_cv, &g_mtx);
            g_watchdog_sleeping = false;
        } else {
            struct timespec ts;
            ts.tv_sec  = static_cast<time_t>(next_deadline_ns / 1000000000LL);
            ts.tv_nsec = static_cast<long>(next_deadline_ns % 1000000000LL);
            g_watchdog_sleeping = false;
            pthread_cond_timedwait(&g_cv, &g_mtx, &ts);
        }
    }
    return nullptr;
}

static int hook_set_policy(void* self, const void* policy_ptr) {
    if (!policy_ptr) {
        return g_orig_set_policy(self, policy_ptr);
    }
    const auto* raw = static_cast<const uint8_t*>(policy_ptr);
    uint32_t var_idx = 0;
    memcpy(&var_idx, raw + 0xa8, sizeof(var_idx));
    if (var_idx != 0) {
        return g_orig_set_policy(self, policy_ptr);
    }

    int32_t default_mode = -1;
    memcpy(&default_mode, raw + 0x00, sizeof(default_mode));
    uint8_t allow_group = raw[0x04];

    // Track HW LTPO idle (sfModeId 2=10Hz, 3=1Hz) & active user caps (sfModeId 6=90Hz, 7..10=60Hz, 0/1/4/5=120Hz)
    if (default_mode == 3) {
        __atomic_store_n(&g_hw_idle_hz, 1, __ATOMIC_RELEASE);
    } else if (default_mode == 2) {
        __atomic_store_n(&g_hw_idle_hz, 10, __ATOMIC_RELEASE);
    } else if (default_mode == 6) {
        __atomic_store_n(&g_hw_idle_hz, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_user_cap_hz, 90, __ATOMIC_RELEASE);
    } else if (default_mode >= 7 && default_mode <= 10) {
        __atomic_store_n(&g_hw_idle_hz, 0, __ATOMIC_RELEASE);
        float phys_max = 0.0f;
        memcpy(&phys_max, raw + 0x08 + 0x10, sizeof(float));
        if (phys_max > 45.0f && phys_max <= 65.0f) {
            __atomic_store_n(&g_user_cap_hz, 60, __ATOMIC_RELEASE);
        }
    } else if (default_mode == 0 || default_mode == 1 || default_mode == 4 || default_mode == 5) {
        __atomic_store_n(&g_hw_idle_hz, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_user_cap_hz, 120, __ATOMIC_RELEASE);
    }

    // sfModeId 1..3 are isolated 1-mode 120.000008 Hz LTPO groups; sfModeId 0..5 are 120.000008 Hz modes.
    bool isolated_ltpo = (default_mode >= 1 && default_mode <= 3);
    bool locked_120    = (allow_group == 0 && default_mode >= 0 && default_mode <= 5);
    if (!isolated_ltpo && !locked_120) {
        return g_orig_set_policy(self, policy_ptr);
    }

    static constexpr size_t kRangeOffsets[4] = { 0x08, 0x28, 0x48, 0x68 };
    bool needs_fix = false;
    for (size_t off : kRangeOffsets) {
        float min_fps = 0.0f, max_fps = 0.0f;
        memcpy(&min_fps, raw + off + 0x00, sizeof(float));
        memcpy(&max_fps, raw + off + 0x10, sizeof(float));
        if (max_fps < 120.05f || min_fps > 119.9f || min_fps > max_fps ||
            (isolated_ltpo && min_fps > 0.0f)) {
            needs_fix = true;
            break;
        }
    }

    if (!needs_fix) {
        return g_orig_set_policy(self, policy_ptr);
    }

    alignas(16) uint8_t fixed[0xb0];
    memcpy(fixed, raw, sizeof(fixed));
    for (size_t off : kRangeOffsets) {
        float min_fps = 0.0f, max_fps = 0.0f;
        memcpy(&min_fps, fixed + off + 0x00, sizeof(float));
        memcpy(&max_fps, fixed + off + 0x10, sizeof(float));
        if (isolated_ltpo || min_fps > 119.9f || min_fps > max_fps) {
            float zero_f = 0.0f;
            int64_t zero_p = 0;
            memcpy(fixed + off + 0x00, &zero_f, sizeof(float));
            memcpy(fixed + off + 0x08, &zero_p, sizeof(int64_t));
        }
        if (max_fps < kSafeLtpoMaxHz) {
            float safe_f = kSafeLtpoMaxHz;
            int64_t safe_p = kSafeLtpoMaxPeriodNs;
            memcpy(fixed + off + 0x10, &safe_f, sizeof(float));
            memcpy(fixed + off + 0x18, &safe_p, sizeof(int64_t));
        }
    }

    if (__atomic_fetch_add(&g_policy_clamp_logged, 1u, __ATOMIC_RELAXED) < 8u) {
        LOGW("Clamped narrow DisplayManagerPolicy for sfModeId=%d allowGroup=%u",
             default_mode, static_cast<unsigned>(allow_group));
    }
    return g_orig_set_policy(self, fixed);
}

static void* hook_get_or_create_buffers(
        void* self, uint64_t fps_lo, uint64_t /*fps_hi*/,
        uint64_t /*render_lo*/, uint64_t /*render_hi*/, bool /*setByHwc*/) {
    int native_hz = static_cast<int>(llroundf(u64_to_float(fps_lo)));
    if (native_hz < 1 || native_hz > 240) native_hz = 120;

    int hz = g_tls_override_hz;
    if (hz <= 0) {
        int64_t now = mono_ns();
        pthread_mutex_lock(&g_mtx);
        hz = compute_real_hz_locked(now, native_hz);
        g_last_drawn_hz = hz;
        g_last_overlay_update_ns = now;
        pthread_mutex_unlock(&g_mtx);
    } else {
        int64_t now = mono_ns();
        pthread_mutex_lock(&g_mtx);
        g_last_drawn_hz = hz;
        g_last_overlay_update_ns = now;
        pthread_mutex_unlock(&g_mtx);
    }

    uint64_t synth_lo = float_to_u64(static_cast<float>(hz));
    uint64_t synth_hi = static_cast<uint64_t>(llround(1e9 / static_cast<double>(hz)));
    return g_orig_get_or_create(self, synth_lo, synth_hi, synth_lo, synth_hi, false);
}

static void hook_animate(void* self) {
    g_orig_animate(self);

    if (!self) return;
    const auto* base = static_cast<const uint8_t*>(self);
    if (base[0x190] == 0 || base[0x1a8] == 0) return;
    void* sc = nullptr;
    memcpy(&sc, base + 0x1e8, sizeof(sc));
    if (!sc) return;

    uint64_t fps_lo = 0, fps_hi = 0, r_lo = 0, r_hi = 0;
    memcpy(&fps_lo, base + 0x180, sizeof(uint64_t));
    memcpy(&fps_hi, base + 0x188, sizeof(uint64_t));
    memcpy(&r_lo,   base + 0x198, sizeof(uint64_t));
    memcpy(&r_hi,   base + 0x1a0, sizeof(uint64_t));

    int native_hz = static_cast<int>(llroundf(u64_to_float(fps_lo)));
    if (native_hz < 1 || native_hz > 240) native_hz = 120;

    int64_t now = mono_ns();
    bool do_redraw = false;
    int want_hz = native_hz;

    pthread_mutex_lock(&g_mtx);
    g_anim_seq = g_comp_seq;
    if (!g_overlay_active) {
        g_overlay_active = true;
        if (g_watchdog_sleeping) pthread_cond_signal(&g_cv);
    }
    want_hz = compute_real_hz_locked(now, native_hz);
    if (want_hz != g_last_drawn_hz) {
        bool urgent = (g_idle_state != 0) || (g_last_drawn_hz <= 10) || (g_last_drawn_hz < 0);
        if (urgent || (now - g_last_overlay_update_ns) >= kOverlayMinStepNs) {
            do_redraw = true;
            if (g_idle_state != 0) {
                g_self_repaint_budget = 3;
                g_self_repaint_until_ns = now + 300LL * 1000000LL;
            }
        }
    }
    pthread_mutex_unlock(&g_mtx);

    if (do_redraw && g_change_rate) {
        g_tls_override_hz = want_hz;
        g_change_rate(self, fps_lo, fps_hi, r_lo, r_hi);
        g_tls_override_hz = 0;
    }
}

struct ImageInfo {
    uintptr_t base = 0;
    bool found = false;
};

static int find_sf_phdr(struct dl_phdr_info* info, size_t, void* data) {
    auto* out = static_cast<ImageInfo*>(data);
    if (info->dlpi_name && info->dlpi_name[0] != '\0' &&
        strcmp(info->dlpi_name, "/system/bin/surfaceflinger") != 0) {
        return 0;
    }
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const Elf64_Phdr& ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE || ph.p_memsz < 12) continue;
        const uint8_t* p = reinterpret_cast<const uint8_t*>(info->dlpi_addr + ph.p_vaddr);
        const uint8_t* end = p + ph.p_memsz;
        while (p + 12 <= end) {
            uint32_t namesz = 0, descsz = 0, type = 0;
            memcpy(&namesz, p, 4);
            memcpy(&descsz, p + 4, 4);
            memcpy(&type,   p + 8, 4);
            const uint8_t* name = p + 12;
            size_t n_aligned = (namesz + 3u) & ~3u;
            size_t d_aligned = (descsz + 3u) & ~3u;
            if (name + n_aligned + d_aligned > end) break;
            if (namesz == 4 && type == 3 && descsz == 16 &&
                memcmp(name, "GNU", 4) == 0 &&
                memcmp(name + n_aligned, kExpectedBuildId, 16) == 0) {
                out->base = info->dlpi_addr;
                out->found = true;
                return 1;
            }
            p = name + n_aligned + d_aligned;
        }
    }
    return 0;
}

static bool patch_code(void* addr, const void* bytes, size_t len) {
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) return false;
    uintptr_t pmask = ~static_cast<uintptr_t>(ps - 1);
    uintptr_t start = reinterpret_cast<uintptr_t>(addr) & pmask;
    uintptr_t end   = (reinterpret_cast<uintptr_t>(addr) + len + static_cast<uintptr_t>(ps) - 1) & pmask;
    size_t mlen = static_cast<size_t>(end - start);
    if (mprotect(reinterpret_cast<void*>(start), mlen, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        LOGW("mprotect RWX failed addr=%p errno=%d", addr, errno);
        return false;
    }
    memcpy(addr, bytes, len);
    __builtin___clear_cache(static_cast<char*>(addr), static_cast<char*>(addr) + len);
    if (mprotect(reinterpret_cast<void*>(start), mlen, PROT_READ | PROT_EXEC) != 0) {
        LOGW("mprotect RX failed addr=%p errno=%d", addr, errno);
        return false;
    }
    return true;
}

static bool install_abs_jump(void* target, void* dest) {
    struct __attribute__((packed)) {
        uint32_t ldr_x16;
        uint32_t br_x16;
        uint64_t addr;
    } patch = {
        0x58000050u, // ldr x16, #8
        0xd61f0200u, // br  x16
        reinterpret_cast<uint64_t>(dest),
    };
    return patch_code(target, &patch, sizeof(patch));
}

} // namespace

extern "C" __attribute__((visibility("hidden"))) void* g_tramp_composite = nullptr;

extern "C" __attribute__((visibility("hidden"))) void on_sf_composite() {
    int64_t now = mono_ns();
    pthread_mutex_lock(&g_mtx);
    g_comp_seq++;
    if (g_overlay_active && g_comp_seq > 1 && (g_comp_seq - g_anim_seq) >= 2) {
        g_overlay_active = false;
        if (g_watchdog_sleeping) pthread_cond_signal(&g_cv);
    }
    if (g_self_repaint_budget > 0 && now <= g_self_repaint_until_ns) {
        g_self_repaint_budget--;
        pthread_mutex_unlock(&g_mtx);
        return;
    }
    g_self_repaint_budget = 0;

    if (g_idle_state == 1 || g_idle_state == 10) {
        if (g_idle_probe_ns == 0 || (now - g_idle_probe_ns) > 180LL * 1000000LL) {
            g_idle_probe_ns = now;
            pthread_mutex_unlock(&g_mtx);
            return;
        }
        g_ts[g_head] = g_idle_probe_ns;
        g_head = (g_head + 1) & (kRingSize - 1);
        if (g_count < kRingSize) g_count++;
        g_idle_probe_ns = 0;
    }

    g_ts[g_head] = now;
    g_head = (g_head + 1) & (kRingSize - 1);
    if (g_count < kRingSize) g_count++;
    g_last_real_ns = now;
    if (g_idle_state != 0 || g_watchdog_sleeping) {
        pthread_cond_signal(&g_cv);
    }
    pthread_mutex_unlock(&g_mtx);
}

extern "C" __attribute__((naked)) void my_composite_stub() {
    asm volatile(
        "bti c\n"
        "stp x29, x30, [sp, #-224]!\n"
        "stp x0,  x1,  [sp, #16]\n"
        "stp x2,  x3,  [sp, #32]\n"
        "stp x4,  x5,  [sp, #48]\n"
        "stp x6,  x7,  [sp, #64]\n"
        "stp x8,  x9,  [sp, #80]\n"
        "stp q0,  q1,  [sp, #96]\n"
        "stp q2,  q3,  [sp, #128]\n"
        "stp q4,  q5,  [sp, #160]\n"
        "stp q6,  q7,  [sp, #192]\n"
        "bl  on_sf_composite\n"
        "ldp q6,  q7,  [sp, #192]\n"
        "ldp q4,  q5,  [sp, #160]\n"
        "ldp q2,  q3,  [sp, #128]\n"
        "ldp q0,  q1,  [sp, #96]\n"
        "ldp x8,  x9,  [sp, #80]\n"
        "ldp x6,  x7,  [sp, #64]\n"
        "ldp x4,  x5,  [sp, #48]\n"
        "ldp x2,  x3,  [sp, #32]\n"
        "ldp x0,  x1,  [sp, #16]\n"
        "ldp x29, x30, [sp], #224\n"
        "adrp x16, g_tramp_composite\n"
        "ldr  x16, [x16, :lo12:g_tramp_composite]\n"
        "br   x16\n"
    );
}

__attribute__((constructor))
static void overlay_init() {
    char exe[256] = {};
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0 || strcmp(exe, "/system/bin/surfaceflinger") != 0) {
        return;
    }

    char status[92] = {};
    ImageInfo img;
    dl_iterate_phdr(find_sf_phdr, &img);
    if (!img.found) {
        snprintf(status, sizeof(status), "%d:build-id-mismatch", getpid());
        __system_property_set("debug.nyako.ltpo.overlay_status", status);
        LOGW("%s", status);
        return;
    }

    auto* p_comp   = reinterpret_cast<uint32_t*>(img.base + kOffComposite);
    auto* p_branch = reinterpret_cast<uint32_t*>(img.base + kOffAnimBranch);
    auto* p_pol    = reinterpret_cast<uint32_t*>(img.base + kOffSetPolicy);
    auto* p_buf    = reinterpret_cast<uint32_t*>(img.base + kOffGetOrCreateBuffers);
    auto* p_anim   = reinterpret_cast<uint32_t*>(img.base + kOffAnimate);

    // Verify every expected prologue word before patching a single byte
    if (p_comp[0] != 0xd503233fu || p_comp[1] != 0x6db923e9u ||
        p_comp[2] != 0xa9017bfdu || p_comp[3] != 0xa9026ffcu ||
        p_pol[0]  != 0xd503233fu || p_pol[1]  != 0xd10503ffu ||
        p_pol[2]  != 0xa90f7bfdu || p_pol[3]  != 0xf90083fcu ||
        p_buf[0]  != 0xf940f408u || p_buf[1]  != 0xb40011c8u ||
        p_buf[2]  != 0xd503233fu || p_buf[3]  != 0x6db82bebu ||
        p_anim[0] != 0xd503245fu || p_anim[1] != 0x39478008u ||
        p_anim[2] != 0x36000a48u || p_anim[3] != 0xd503233fu ||
        p_branch[0] != kAnimBranchOrig) {
        snprintf(status, sizeof(status), "%d:prologue-mismatch", getpid());
        __system_property_set("debug.nyako.ltpo.overlay_status", status);
        LOGW("%s", status);
        return;
    }

    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_cv, &attr);
    pthread_condattr_destroy(&attr);
    g_cv_ready = true;

    // Allocate one 4KB RW page for all 4 trampolines, then flip to RX
    void* page = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) {
        snprintf(status, sizeof(status), "%d:mmap-failed", getpid());
        __system_property_set("debug.nyako.ltpo.overlay_status", status);
        return;
    }
    auto* tramp = static_cast<uint8_t*>(page);

    // Trampoline 0 (offset 0x00): SurfaceFlinger::composite (+0x207588)
    {
        auto* w = reinterpret_cast<uint32_t*>(tramp + 0x00);
        w[0] = 0xd503245fu; // bti c
        w[1] = 0xd503233fu; // paciasp
        w[2] = 0x6db923e9u; // stp d9, d8, [sp, #-0x70]!
        w[3] = 0xa9017bfdu; // stp x29, x30, [sp, #0x10]
        w[4] = 0xa9026ffcu; // stp x28, x27, [sp, #0x20]
        w[5] = 0xd503201fu; // nop
        w[6] = 0x58000050u; // ldr x16, #8 (-> 0x20)
        w[7] = 0xd61f0200u; // br x16
        uint64_t cont = img.base + kOffComposite + 0x10;
        memcpy(tramp + 0x20, &cont, 8);
        g_tramp_composite = tramp + 0x00;
    }

    // Trampoline 1 (offset 0x40): RefreshRateOverlay::getOrCreateBuffers (+0x4d212c)
    {
        auto* w = reinterpret_cast<uint32_t*>(tramp + 0x40);
        w[0] = 0xd503245fu; // bti c
        w[1] = 0xf940f408u; // ldr x8, [x0, #0x1e8]
        w[2] = 0xb5000068u; // cbnz x8, +12 (-> +0x14)
        w[3] = 0x580000f0u; // ldr x16, +28 (-> +0x28)
        w[4] = 0xd61f0200u; // br x16
        w[5] = 0xd503233fu; // paciasp
        w[6] = 0x6db82bebu; // stp d11, d10, [sp, #-0x80]!
        w[7] = 0x580000b0u; // ldr x16, +20 (-> +0x30)
        w[8] = 0xd61f0200u; // br x16
        w[9] = 0xd503201fu; // nop
        uint64_t null_ret = img.base + kOffGetOrCreateNullRet;
        uint64_t cont     = img.base + kOffGetOrCreateBuffers + 0x10;
        memcpy(tramp + 0x40 + 0x28, &null_ret, 8);
        memcpy(tramp + 0x40 + 0x30, &cont, 8);
        g_orig_get_or_create = reinterpret_cast<GetOrCreateFn>(tramp + 0x40);
    }

    // Trampoline 2 (offset 0x80): RefreshRateOverlay::animate (+0x4d2a24)
    {
        auto* w = reinterpret_cast<uint32_t*>(tramp + 0x80);
        w[0] = 0xd503245fu; // bti c
        w[1] = 0x39478008u; // ldrb w8, [x0, #0x1e0]
        w[2] = 0x37000048u; // tbnz w8, #0, +8 (-> +0x10)
        w[3] = 0xd65f03c0u; // ret
        w[4] = 0xd503233fu; // paciasp
        w[5] = 0xd503201fu; // nop
        w[6] = 0x58000050u; // ldr x16, #8 (-> +0x20)
        w[7] = 0xd61f0200u; // br x16
        uint64_t cont = img.base + kOffAnimate + 0x10;
        memcpy(tramp + 0x80 + 0x20, &cont, 8);
        g_orig_animate = reinterpret_cast<AnimateFn>(tramp + 0x80);
    }

    // Trampoline 3 (offset 0xc0): RefreshRateSelector::setPolicy (+0x2cdfac)
    {
        auto* w = reinterpret_cast<uint32_t*>(tramp + 0xc0);
        w[0] = 0xd503245fu; // bti c
        w[1] = 0xd503233fu; // paciasp
        w[2] = 0xd10503ffu; // sub sp, sp, #0x140
        w[3] = 0xa90f7bfdu; // stp x29, x30, [sp, #0xf0]
        w[4] = 0xf90083fcu; // str x28, [sp, #0x100]
        w[5] = 0xd503201fu; // nop
        w[6] = 0x58000050u; // ldr x16, #8 (-> 0xe0)
        w[7] = 0xd61f0200u; // br x16
        uint64_t cont = img.base + kOffSetPolicy + 0x10;
        memcpy(tramp + 0xc0 + 0x20, &cont, 8);
        g_orig_set_policy = reinterpret_cast<SetPolicyFn>(tramp + 0xc0);
    }

    __builtin___clear_cache(reinterpret_cast<char*>(tramp), reinterpret_cast<char*>(tramp + 320));
    if (mprotect(tramp, 4096, PROT_READ | PROT_EXEC) != 0) {
        snprintf(status, sizeof(status), "%d:tramp-rx-failed", getpid());
        __system_property_set("debug.nyako.ltpo.overlay_status", status);
        return;
    }

    g_change_rate = reinterpret_cast<ChangeRateFn>(img.base + kOffChangeRefreshRate);
    g_last_real_ns = mono_ns();

    if (!install_abs_jump(p_pol,  reinterpret_cast<void*>(hook_set_policy)) ||
        !install_abs_jump(p_buf,  reinterpret_cast<void*>(hook_get_or_create_buffers)) ||
        !install_abs_jump(p_anim, reinterpret_cast<void*>(hook_animate)) ||
        !install_abs_jump(p_comp, reinterpret_cast<void*>(my_composite_stub))) {
        snprintf(status, sizeof(status), "%d:hook-patch-failed", getpid());
        __system_property_set("debug.nyako.ltpo.overlay_status", status);
        return;
    }

    uint32_t branch_word = kAnimBranchPatch;
    if (!patch_code(p_branch, &branch_word, sizeof(branch_word))) {
        snprintf(status, sizeof(status), "%d:branch-patch-failed", getpid());
        __system_property_set("debug.nyako.ltpo.overlay_status", status);
        return;
    }

    __system_property_set("debug.nyako.ltpo.sf_idle", "0");
    __system_property_set("debug.nyako.ltpo.sf_overlay_on", "0");

    pthread_t tid;
    if (pthread_create(&tid, nullptr, watchdog_thread, nullptr) == 0) {
        pthread_detach(tid);
    }

    snprintf(status, sizeof(status), "%d:v6.2-hw-ltpo-90-60-onextbox-ready", getpid());
    __system_property_set("debug.nyako.ltpo.overlay_status", status);
    LOGI("%s", status);
}
