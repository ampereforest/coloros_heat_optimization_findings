/* Batch-14 AOT plan 92: change only Camera/Gallery to required primary speed.
 * --check-ota runs at post-fs-data and never starts dexopt.
 * Default mode waits 60s after both boot complete and user 0 CE are ready.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef COS17_DEXOPT_HOST_TEST
#include <android/log.h>
#include <sys/system_properties.h>
/* Exported by Bionic/NDK; used only to await creation of a missing property. */
extern uint32_t __system_property_area_serial(void);
#define WARN(...) ((void)__android_log_print(ANDROID_LOG_WARN, "cos17_dexopt_once", __VA_ARGS__))
#define INFO(...) ((void)__android_log_print(ANDROID_LOG_INFO, "cos17_dexopt_once", __VA_ARGS__))
#else
#define WARN(...) do { if (0) fprintf(stderr, __VA_ARGS__); } while (0)
#define INFO(...) WARN(__VA_ARGS__)
#endif

#define DEXOPT_VER "92"
#define CE_TIMEOUT_S 600
#define SETTLE_S 60
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static const char kBoot[] = "sys.boot_completed";
static const char kCe[] = "sys.user.0.ce_available";
static const char kOta[] = "ro.build.version.ota";
static const char kLastOta[] = "persist.sys.cos17.last_ota";
static const char kManual[] = "persist.sys.cos17.dirty_flash_clean";
static const char kClean[] = "sys.cos17.run_pkg_clean";
static const char kDexOta[] = "persist.sys.cos17.dexopt_ota";
static const char kDexVer[] = "persist.sys.cos17.dexopt_ver";

static const struct {
    const char *pkg;
    bool secondary;
    bool critical;
} kSpeedPackages[] = {
    {"com.android.systemui",                  true,  true},
    {"com.oplus.systemui.plugins",            true,  false},
    {"com.oplus.keyguard.personality.clocks",  false, false},
    {"com.oplus.keyguard.clock.base",          false, false},
    {"com.oplus.keyguard.style.widgets",       false, false},
    {"com.oplus.blur",                        true,  false},
    {"com.android.launcher",                  true,  true},
    {"com.android.settings",                  true,  true},
    {"com.coloros.smartsidebar",              false, false},
    {"com.heytap.mydevices",                  false, false},
    {"com.oplus.battery",                     false, false},
    {"com.oplus.devicehub",                   false, false},
    {"com.oplus.wirelesssettings",            false, false},
    {"com.android.providers.settings",        false, false},
};

/* Preserve the order of plan 91, including the remaining profile packages. */
static const struct {
    const char *pkg;
    bool speed_required;
} kLatePackages[] = {
    {"com.oplus.uxdesign",     false},
    {"com.oplus.wallpapers",   false},
    {"com.android.camera",    true},
    {"com.coloros.gallery3d",  true},
    {"com.android.phone",     false},
    {"com.dada.coloros.esim",  false},
    {"com.android.vending",   false},
};

struct prop_value {
    char text[PROP_VALUE_MAX];
    uint32_t serial;
    bool fits;
};

static void copy_value(void *arg, const char *name, const char *value, uint32_t serial) {
    (void)name;
    struct prop_value *out = arg;
    size_t len = strlen(value);
    out->serial = serial;
    out->fits = len < sizeof(out->text);
    if (out->fits) memcpy(out->text, value, len + 1);
}

static struct prop_value read_value(const prop_info *pi) {
    struct prop_value out = {.fits = true}; /* absent properties read as empty */
    if (pi) __system_property_read_callback(pi, copy_value, &out);
    return out;
}

static struct prop_value get_prop(const char *key) {
    return read_value(__system_property_find(key));
}

static bool is_value(const struct prop_value *v, const char *want) {
    return v->fits && strcmp(v->text, want) == 0;
}

static bool put_prop(const char *key, const char *value) {
    if (__system_property_set(key, value) == 0) return true;
    WARN("Could not set %s", key);
    return false;
}

static struct prop_value target_ota(void) {
    struct prop_value ota = get_prop(kOta);
    if (ota.fits && !ota.text[0]) strcpy(ota.text, DEXOPT_VER);
    return ota;
}

static int run_check_ota(void) {
    struct prop_value ota = target_ota();
    struct prop_value last = get_prop(kLastOta);
    struct prop_value manual = get_prop(kManual);
    if (!ota.fits || !last.fits) return 1;

    if (is_value(&manual, "1") || (last.text[0] && strcmp(last.text, ota.text))) {
        /* Acknowledge the request only after scheduling cleanup and invalidating AOT state. */
        return !(put_prop(kClean, "1") && put_prop(kDexOta, "") &&
                 put_prop(kLastOta, ota.text) && put_prop(kManual, "0"));
    }
    if (!last.text[0]) return !put_prop(kLastOta, ota.text);
    return 0;
}

static bool remaining_until(const struct timespec *deadline, struct timespec *left) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return false;
    left->tv_sec = deadline->tv_sec - now.tv_sec;
    left->tv_nsec = deadline->tv_nsec - now.tv_nsec;
    if (left->tv_nsec < 0) {
        --left->tv_sec;
        left->tv_nsec += 1000000000L;
    }
    return left->tv_sec > 0 || (left->tv_sec == 0 && left->tv_nsec > 0);
}

