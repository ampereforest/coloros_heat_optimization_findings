/* Pure-C zero-dependency OTA-aware dirty-flash detector & ART AOT compiler (cos17_dexopt_once v4 / v9.0).
 *
 * Zero-loop, zero-heat, zero-SELinux-AVC architecture (runs under u:r:cos17_memkiller:s0):
 * 1) Mode "--check-ota" (invoked synchronously on post-fs-data BEFORE zygote):
 *    - Manual trigger: persist.sys.cos17.dirty_flash_clean == "1" (from Taro's Menu > Dirty flash workaround)
 *    - Automatic dirty-flash trigger: persist.sys.cos17.last_ota is non-empty AND != ro.build.version.ota
 *    - On either trigger: sets transient sys.cos17.run_pkg_clean=1 (so init wipes /data/system/package_cache
 *      via u:r:toolbox:s0 on early-boot BEFORE zygote/PMS starts), immediately clears
 *      persist.sys.cos17.dirty_flash_clean=0, stamps persist.sys.cos17.last_ota=ro.build.version.ota,
 *      and clears persist.sys.cos17.dexopt_ota="" so fresh AOT runs after boot.
 *    - On clean flash (last_ota empty): stamps last_ota and exits in <1ms.
 *    - On normal reboot: exits in <0.5ms.
 * 2) Default mode (invoked on sys.boot_completed=1):
 *    - Gates on persist.sys.cos17.dexopt_ota != ro.build.version.ota || dexopt_ver != "90".
 *    - Compiles core UI/SystemUI/Settings/Launcher/MiuiCamera/PlayStore packages once after CE unlock.
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef int (*prop_set_fn)(const char* key, const char* value);
typedef int (*prop_get_fn)(const char* key, char* value);

#define DEXOPT_VER "91"

static const char* const kSpeedPackages[] = {
    "com.android.systemui",
    "com.oplus.systemui.plugins",
    "com.oplus.keyguard.personality.clocks",
    "com.oplus.keyguard.clock.base",
    "com.oplus.keyguard.style.widgets",
    "com.oplus.blur",
    "com.android.launcher",
    "com.android.settings",
    "com.coloros.smartsidebar",
    "com.heytap.mydevices",
    "com.oplus.battery",
    "com.oplus.devicehub",
    "com.oplus.wirelesssettings",
    "com.android.providers.settings",
};

static const char* const kProfilePackages[] = {
    "com.oplus.uxdesign",
    "com.oplus.wallpapers",
    "com.android.camera",
    "com.coloros.gallery3d",
    "com.android.phone",
    "com.dada.coloros.esim",
    "com.android.vending",
};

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

static int run_check_ota(void) {
    char target_ota[96];
    char last_ota[96];
    char manual_req[32];
    get_prop_safe("ro.build.version.ota", target_ota, sizeof(target_ota));
    if (target_ota[0] == '\0') {
        strcpy(target_ota, DEXOPT_VER);
    }
    get_prop_safe("persist.sys.cos17.last_ota", last_ota, sizeof(last_ota));
    get_prop_safe("persist.sys.cos17.dirty_flash_clean", manual_req, sizeof(manual_req));

    int is_manual = (strcmp(manual_req, "1") == 0);
    int is_dirty_ota = (last_ota[0] != '\0' && strcmp(last_ota, target_ota) != 0);

    if (is_manual || is_dirty_ota) {
        set_prop_safe("sys.cos17.run_pkg_clean", "1");
        set_prop_safe("persist.sys.cos17.dirty_flash_clean", "0");
        set_prop_safe("persist.sys.cos17.last_ota", target_ota);
        set_prop_safe("persist.sys.cos17.dexopt_ota", "");
    } else if (last_ota[0] == '\0') {
        /* Clean flash: stamp current OTA without unnecessary cache wipe */
        set_prop_safe("persist.sys.cos17.last_ota", target_ota);
    }
    return 0;
}

static int compile_pkg(const char* pkg, const char* mode, int secondary_dex) {
    pid_t pid = fork();
    if (pid == 0) {
        (void)setpriority(PRIO_PROCESS, 0, 19);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        if (secondary_dex) {
            execl("/system/bin/cmd", "cmd", "package", "compile",
                  "-m", mode, "--secondary-dex", "-f", pkg, (char*)NULL);
        } else {
            execl("/system/bin/cmd", "cmd", "package", "compile",
                  "-m", mode, "-f", pkg, (char*)NULL);
        }
        _exit(127);
    }
    if (pid > 0) {
        int status = 0;
        if (waitpid(pid, &status, 0) == pid && WIFEXITED(status)) {
            return WEXITSTATUS(status);
        }
    }
    return -1;
}

int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "--check-ota") == 0) {
        return run_check_ota();
    }

    char target_ota[96];
    char cur_ota[96];
    char cur_ver[32];
    get_prop_safe("ro.build.version.ota", target_ota, sizeof(target_ota));
    if (target_ota[0] == '\0') {
        strcpy(target_ota, DEXOPT_VER);
    }
    get_prop_safe("persist.sys.cos17.dexopt_ota", cur_ota, sizeof(cur_ota));
    get_prop_safe("persist.sys.cos17.dexopt_ver", cur_ver, sizeof(cur_ver));
    if (strcmp(cur_ota, target_ota) == 0 && strcmp(cur_ver, DEXOPT_VER) == 0) {
        return 0;
    }

    (void)setpriority(PRIO_PROCESS, 0, 19);

    /* Wait for Direct Boot CE unlock so /data/misc/profiles/cur/0/<pkg> is accessible */
    for (int i = 0; i < 300; ++i) {
        char ce[32];
        get_prop_safe("sys.user.0.ce_available", ce, sizeof(ce));
        if (strcmp(ce, "true") == 0) {
            break;
        }
        sleep(2);
    }

    /* Allow post-unlock UI & initial JIT profile flush to settle */
    sleep(25);

    int critical_ok = 1;
    size_t n_speed = sizeof(kSpeedPackages) / sizeof(kSpeedPackages[0]);
    for (size_t i = 0; i < n_speed; ++i) {
        int rc = compile_pkg(kSpeedPackages[i], "speed", 0);
        if (i == 0 || i == 1 || i == 5 || i == 6 || i == 7) {
            (void)compile_pkg(kSpeedPackages[i], "speed", 1);
        }
        if ((i == 0 || i == 6 || i == 7) && rc != 0) {
            critical_ok = 0;
        }
    }

    size_t n_prof = sizeof(kProfilePackages) / sizeof(kProfilePackages[0]);
    for (size_t i = 0; i < n_prof; ++i) {
        (void)compile_pkg(kProfilePackages[i], "speed-profile", 0);
    }

    if (critical_ok) {
        set_prop_safe("persist.sys.cos17.dexopt_ota", target_ota);
        set_prop_safe("persist.sys.cos17.dexopt_ver", DEXOPT_VER);
    }
    return 0;
}
