package com.nyako.ltpofix;

import android.os.Handler;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.system.Os;
import android.util.Log;
import android.util.LongSparseArray;
import android.util.SparseArray;
import android.view.Display;
import com.android.server.display.mode.DisplayModeDirector;
import com.nyako.NyakoBridge;
import java.io.FileInputStream;
import java.lang.ref.WeakReference;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.Arrays;

/* Zero-Polling Event-Driven Xiaomi 15 (o3_42_0d_0a) Hardware LTPO Controller (v8).
 *
 * Strictly synchronizes DisplayModeDirector.DesiredDisplayModeSpecs ranges + vrrPolicy with
 * LocalDisplayDevice.setDesiredDisplayModeSpecsLocked and findSfDisplayModeIdLocked so isolated
 * 120 Hz LTPO groups (0x2780100 / 0x1780A00 / 0x1780100) are NEVER sent with narrowed 60 Hz or
 * boundary-truncated 120.00 Hz FpsRanges.
 */
public final class LtpoFixHooks {
    private static final String TAG = "NyakoLtpoFix";
    private static final int GROUP_AUTO_1  = 0x2780100;
    private static final int GROUP_IDLE_10 = 0x1780A00;
    private static final int GROUP_IDLE_1  = 0x1780100;
    private static final float SAFE_LTPO_MAX_HZ = 120.1f;

    private static final String P_FORCE      = "persist.nyako.ltpo.force_mode";
    private static final String P_AUTO_IDLE  = "persist.nyako.ltpo.auto_idle";
    private static final String P_ALLOW      = "persist.nyako.ltpo.allow_group";
    private static final String P_IDLE_TEST  = "debug.nyako.ltpo.idle_test";
    private static final String P_SF_IDLE    = "debug.nyako.ltpo.sf_idle";
    private static final String P_SF_OVERLAY = "debug.nyako.ltpo.sf_overlay_on";
    private static final String P_IME_SHOWN  = "sys.oplus.ltpo.ime_shown";
    private static final String P_LOG        = "persist.nyako.ltpo.log";

    private static final Object STATE_LOCK = new Object();
    private static final PointerMonitor POINTER = new PointerMonitor();

    private static WeakReference<Object> sDevice = new WeakReference<Object>(null);
    private static Object sDirector;
    private static Handler sHandler;
    private static Method sNotify;
    private static boolean sCallbackRegistered;
    private static boolean sWatcherStarted;

    private static int sLastForce = -1;
    private static int sLastAutoIdle = -1;
    private static int sLastAllowGroup = -1;
    private static int sLastIdleTest = -1;
    private static int sLastSfIdleProp = -1;
    private static boolean sLastImeShown;

    static volatile boolean sTouchActive;
    private static volatile long sLastTouchMs;
    private static volatile int sIdleLevel; // 0 = active, 10 = idle10, 1 = idle1
    private static volatile int sDirectorDisplayState = 2;
    private static volatile boolean sPanelAllowed;
    private static volatile boolean sPointerReady;
    private static volatile boolean sUserStandard60;
    private static String sLastMapping;

    private static final Runnable WAKE_RESYNC_RUNNABLE = new Runnable() {
        @Override
        public void run() {
            if (sDirectorDisplayState == 2) {
                triggerDirectorNotify();
            }
        }
    };

    private static final Runnable TOUCH_END_RUNNABLE = new Runnable() {
        @Override
        public void run() {
            onTouchIdleTimeout();
        }
    };

    // Zero-polling one-shot: fires ONCE 1200ms after last touch stops to drop untouched
    // UI apps with continuous backdrop/shader repaints (e.g. ONextBox) cleanly to 1 Hz HW LTPO.
    private static final Runnable TOUCH_IDLE_1HZ_RUNNABLE = new Runnable() {
        @Override
        public void run() {
            onTouchLongIdle();
        }
    };

    private static final Runnable OVERLAY_REPAINT_RUNNABLE = new Runnable() {
        @Override
        public void run() {
            if (syspropInt(P_SF_OVERLAY, 0) == 1) {
                requestOverlayRepaint();
            }
        }
    };

    private static final Runnable SYNC_IDLE_RUNNABLE = new Runnable() {
        @Override
        public void run() {
            applyCurrentIdleState();
        }
    };

    private LtpoFixHooks() {}