static bool await_ce(struct prop_value *ready) {
    struct timespec deadline, left;
    if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0) return false;
    deadline.tv_sec += CE_TIMEOUT_S;
    const prop_info *pi = NULL;
    while (remaining_until(&deadline, &left)) {
        uint32_t serial = 0;
        if (!pi) {
            /* Take the global snapshot BEFORE lookup so creation cannot be missed. */
            serial = __system_property_area_serial();
            pi = __system_property_find(kCe);
            if (!pi && serial == UINT32_MAX) return false;
        }
        if (pi) {
            *ready = read_value(pi); /* value and serial from the same snapshot */
            if (is_value(ready, "true")) return remaining_until(&deadline, &left);
            serial = ready->serial;
        }
        if (!remaining_until(&deadline, &left)) return false;
        uint32_t next;
        if (!__system_property_wait(pi, serial, &next, &left)) return false;
    }
    return false;
}

static bool settle(void) {
    struct timespec not_before;
    if (clock_gettime(CLOCK_MONOTONIC, &not_before) != 0) return false;
    not_before.tv_sec += SETTLE_S;
    int rc;
    do {
        rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &not_before, NULL);
    } while (rc == EINTR);
    return rc == 0;
}

#ifndef COS17_DEXOPT_HOST_TEST
/* -1: infrastructure error. Other nonzero values: package compilation failure. */
static int compile_pkg(const char *pkg, const char *mode, bool secondary) {
    pid_t pid = fork();
    if (pid == 0) {
        (void)setpriority(PRIO_PROCESS, 0, 19);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        if (secondary) {
            execl("/system/bin/cmd", "cmd", "package", "compile",
                  "-m", mode, "--secondary-dex", "-f", pkg, (char *)NULL);
        } else {
            execl("/system/bin/cmd", "cmd", "package", "compile",
                  "-m", mode, "-f", pkg, (char *)NULL);
        }
        _exit(127);
    }
    if (pid < 0) return -1;

    int status;
    pid_t got;
    do {
        got = waitpid(pid, &status, 0);
    } while (got < 0 && errno == EINTR);
    if (got != pid || !WIFEXITED(status) || WEXITSTATUS(status) == 127) return -1;
    return WEXITSTATUS(status);
}
#endif

static int compile_and_report(const char *pkg, const char *mode, bool secondary) {
    int rc = compile_pkg(pkg, mode, secondary);
    if (rc != 0) WARN("%s %s%s failed (rc=%d)", pkg, mode, secondary ? " secondary" : "", rc);
    return rc;
}

static bool already_handled(const char *ota, const char *attempt) {
    struct prop_value cur = get_prop(kDexOta);
    struct prop_value ver = get_prop(kDexVer);
    return is_value(&cur, attempt) || (is_value(&cur, ota) && is_value(&ver, DEXOPT_VER));
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--check-ota") == 0) return run_check_ota();
    if (argc != 1) return 2;

    struct prop_value ota = target_ota();
    char attempt[PROP_VALUE_MAX];
    int len = snprintf(attempt, sizeof(attempt), "!dexopt:" DEXOPT_VER ":%s", ota.text);
    if (!ota.fits || len < 0 || (size_t)len >= sizeof(attempt)) {
        WARN("OTA ID does not fit dexopt attempt state; skipping AOT");
        return 1;
    }
    if (already_handled(ota.text, attempt)) return 0;

    struct prop_value boot = get_prop(kBoot), ce;
    if (!is_value(&boot, "1")) return 0;
    if (!await_ce(&ce)) {
        WARN("CE did not become readable before the deadline; no AOT attempted");
        return 0;
    }
    if (!settle()) {
        WARN("Could not finish post-unlock delay; no AOT attempted");
        return 1;
    }

    struct prop_value settled_boot = get_prop(kBoot), settled_ce = get_prop(kCe);
    if (!is_value(&settled_boot, "1") || settled_boot.serial != boot.serial ||
        !is_value(&settled_ce, "true") || settled_ce.serial != ce.serial) {
        WARN("Boot or CE changed while settling; no AOT attempted");
        return 0;
    }
    if (already_handled(ota.text, attempt)) return 0;

    /* Existing init runs one service instance. Persist the claim BEFORE starting ART work.
     * Leave it on failure/interruption so the next boot won't retry the whole plan.
     * --check-ota clears it for an OTA or a user-initiated retry. A failed write fails closed.
     */
    if (!put_prop(kDexOta, attempt)) return 1;
    (void)setpriority(PRIO_PROCESS, 0, 19);

    bool critical_ok = true;
    for (size_t i = 0; i < ARRAY_SIZE(kSpeedPackages); ++i) {
        const char *pkg = kSpeedPackages[i].pkg;
        int rc = compile_and_report(pkg, "speed", false);
        if (rc < 0) return 1;
        if (rc != 0 && kSpeedPackages[i].critical) critical_ok = false;
        if (kSpeedPackages[i].secondary && compile_and_report(pkg, "speed", true) < 0) return 1;
    }
    for (size_t i = 0; i < ARRAY_SIZE(kLatePackages); ++i) {
        const bool required = kLatePackages[i].speed_required;
        int rc = compile_and_report(kLatePackages[i].pkg, required ? "speed" : "speed-profile", false);
        if (rc < 0) return 1;
        if (rc != 0 && required) critical_ok = false;
    }
    if (!critical_ok) {
        WARN("Required primary AOT failed; automatic retry suppressed for this OTA");
        return 1;
    }

    /* Commit OTA last so a partial stamp leaves the failure marker in place. */
    if (!put_prop(kDexVer, DEXOPT_VER) || !put_prop(kDexOta, ota.text)) return 1;
    INFO("AOT plan %s finished (required compile commands passed)", DEXOPT_VER);
    return 0;
}