    private static int syspropInt(String key, int def) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            return ((Integer) sp.getMethod("getInt", String.class, int.class).invoke(null, key, def)).intValue();
        } catch (Throwable t) {
            return def;
        }
    }

    private static boolean syspropBool(String key, boolean def) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            return ((Boolean) sp.getMethod("getBoolean", String.class, boolean.class).invoke(null, key, def)).booleanValue();
        } catch (Throwable t) {
            return def;
        }
    }

    private static void addPropChangeCallback(Runnable r) throws Exception {
        Class<?> sp = Class.forName("android.os.SystemProperties");
        sp.getMethod("addChangeCallback", Runnable.class).invoke(null, r);
    }

    private static void log(String msg) {
        if (syspropInt(P_LOG, 0) != 0) {
            Log.i(TAG, msg);
        }
    }

    private static Field findField(Class<?> cls, String name) throws NoSuchFieldException {
        while (cls != null) {
            try {
                Field f = cls.getDeclaredField(name);
                f.setAccessible(true);
                return f;
            } catch (NoSuchFieldException e) {
                cls = cls.getSuperclass();
            }
        }
        throw new NoSuchFieldException(name);
    }

    private static Object field(Object obj, String name) throws Exception {
        return findField(obj.getClass(), name).get(obj);
    }

    private static Method findNoArgMethod(Class<?> cls, String name) throws NoSuchMethodException {
        while (cls != null) {
            try {
                Method m = cls.getDeclaredMethod(name);
                m.setAccessible(true);
                return m;
            } catch (NoSuchMethodException e) {
                cls = cls.getSuperclass();
            }
        }
        throw new NoSuchMethodException(name);
    }

    private static boolean sameRate(float a, float b) {
        return Float.floatToIntBits(a) == Float.floatToIntBits(b);
    }

    private static boolean sameSize(Display.Mode a, Display.Mode b) {
        return a.getPhysicalWidth() == b.getPhysicalWidth()
            && a.getPhysicalHeight() == b.getPhysicalHeight();
    }

    private static boolean sameHdrTypes(int[] a, int[] b) {
        if (a == null || b == null) return a == b;
        int[] ca = a.clone();
        int[] cb = b.clone();
        Arrays.sort(ca);
        Arrays.sort(cb);
        return Arrays.equals(ca, cb);
    }

    private static Display.Mode findMode(Display.Mode[] modes, int modeId) {
        if (modes == null) return null;
        for (Display.Mode m : modes) {
            if (m.getModeId() == modeId) return m;
        }
        return null;
    }

    private static Display.Mode findModeByRate(Display.Mode[] modes, Display.Mode ref, float wantHz) {
        if (modes == null || ref == null) return null;
        for (Display.Mode m : modes) {
            if (sameSize(m, ref) && Math.abs(m.getRefreshRate() - wantHz) < 1.5f) {
                return m;
            }
        }
        return null;
    }

    private static boolean setSpecsRangeMax(DisplayModeDirector.DesiredDisplayModeSpecs specs, float maxHz) {
        try {
            Object primary = field(specs, "primary");
            if (primary != null) {
                capRangeMax(field(primary, "physical"), maxHz);
                capRangeMax(field(primary, "render"), maxHz);
            }
            Object appReq = field(specs, "appRequest");
            if (appReq != null) {
                capRangeMax(field(appReq, "physical"), maxHz);
                capRangeMax(field(appReq, "render"), maxHz);
            }
            syncVrrPolicy(specs, maxHz);
            return true;
        } catch (Throwable t) {
            return false;
        }
    }

    private static void capRangeMax(Object range, float maxHz) throws Exception {
        if (range == null) return;
        Field fMin = findField(range.getClass(), "min");
        Field fMax = findField(range.getClass(), "max");
        if (fMin.getFloat(range) > maxHz) {
            fMin.setFloat(range, 0.0f);
        }
        fMax.setFloat(range, maxHz);
    }

    private static boolean isFocusedPackage(String targetPkg) {
        try {
            Class<?> atm = Class.forName("android.app.ActivityTaskManager");
            Object svc = atm.getMethod("getService").invoke(null);
            if (svc == null) return false;
            Object info = svc.getClass().getMethod("getFocusedRootTaskInfo").invoke(svc);
            if (info == null) return false;
            Object top = findField(info.getClass(), "topActivity").get(info);
            if (top == null) return false;
            String pkg = (String) top.getClass().getMethod("getPackageName").invoke(top);
            return targetPkg.equals(pkg);
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static boolean isIsolatedVariant(Display.Mode[] modes, Display.Mode target) {
        if (target.getAlternativeRefreshRates().length != 0) return false;
        for (Display.Mode m : modes) {
            if (m.getModeId() != target.getModeId()
                && sameSize(m, target)
                && sameRate(m.getRefreshRate(), target.getRefreshRate())
                && m.getAlternativeRefreshRates().length != 0) {
                return true;
            }
        }
        return false;
    }

    private static boolean matchesSfMode(Display.Mode dm, Object sfMode) throws Exception {
        float vsync = ((Float) Display.Mode.class.getMethod("getVsyncRate").invoke(dm)).floatValue();
        int w = ((Integer) field(sfMode, "width")).intValue();
        int h = ((Integer) field(sfMode, "height")).intValue();
        float peak = ((Float) field(sfMode, "peakRefreshRate")).floatValue();
        float sfVsync = ((Float) field(sfMode, "vsyncRate")).floatValue();
        int[] hdr = (int[]) field(sfMode, "supportedHdrTypes");
        return dm.getPhysicalWidth() == w
            && dm.getPhysicalHeight() == h
            && sameRate(dm.getRefreshRate(), peak)
            && sameRate(vsync, sfVsync)
            && sameHdrTypes(dm.getSupportedHdrTypes(), hdr);
    }

    private static boolean physicalRangeContains(Object ranges, float rate) throws Exception {
        Object phys = field(ranges, "physical");
        float min = ((Float) field(phys, "min")).floatValue();
        float max = ((Float) field(phys, "max")).floatValue();
        return !Float.isNaN(rate) && rate >= (min - 0.01f) && rate <= (max + 0.01f);
    }

    private static boolean rangeNeedsWidening(Object range, float targetMax, boolean clampMinZero) throws Exception {
        if (range == null) return false;
        Field fMin = findField(range.getClass(), "min");
        Field fMax = findField(range.getClass(), "max");
        float min = fMin.getFloat(range);
        float max = fMax.getFloat(range);
        if (max < targetMax - 0.02f) return true;
        if (clampMinZero && min > 0.0f) return true;
        if (min > 119.9f) return true;
        return false;
    }

    private static boolean specsNeedWidening(DisplayModeDirector.DesiredDisplayModeSpecs specs, float rate, boolean clampMinZero) {
        try {
            float targetMax = Math.max(rate, SAFE_LTPO_MAX_HZ);
            Object primary = field(specs, "primary");
            if (primary != null) {
                if (rangeNeedsWidening(field(primary, "physical"), targetMax, clampMinZero)) return true;
                if (rangeNeedsWidening(field(primary, "render"), targetMax, clampMinZero)) return true;
            }
            Object appReq = field(specs, "appRequest");
            if (appReq != null) {
                if (rangeNeedsWidening(field(appReq, "physical"), targetMax, clampMinZero)) return true;
                if (rangeNeedsWidening(field(appReq, "render"), targetMax, clampMinZero)) return true;
            }
        } catch (Throwable ignored) {}
        return false;
    }

    private static boolean widenSpecsMax(DisplayModeDirector.DesiredDisplayModeSpecs specs, float rate, boolean clampMinZero) {
        try {
            float targetMax = Math.max(rate, SAFE_LTPO_MAX_HZ);
            Object primary = field(specs, "primary");
            if (primary != null) {
                widenRange(field(primary, "physical"), targetMax, clampMinZero);
                widenRange(field(primary, "render"), targetMax, clampMinZero);
            }
            Object appReq = field(specs, "appRequest");
            if (appReq != null) {
                widenRange(field(appReq, "physical"), targetMax, clampMinZero);
                widenRange(field(appReq, "render"), targetMax, clampMinZero);
            }
            syncVrrPolicy(specs, targetMax);
            return true;
        } catch (Throwable t) {
            Log.w(TAG, "widenSpecsMax failed: " + t);
            return false;
        }
    }

    private static void widenRange(Object range, float targetMax, boolean clampMinZero) throws Exception {
        if (range == null) return;
        Field fMin = findField(range.getClass(), "min");
        Field fMax = findField(range.getClass(), "max");
        float min = fMin.getFloat(range);
        if (clampMinZero && min > 0.0f) {
            fMin.setFloat(range, 0.0f);
        } else if (min > 119.9f) {
            fMin.setFloat(range, 0.0f);
        }
        if (fMax.getFloat(range) < targetMax) {
            fMax.setFloat(range, targetMax);
        }
    }

    private static void syncVrrPolicy(DisplayModeDirector.DesiredDisplayModeSpecs specs, float renderMax) {
        try {
            Field fExt = findField(DisplayModeDirector.class, "mDmdExt");
            Object ext = fExt.get(null);
            if (ext != null) {
                Method mGet = ext.getClass().getMethod("getVrrPolicy", float.class);
                mGet.setAccessible(true);
                int policy = ((Integer) mGet.invoke(ext, renderMax)).intValue();
                Field fVrr = findField(specs.getClass(), "vrrPolicy");
                fVrr.setInt(specs, policy);
            }
        } catch (Throwable ignored) {}
    }

    private static void disableLightSensorAlwaysOn() {
        try {
            Class<?> cls = Class.forName("com.android.server.display.config.global.OplusDisplayGlobalConfig");
            Object inst = cls.getMethod("getInstance").invoke(null);
            if (inst == null) return;
            Field f1 = cls.getDeclaredField("mLightSensorAlwaysOn");
            f1.setAccessible(true);
            f1.setBoolean(inst, false);
            Field f2 = cls.getDeclaredField("mComfortableBrightnessConfig");
            f2.setAccessible(true);
            Object cb = f2.get(inst);
            if (cb != null) {
                Field f3 = cb.getClass().getDeclaredField("mLightSensorAlwaysOnSupport");
                f3.setAccessible(true);
                f3.setBoolean(cb, false);
                Field f4 = cb.getClass().getDeclaredField("mForceUseXmlConfigForSensorAlwaysOn");
                f4.setAccessible(true);
                f4.setBoolean(cb, true);
            }
        } catch (Throwable ignored) {}
    }

    private static boolean checkIdleAllowed(Object director) {
        try {
            if (syspropInt(P_AUTO_IDLE, 0) != 1 || syspropInt(P_FORCE, 0) <= 0
                || syspropInt(P_IDLE_TEST, 0) != 0 || !sPointerReady) {
                sPanelAllowed = false;
                return false;
            }
            Object lock = field(director, "mLock");
            synchronized (lock) {
                Object bo = field(director, "mBrightnessObserver");
                int state = ((Integer) field(bo, "mDefaultDisplayState")).intValue();
                if (state != 2) {
                    sPanelAllowed = false;
                    return false;
                }
                Object udfps = field(director, "mUdfpsObserver");
                String[] fnames = new String[] { "mUdfpsRefreshRateEnabled", "mAuthenticationPossible" };
                for (String fn : fnames) {
                    Object arr = field(udfps, fn);
                    Method get = arr.getClass().getMethod("get", int.class);
                    if (((Boolean) get.invoke(arr, 0)).booleanValue()) {
                        sPanelAllowed = false;
                        return false;
                    }
                }
            }
            boolean ok = PanelSafety.allowed();
            sPanelAllowed = ok;
            return ok;
        } catch (Throwable t) {
            sPanelAllowed = false;
            return false;
        }
    }

    private static boolean invalidateAndApply(Object director) throws Exception {
        Object dev;
        synchronized (STATE_LOCK) {
            dev = sDevice.get();
        }
        if (dev == null) return false;
        Method getAdapter = findNoArgMethod(dev.getClass(), "getAdapterLocked");
        Object adapter = getAdapter.invoke(dev);
        Method getSyncRoot = findNoArgMethod(adapter.getClass(), "getSyncRoot");
        Object syncRoot = getSyncRoot.invoke(adapter);
        synchronized (syncRoot) {
            @SuppressWarnings("unchecked")
            LongSparseArray<Object> devices = (LongSparseArray<Object>) field(adapter, "mDevices");
            long physId = ((Long) field(dev, "mPhysicalDisplayId")).longValue();
            if (devices.get(physId) != dev) return false;

            Field fInvalid = findField(dev.getClass(), "mDisplayModeSpecsInvalid");
            fInvalid.setBoolean(dev, true);

            Method getSpecs = director.getClass().getMethod("getDesiredDisplayModeSpecs", int.class);
            getSpecs.setAccessible(true);
            Object specs = getSpecs.invoke(director, 0);

            Method setSpecs = dev.getClass().getMethod(
                "setDesiredDisplayModeSpecsLocked",
                DisplayModeDirector.DesiredDisplayModeSpecs.class);
            setSpecs.setAccessible(true);
            setSpecs.invoke(dev, specs);
            return !fInvalid.getBoolean(dev);
        }
    }

    private static void requestOverlayRepaint() {
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            IBinder sf = (IBinder) sm.getMethod("checkService", String.class).invoke(null, "SurfaceFlinger");
            if (sf != null) {
                data.writeInterfaceToken("android.ui.ISurfaceComposer");
                sf.transact(0x3ec, data, reply, 0);
            }
        } catch (Throwable ignored) {
        } finally {
            reply.recycle();
            data.recycle();
        }
    }

    private static void triggerDirectorNotify() {
        final Object dir;
        final Method notify;
        final Handler h;
        synchronized (STATE_LOCK) {
            dir = sDirector;
            notify = sNotify;
            h = sHandler;
        }
        if (dir != null && h != null) {
            h.post(new Runnable() {
                @Override
                public void run() {
                    try {
                        invalidateAndApply(dir);
                    } catch (Throwable ignored) {
                        if (notify != null) {
                            try {
                                Object lock = field(dir, "mLock");
                                synchronized (lock) {
                                    notify.invoke(dir);
                                }
                            } catch (Throwable ignored2) {}
                        }
                    }
                }
            });
        }
    }

    private static void ensurePointerMonitor() {
        if (sPointerReady) return;
        if (syspropInt(P_AUTO_IDLE, 0) != 1) return;
        boolean ok = POINTER.install(new Runnable() {
            @Override
            public void run() {
                onTouchInteraction();
            }
        });
        sPointerReady = ok;
        log("pointer monitor " + (ok ? "registered" : "unavailable"));
    }

    private static void applyCurrentIdleState() {
        final Object dir;
        final Handler h;
        synchronized (STATE_LOCK) {
            dir = sDirector;
            h = sHandler;
        }
        if (dir == null) return;
        ensurePointerMonitor();

        int sfIdle = syspropInt(P_SF_IDLE, 0);
        int wantLevel = 0;
        if (!sTouchActive && (sfIdle == 10 || sfIdle == 1) && checkIdleAllowed(dir)) {
            wantLevel = sfIdle;
        }
        int prev = sIdleLevel;
        sIdleLevel = wantLevel;
        if (!sTouchActive && wantLevel != 1 && h != null) {
            h.removeCallbacks(TOUCH_IDLE_1HZ_RUNNABLE);
            h.postDelayed(TOUCH_IDLE_1HZ_RUNNABLE, 1200L);
        }
        if (prev != wantLevel) {
            boolean applied = false;
            try {
                applied = invalidateAndApply(dir);
            } catch (Throwable err) {
                Log.w(TAG, "invalidateAndApply failed: " + err);
            }
            if (!applied) {
                triggerDirectorNotify();
            }
            if (wantLevel != 0 && h != null && syspropInt(P_SF_OVERLAY, 0) == 1) {
                h.removeCallbacks(OVERLAY_REPAINT_RUNNABLE);
                h.postDelayed(OVERLAY_REPAINT_RUNNABLE, 15L);
            }
        }
    }

    private static void onTouchInteraction() {
        sLastTouchMs = SystemClock.uptimeMillis();
        int prevIdle = sIdleLevel;
        sTouchActive = true;
        sIdleLevel = 0;

        Handler h = sHandler;
        if (h != null) {
            h.removeCallbacks(TOUCH_END_RUNNABLE);
            h.removeCallbacks(TOUCH_IDLE_1HZ_RUNNABLE);
            h.postDelayed(TOUCH_END_RUNNABLE, 320L);
        }
        if (prevIdle != 0) {
            triggerDirectorNotify();
        }
    }

    private static void onTouchIdleTimeout() {
        if (SystemClock.uptimeMillis() - sLastTouchMs >= 300L && sTouchActive) {
            sTouchActive = false;
            applyCurrentIdleState();
            Handler h = sHandler;
            if (h != null && sIdleLevel != 1) {
                h.removeCallbacks(TOUCH_IDLE_1HZ_RUNNABLE);
                h.postDelayed(TOUCH_IDLE_1HZ_RUNNABLE, 1200L);
            }
        }
    }

    private static void onTouchLongIdle() {
        if (sTouchActive || sIdleLevel == 1) return;
        if (SystemClock.uptimeMillis() - sLastTouchMs < 1100L) return;
        final Object dir;
        final Handler h;
        synchronized (STATE_LOCK) {
            dir = sDirector;
            h = sHandler;
        }
        if (dir == null || !checkIdleAllowed(dir)) return;
        // System-side ONextBox (com.mi.onextbox) 1 Hz HW LTPO: drop cleanly to GROUP_IDLE_1 (sfModeId=3)
        // when untouched >=1.2s even if LiquidGlass/Compose shader repaints keep sf_idle=0.
        if (!isFocusedPackage("com.mi.onextbox")) return;
        sIdleLevel = 1;
        boolean applied = false;
        try {
            applied = invalidateAndApply(dir);
        } catch (Throwable err) {
            Log.w(TAG, "onTouchLongIdle invalidateAndApply failed: " + err);
        }
        if (!applied) {
            triggerDirectorNotify();
        }
        if (h != null && syspropInt(P_SF_OVERLAY, 0) == 1) {
            h.removeCallbacks(OVERLAY_REPAINT_RUNNABLE);
            h.postDelayed(OVERLAY_REPAINT_RUNNABLE, 15L);
        }
    }

    private static void onPropertiesChanged() {
        try {
            int force = syspropInt(P_FORCE, 0);
            int autoIdle = syspropInt(P_AUTO_IDLE, 0);
            int allowGroup = syspropInt(P_ALLOW, 0);
            int idleTest = syspropInt(P_IDLE_TEST, 0);
            int sfIdle = syspropInt(P_SF_IDLE, 0);
            boolean ime = syspropBool(P_IME_SHOWN, false);

            boolean configChanged = false;
            boolean sfIdleChanged = false;
            Handler h;
            synchronized (STATE_LOCK) {
                if (force != sLastForce || autoIdle != sLastAutoIdle
                    || allowGroup != sLastAllowGroup || idleTest != sLastIdleTest
                    || ime != sLastImeShown) {
                    sLastForce = force;
                    sLastAutoIdle = autoIdle;
                    sLastAllowGroup = allowGroup;
                    sLastIdleTest = idleTest;
                    sLastImeShown = ime;
                    configChanged = true;
                }
                if (sfIdle != sLastSfIdleProp) {
                    sLastSfIdleProp = sfIdle;
                    sfIdleChanged = true;
                }
                h = sHandler;
            }
            if (configChanged) {
                triggerDirectorNotify();
            } else if (sfIdleChanged && h != null) {
                h.removeCallbacks(SYNC_IDLE_RUNNABLE);
                h.post(SYNC_IDLE_RUNNABLE);
            }
        } catch (Throwable t) {
            Log.w(TAG, "property callback failed: " + t);
        }
    }

    private static void ensurePropertyCallback(final Object director) throws Exception {
        synchronized (STATE_LOCK) {
            if (sDirector != director) {
                Handler h = (Handler) field(director, "mHandler");
                Method notify;
                try {
                    notify = findNoArgMethod(director.getClass(), "notifyDesiredDisplayModeSpecsChangedLocked");
                } catch (NoSuchMethodException e) {
                    notify = findNoArgMethod(director.getClass(), "lambda$start$0");
                }
                sHandler = h;
                sNotify = notify;
                sDirector = director;
                if (h != null) {
                    h.post(SYNC_IDLE_RUNNABLE);
                }
            }
            if (!sCallbackRegistered) {
                addPropChangeCallback(new Runnable() {
                    @Override
                    public void run() {
                        onPropertiesChanged();
                    }
                });
                sCallbackRegistered = true;
                log("event-driven property callback registered (zero polling)");
            }
            if (!sWatcherStarted) {
                sWatcherStarted = true;
                Thread t = new Thread(new Runnable() {
                    @Override
                    public void run() {
                        String fdStr = System.getProperty("nyako.ltpo.pipe_fd");
                        if (fdStr == null || fdStr.isEmpty()) {
                            try {
                                fdStr = Os.getenv("NYAKO_LTPO_PIPE_FD");
                            } catch (Throwable ignored) {}
                        }
                        if (fdStr == null || fdStr.isEmpty()) {
                            Log.w(TAG, "nyako.ltpo.pipe_fd missing");
                            return;
                        }
                        int fd;
                        try {
                            fd = Integer.parseInt(fdStr.trim());
                        } catch (Throwable err) {
                            Log.w(TAG, "invalid pipe_fd: " + fdStr);
                            return;
                        }
                        if (fd < 0) return;
                        ParcelFileDescriptor pfd = ParcelFileDescriptor.adoptFd(fd);
                        FileInputStream fis = new ParcelFileDescriptor.AutoCloseInputStream(pfd);
                        Log.i(TAG, "zero-CPU pipe watcher active (fd=" + fd + ")");
                        byte[] buf = new byte[32];
                        try {
                            while (fis.read(buf) > 0) {
                                Handler wh;
                                synchronized (STATE_LOCK) {
                                    wh = sHandler;
                                }
                                if (wh != null) {
                                    wh.removeCallbacks(SYNC_IDLE_RUNNABLE);
                                    wh.post(SYNC_IDLE_RUNNABLE);
                                }
                            }
                        } catch (Throwable err) {
                            Log.w(TAG, "pipe watcher error: " + err);
                        } finally {
                            try { fis.close(); } catch (Throwable ignored) {}
                        }
                    }
                }, "NyakoLtpoPipe");
                t.setDaemon(true);
                t.start();
            }
        }
        onPropertiesChanged();
    }

    private static int getUserMaxHz(Object director) {
        try {
            Object ctx = field(director, "mContext");
            if (ctx == null) return 120;
            Object cr = ctx.getClass().getMethod("getContentResolver").invoke(ctx);
            if (cr == null) return 120;
            Class<?> crCls = Class.forName("android.content.ContentResolver");
            Class<?> sec = Class.forName("android.provider.Settings$Secure");
            int oplusRr = ((Integer) sec.getMethod("getInt", crCls, String.class, int.class)
                .invoke(null, cr, "oplus_customize_screen_refresh_rate", 0)).intValue();
            if (oplusRr == 2) return 60;
            if (oplusRr == 1) return 90;
            int choiceRate = ((Integer) sec.getMethod("getInt", crCls, String.class, int.class)
                .invoke(null, cr, "choice_mode_rate", 120)).intValue();
            if (choiceRate == 90) return 90;
            if (oplusRr == 3) return 120;
            Class<?> sys = Class.forName("android.provider.Settings$System");
            float peak = ((Float) sys.getMethod("getFloat", crCls, String.class, float.class)
                .invoke(null, cr, "peak_refresh_rate", 120.0f)).floatValue();
            if (peak > 45.0f && peak <= 65.0f) return 60;
            if (peak > 85.0f && peak <= 95.0f) return 90;
            return 120;
        } catch (Throwable t) {
            return 120;
        }
    }

    private static boolean shouldOverrideLowRateToLtpo(Display.Mode mode) {
        float hz = mode.getRefreshRate();
        if (hz >= 55.0f && hz <= 65.0f) {
            // Task 2.2: NEVER override 60 Hz (Standard or disabled app in Supported Apps) up to 120 Hz on touch/IME!
            // Engage hardware LTPO (10 Hz -> 1 Hz) strictly when idle.
            return (syspropInt(P_AUTO_IDLE, 0) == 1)
                && !sTouchActive && sPanelAllowed && sPointerReady
                && (sIdleLevel == 10 || sIdleLevel == 1);
        }
        return false;
    }

    private static DisplayModeDirector.DesiredDisplayModeSpecs force(
            Object director, int displayId, DisplayModeDirector.DesiredDisplayModeSpecs specs) throws Exception {
        int forceMode = syspropInt(P_FORCE, 0);
        if (specs == null || specs.baseModeId < 0 || displayId != 0 || forceMode <= 0) {
            return specs;
        }
        int userMaxHz = getUserMaxHz(director);
        boolean std60 = (userMaxHz == 60);
        sUserStandard60 = std60;

        boolean isolated;
        int state = 2;
        Display.Mode target;
        Display.Mode cap90Mode = null;
        Object lock = field(director, "mLock");
        synchronized (lock) {
            @SuppressWarnings("unchecked")
            SparseArray<Display.Mode[]> byDisp = (SparseArray<Display.Mode[]>) field(director, "mSupportedModesByDisplay");
            Display.Mode[] modes = byDisp.get(displayId);
            target = findMode(modes, forceMode);
            Display.Mode orig = findMode(modes, specs.baseModeId);
            if (orig == null && specs.baseModeId == 0) {
                try {
                    @SuppressWarnings("unchecked")
                    SparseArray<Display.Mode> defByDisp = (SparseArray<Display.Mode>) field(director, "mDefaultModeByDisplay");
                    if (defByDisp != null) orig = defByDisp.get(displayId);
                } catch (Throwable ignored) {}
            }
            if (target == null || orig == null || !sameSize(orig, target)) {
                return specs;
            }
            isolated = isIsolatedVariant(modes, target);
            if (isolated) {
                Object bo = field(director, "mBrightnessObserver");
                state = ((Integer) field(bo, "mDefaultDisplayState")).intValue();
                if (state != 3 && state != 4) {
                    if (state != 2) return specs;
                    boolean wantIdleLtpo = (syspropInt(P_AUTO_IDLE, 0) == 1)
                        && !sTouchActive && sPanelAllowed && sPointerReady
                        && (sIdleLevel == 10 || sIdleLevel == 1);
                    if (std60) {
                        if (!wantIdleLtpo) {
                            return specs;
                        }
                    } else if (userMaxHz == 90 && !wantIdleLtpo) {
                        // Task 2.1: Honor user's 90 Hz drop-down cap in Auto-select & High while keeping 60 Hz apps at 60 Hz
                        if (orig.getRefreshRate() > 95.0f) {
                            cap90Mode = findModeByRate(modes, orig, 90.0f);
                        }
                        if (cap90Mode == null) {
                            return specs;
                        }
                    } else if (!sameRate(orig.getRefreshRate(), target.getRefreshRate())
                        && !shouldOverrideLowRateToLtpo(orig)) {
                        return specs;
                    }
                }
            }
        }

        if (cap90Mode != null) {
            DisplayModeDirector.DesiredDisplayModeSpecs out90 = new DisplayModeDirector.DesiredDisplayModeSpecs();
            out90.copyFrom(specs);
            out90.baseModeId = cap90Mode.getModeId();
            out90.allowGroupSwitching = false;
            if (!setSpecsRangeMax(out90, cap90Mode.getRefreshRate())) {
                return specs;
            }
            return out90;
        }

        if (!isolated) {
            if (!physicalRangeContains(field(specs, "primary"), target.getRefreshRate())
                || !physicalRangeContains(field(specs, "appRequest"), target.getRefreshRate())) {
                return specs;
            }
        }

        boolean clampMinZero = (state == 3 || state == 4 || sIdleLevel != 0);
        boolean allowGrp = !isolated && (syspropInt(P_ALLOW, 0) == 1 || specs.allowGroupSwitching);
        if (specs.baseModeId == target.getModeId()
            && specs.allowGroupSwitching == allowGrp
            && !specsNeedWidening(specs, target.getRefreshRate(), clampMinZero)) {
            return specs;
        }
        DisplayModeDirector.DesiredDisplayModeSpecs out = new DisplayModeDirector.DesiredDisplayModeSpecs();
        out.copyFrom(specs);
        out.baseModeId = target.getModeId();
        out.allowGroupSwitching = allowGrp;
        if (!widenSpecsMax(out, target.getRefreshRate(), clampMinZero)) {
            return specs;
        }
        return out;
    }

    // === HOOK 0: DisplayModeDirector.getDesiredDisplayModeSpecs(int) ===
    public static DisplayModeDirector.DesiredDisplayModeSpecs getDesiredDisplayModeSpecs(Object self, int displayId) {
        DisplayModeDirector.DesiredDisplayModeSpecs orig =
            (DisplayModeDirector.DesiredDisplayModeSpecs) NyakoBridge.invokeOriginal(0, self, new Object[] { displayId });
        try {
            ensurePropertyCallback(self);
        } catch (Throwable t) {
            Log.w(TAG, "callback setup failed: " + t);
        }
        try {
            return force(self, displayId, orig);
        } catch (Throwable t) {
            Log.e(TAG, "force failed: " + t);
            return orig;
        }
    }

    // === HOOK 1: LocalDisplayAdapter$LocalDisplayDevice.findSfDisplayModeIdLocked(int, int) ===
    public static int findSfDisplayModeIdLocked(Object self, int displayModeId, int defaultModeGroup) {
        int origSfId = ((Integer) NyakoBridge.invokeOriginal(
            1, self, new Object[] { displayModeId, defaultModeGroup })).intValue();
        try {
            if (!((Boolean) field(self, "mIsFirstDisplay")).booleanValue()) {
                return origSfId;
            }
            synchronized (STATE_LOCK) {
                sDevice = new WeakReference<Object>(self);
            }
            int forceMode = syspropInt(P_FORCE, 0);
            // Strictly map ONLY when displayModeId was already promoted + widened to forceMode;
            // never remap a 60 Hz / group-0 displayModeId behind DesiredDisplayModeSpecs's back!
            if (forceMode <= 0 || displayModeId != forceMode) {
                return origSfId;
            }

            int state = ((Integer) field(self, "mState")).intValue();
            @SuppressWarnings("unchecked")
            SparseArray<Object> supported = (SparseArray<Object>) field(self, "mSupportedModes");
            Object record = supported.get(displayModeId);
            if (record == null) return origSfId;
            Display.Mode dm = (Display.Mode) field(record, "mMode");
            if (dm.getModeId() != displayModeId) return origSfId;
            int sfId = ((Integer) Display.Mode.class.getMethod("getSfModeId").invoke(dm)).intValue();
            if (sfId < 0) return origSfId;

            Object[] sfModes = (Object[]) field(self, "mSfDisplayModes");
            for (Object sfMode : sfModes) {
                int id = ((Integer) field(sfMode, "id")).intValue();
                if (id == sfId && matchesSfMode(dm, sfMode)) {
                    int wantGroup = 0;
                    boolean dozing = (state == 3 || state == 4) && (sDirectorDisplayState != 2);
                    if (dozing || syspropInt(P_IDLE_TEST, 0) == 1) {
                        wantGroup = GROUP_IDLE_1;
                    } else if ((state == 2 || sDirectorDisplayState == 2)
                               && syspropInt(P_AUTO_IDLE, 0) == 1
                               && !sTouchActive && sPanelAllowed && sPointerReady) {
                        if (sIdleLevel == 1) {
                            wantGroup = GROUP_IDLE_1;
                        } else if (sIdleLevel == 10) {
                            wantGroup = GROUP_IDLE_10;
                        }
                    }

                    int curGroup = ((Integer) field(sfMode, "group")).intValue();
                    if (wantGroup != 0 && curGroup == GROUP_AUTO_1) {
                        for (Object cand : sfModes) {
                            if (((Integer) field(cand, "group")).intValue() == wantGroup
                                && matchesSfMode(dm, cand)) {
                                sfId = ((Integer) field(cand, "id")).intValue();
                                break;
                            }
                        }
                    }

                    String msg = "MAP DM " + displayModeId + ": SF " + origSfId + " -> " + sfId;
                    synchronized (STATE_LOCK) {
                        if (!msg.equals(sLastMapping)) {
                            log(msg);
                            sLastMapping = msg;
                        }
                    }
                    return sfId;
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "SF mapping failed: " + t);
        }
        return origSfId;
    }

    // === HOOK 2: DisplayModeDirector$BrightnessObserver.setDefaultDisplayState(int) ===
    public static void setDefaultDisplayState(Object self, int state) {
        disableLightSensorAlwaysOn();
        int prev = -1;
        try {
            prev = ((Integer) field(self, "mDefaultDisplayState")).intValue();
        } catch (Throwable ignored) {}
        sDirectorDisplayState = state;
        NyakoBridge.invokeOriginal(2, self, new Object[] { state });
        if (prev >= 0 && prev != state) {
            Handler h;
            synchronized (STATE_LOCK) {
                h = sHandler;
            }
            if (state == 2) {
                sIdleLevel = 0;
                sTouchActive = true;
                sLastTouchMs = SystemClock.uptimeMillis();
                if (h != null) {
                    h.removeCallbacks(WAKE_RESYNC_RUNNABLE);
                    h.postDelayed(WAKE_RESYNC_RUNNABLE, 120L);
                    h.postDelayed(WAKE_RESYNC_RUNNABLE, 320L);
                    h.removeCallbacks(TOUCH_END_RUNNABLE);
                    h.postDelayed(TOUCH_END_RUNNABLE, 500L);
                }
            } else {
                sIdleLevel = 0;
                sTouchActive = false;
                if (h != null) {
                    h.removeCallbacks(WAKE_RESYNC_RUNNABLE);
                }
            }
            triggerDirectorNotify();
        }
    }

    // === HOOK 3: LocalDisplayAdapter$LocalDisplayDevice.setDesiredDisplayModeSpecsLocked(DesiredDisplayModeSpecs) ===
    public static void setDesiredDisplayModeSpecsLocked(
            Object self, DisplayModeDirector.DesiredDisplayModeSpecs specs) {
        DisplayModeDirector.DesiredDisplayModeSpecs effective = specs;
        try {
            if (specs != null && specs.baseModeId > 0
                && ((Boolean) field(self, "mIsFirstDisplay")).booleanValue()) {
                synchronized (STATE_LOCK) {
                    sDevice = new WeakReference<Object>(self);
                }
                int forceMode = syspropInt(P_FORCE, 0);
                if (forceMode > 0) {
                    int state = ((Integer) field(self, "mState")).intValue();
                    @SuppressWarnings("unchecked")
                    SparseArray<Object> supported = (SparseArray<Object>) field(self, "mSupportedModes");
                    Object targetRec = supported.get(forceMode);
                    Object curRec = supported.get(specs.baseModeId);
                    if (targetRec != null && curRec != null) {
                        Display.Mode targetDm = (Display.Mode) field(targetRec, "mMode");
                        Display.Mode curDm = (Display.Mode) field(curRec, "mMode");
                        if (targetDm != null && curDm != null && sameSize(curDm, targetDm)) {
                            boolean std60 = sUserStandard60;
                            boolean wantForce;
                            if (state == 3 || state == 4) {
                                wantForce = true;
                            } else if (std60) {
                                wantForce = (state == 2 && syspropInt(P_AUTO_IDLE, 0) == 1
                                    && !sTouchActive && sPanelAllowed && sPointerReady
                                    && (sIdleLevel == 10 || sIdleLevel == 1));
                            } else {
                                wantForce = (specs.baseModeId == forceMode)
                                    || (state == 2 && shouldOverrideLowRateToLtpo(curDm));
                            }
                            if (wantForce) {
                                boolean clampMinZero = (state == 3 || state == 4 || sIdleLevel != 0);
                                DisplayModeDirector.DesiredDisplayModeSpecs copy =
                                    new DisplayModeDirector.DesiredDisplayModeSpecs();
                                copy.copyFrom(specs);
                                copy.baseModeId = forceMode;
                                copy.allowGroupSwitching = false;
                                if (widenSpecsMax(copy, targetDm.getRefreshRate(), clampMinZero)) {
                                    effective = copy;
                                }
                            }
                        }
                    }
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "setDesiredDisplayModeSpecsLocked guard failed: " + t);
            effective = specs;
        }
        NyakoBridge.invokeOriginal(3, self, new Object[] { effective });
    }
}
